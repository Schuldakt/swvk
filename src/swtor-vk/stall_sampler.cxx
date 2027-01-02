/// @file stall_sampler.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Looks at a thread from outside while it does not come back: where it is, and who else
/// works
/// @version 0.1
/// @date 2026-12-29

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstring>
#include <exception>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <excpt.h>
#include <intrin.h>
#include <log/log.hxx>
#include <memoryapi.h>
#include <psapi.h>
#include <realtimeapiset.h>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/stall_sampler.hxx>
#include <util/env.hxx>
#include <util/library.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <winternl.h>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr double kNsPerMs    = 1e6;

/// Part of the stack that is copied at most, in words
constexpr usize kStackWords  = usize{32U} << 10U;
constexpr usize kWordSize    = sizeof(uint64t);
/// Return addresses that are kept of a stack
constexpr usize kMaxDepth    = 40U;
/// The same of the stacks of other threads, of which there are many
constexpr usize kWorkerDepth = 24U;
/// Looks at one stall
constexpr usize kMaxSamples  = 4U;
/// Other threads that are looked at each time
constexpr usize kMaxWorkers  = 2U;
/// Threads that are reported
constexpr usize kMaxThreads  = 8U;
/// Reports that nobody has taken. Beyond this, new ones are dropped.
constexpr usize kMaxReports  = 256U;

using ThreadInfo             = SYSTEM_THREAD_INFORMATION;

using QuerySystemFn          = NTSTATUS(NTAPI*)(SYSTEM_INFORMATION_CLASS, void*, ULONG, ULONG*);
using QueryThreadFn          = NTSTATUS(NTAPI*)(HANDLE, THREADINFOCLASS, void*, ULONG, ULONG*);
using GetNextThreadFn        = NTSTATUS(NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, HANDLE*);
using GetThreadDescriptionFn = HRESULT(WINAPI*)(HANDLE, PWSTR*);

/// @brief The registers of a stopped thread, and its stack
struct StackCopy {
    CONTEXT context             = {};
    /// Never changes its size, so that nothing is allocated while the other thread is stopped
    dakt::vector<uint64t> words = dakt::vector<uint64t>(kStackWords);
    /// Address that the first word had
    uint64t address             = 0U;
    usize   count               = 0U;
};

/// @brief A kind of event that is handled by leaving
constexpr auto filterFault() noexcept -> int {
  return EXCEPTION_EXECUTE_HANDLER;
}

/// @brief Copies memory of this process
///
/// Windows does it, so that an address that is not valid is an error and not an exception. Somebody
/// else may handle exceptions, and need a lock for that.
/// @returns Whether all of it could be read
auto readMemory(uint64t address, void* target, usize size) noexcept -> bool {
  usize read = 0U;
  return ::ReadProcessMemory(
           ::GetCurrentProcess(), dakt::bit_cast<const void*>(address), target, size, &read)
         != FALSE
         && read
         == size;
}

/// @brief Copies the registers and the stack of another thread
///
/// Between the two calls that stop the thread and let it go on, there must be nothing that may wait
/// for it: no allocation, no log, no function that looks for a module.
/// @param high The end of its stack
/// @returns Whether there is a copy
auto copyStack(HANDLE thread, uint64t high, StackCopy& copy) noexcept -> bool {
  constexpr uint64t kAlignment = 16U;

  uint64t* const    pTarget    = copy.words.data();
  copy.context.ContextFlags    = CONTEXT_FULL;
  copy.count                   = 0U;

  if (::SuspendThread(thread) == dakt::numeric_limits<DWORD>::max()) {
    return false;
  }

  if (::GetThreadContext(thread, &copy.context) != FALSE && copy.context.Rsp < high) {
    // The copy has to have the same alignment
    copy.address      = copy.context.Rsp & ~(kAlignment - 1U);
    const usize Count = dakt::min<usize>((high - copy.address) / kWordSize, kStackWords);
    copy.count        = readMemory(copy.address, pTarget, Count * kWordSize) ? Count : 0U;
  }

  ::ResumeThread(thread);
  return copy.count != 0U;
}

/// @brief Goes one function up
/// @param isFirst Whether this is the innermost function, the only one that may lack a description
/// @returns Whether there was one
auto unwindFrame(CONTEXT& context, bool isFirst) noexcept -> bool {
  // What was copied may be cut off, or be the middle of something. The game must not end for that.
  __try {
    DWORD64           base      = 0U;
    RUNTIME_FUNCTION* pFunction = ::RtlLookupFunctionEntry(context.Rip, &base, nullptr);

    if (pFunction == nullptr) {
      if (!isFirst) {
        return false;
      }

      dakt::memcpy(&context.Rip, dakt::bit_cast<const void*>(context.Rsp), kWordSize);
      context.Rsp += kWordSize;
      return true;
    }

    void*   pHandlerData = nullptr;
    DWORD64 establisher  = 0U;
    ::RtlVirtualUnwind(UNW_FLAG_NHANDLER,
                       base,
                       context.Rip,
                       pFunction,
                       &context,
                       &pHandlerData,
                       &establisher,
                       nullptr);
    return true;
  } __except (filterFault()) {
    return false;
  }
}

/// @brief Reads the return addresses out of a copy
/// @param depth How many at most
auto readStack(StackCopy& copy, usize depth) -> dakt::vector<uint64t> {
  const dakt::span<uint64t> Words = dakt::span(copy.words).first(copy.count);
  const auto                Base  = dakt::bit_cast<uint64t>(Words.data());
  const uint64t             Size  = copy.count * kWordSize;

  // What points into the stack has to point into the copy instead. A number that only looks like an
  // address is changed too, but nobody needs it.
  const auto Move                 = [&copy, Base, Size](auto& value) -> void {
    if (value - copy.address < Size) {
      value = value - copy.address + Base;
    }
  };

  for (uint64t& word : Words) {
    Move(word);
  }

  CONTEXT& context = copy.context;

  for (uint64t* pRegister : {&context.Rsp,
                             &context.Rbp,
                             &context.Rbx,
                             &context.Rsi,
                             &context.Rdi,
                             &context.R12,
                             &context.R13,
                             &context.R14,
                             &context.R15}) {
    Move(*pRegister);
  }

  dakt::vector<uint64t> result;

  while (result.size() < depth && context.Rip != 0U) {
    result.push_back(context.Rip);
    const uint64t Before = context.Rsp;

    // The stack only ever gets shorter
    if (!unwindFrame(context, result.size() == 1U)
        || context.Rsp
        <= Before
        || context.Rsp
        - Base
        >= Size) {
      break;
    }
  }

  return result;
}

/// @brief Finds the function that an address is in
/// @returns The begin of the function, or @p address if nobody knows it
auto findFunction(uint64t address) noexcept -> uint64t {
  // RUNTIME_FUNCTION, whose last member is a union in the header. Everything is relative to the
  // module.
  struct Entry {
      uint32t begin  = 0U;
      uint32t end    = 0U;
      uint32t unwind = 0U;
  };

  // UNWIND_INFO, which the header does not have: version and flags, size of the prolog, number of
  // codes, register of the frame. Then the codes, and with the flag the part that this belongs to.
  constexpr uint32t kFlagShift = 3U;
  constexpr int     kMaxParts  = 8;

  DWORD64           base       = 0U;
  const void*       pFunction  = ::RtlLookupFunctionEntry(address, &base, nullptr);
  Entry             entry      = {};

  if (pFunction
      == nullptr
      || !readMemory(dakt::bit_cast<uint64t>(pFunction), &entry, sizeof(entry))) {
    return address;
  }

  for (int i = 0; i < kMaxParts; i++) {
    dakt::array<uint8t, 4U> header = {};
    const uint64t           Info   = base + entry.unwind;

    if (!readMemory(Info, header.data(), header.size())
        || ((uint32t{header[0U]} >> kFlagShift) & uint32t{UNW_FLAG_CHAININFO})
        == 0U) {
      break;
    }

    const uint64t Codes = (uint64t{header[2U]} + 1U) & ~uint64t{1U};

    if (!readMemory(Info + header.size() + (Codes * sizeof(uint16t)), &entry, sizeof(entry))) {
      break;
    }
  }

  return base + entry.begin;
}

/// @brief Names addresses. Asks Windows only once for each module.
class AddressBook {

  public:
    /// @returns The module and the offset in it
    [[nodiscard]] auto describe(uint64t address) -> dakt::string {
      auto found = dakt::ranges::find_if(m_modules, [address](const Module& module) -> bool {
        return address - module.base < module.info.size;
      });

      if (found == m_modules.end()) {
        dakt::optional<Module> module = find(address);

        if (!module) {
          return "?";
        }

        m_modules.push_back(dakt::move(*module));
        found = dakt::prev(m_modules.end());
      }

      return dakt::format("{}+0x{:x}", found->info.name, address - found->base);
    }

    /// @returns The modules of all addresses so far
    [[nodiscard]] auto getModules() const -> dakt::vector<SwvkStallModule> {
      dakt::vector<SwvkStallModule> result;
      result.reserve(m_modules.size());

      for (const Module& module : m_modules) {
        result.push_back(module.info);
      }

      return result;
    }

  private:
    struct Module {
        uint64t         base = 0U;
        SwvkStallModule info;
    };

    dakt::vector<Module>      m_modules;

    [[nodiscard]] static auto find(uint64t address) -> dakt::optional<Module> {
      HMODULE                     Handle = nullptr;
      dakt::array<char, MAX_PATH> name   = {};
      MODULEINFO                  info   = {};

      if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                 | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               dakt::bit_cast<LPCWSTR>(address),
                               &Handle)
          == FALSE
          || ::K32GetModuleBaseNameA(
            ::GetCurrentProcess(), Handle, name.data(), static_cast<DWORD>(name.size()))
          == 0U
          || ::K32GetModuleInformation(::GetCurrentProcess(), Handle, &info, sizeof(info))
          == FALSE) {
        return dakt::nullopt;
      }

      return Module{
       .base = dakt::bit_cast<uint64t>(Handle),
       .info = {.name = dakt::string(name.data()), .size = uint32t{info.SizeOfImage}}
      };
    }
};

/// @brief A thread of this process
struct KnownThread {
    uint32t id                  = 0U;
    HANDLE  handle              = nullptr;
    uint64t block               = 0U; ///< Address of its thread environment block
    uint64t cycles              = 0U; ///< At the begin of the current stall
    uint64t lastCycles          = 0U; ///< The last time that somebody asked who runs
    bool    isPresent           = false;
    /// Whether it is one of ours, if it is known. They are not stopped.
    dakt::optional<bool> isOurs = dakt::nullopt;
};

/// @brief A thread that ran for a part of the time
struct RunningThread {
    const KnownThread* thread = nullptr;
    uint64t            cycles = 0U;
};

/// @brief What a thread is doing
struct ThreadState {
    uint32t state  = 0U;
    uint32t reason = 0U;
};

/// @brief Counters at one moment
struct Counters {
    uint64t time          = 0U;
    uint64t processCycles = 0U;
    uint64t idleCycles    = 0U; ///< Of all processors
    usize   processors    = 0U;
    uint64t reads         = 0U;
    uint64t readBytes     = 0U;
    uint32t pageFaults    = 0U;
    uint32t pageReads     = 0U; ///< Of all programs
};

/// @brief Asks Windows about the threads of this process, and what the others are doing
///
/// It does not ask for the list of all processes, although that has everything in one place.
/// Windows needs 2 to 5 ms for it, and a stall takes 30.
class ThreadTable {

  public:
    ThreadTable()
        : m_query_system(util::procAddress<QuerySystemFn>(::GetModuleHandleW(L"ntdll.dll"),
                                                          "NtQuerySystemInformation"))
        , m_query_thread(util::procAddress<QueryThreadFn>(::GetModuleHandleW(L"ntdll.dll"),
                                                          "NtQueryInformationThread"))
        , m_get_next_thread(
            util::procAddress<GetNextThreadFn>(::GetModuleHandleW(L"ntdll.dll"), "NtGetNextThread"))
        , m_get_description(util::procAddress<GetThreadDescriptionFn>(
            ::GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription")) {}

    ~ThreadTable() {
      for (const KnownThread& thread : m_threads) {
        ::CloseHandle(thread.handle);
      }
    }

    ThreadTable(const ThreadTable&)                    = delete;
    ThreadTable(ThreadTable&&)                         = delete;
    auto operator=(const ThreadTable&) -> ThreadTable& = delete;
    auto operator=(ThreadTable&&) -> ThreadTable&      = delete;

    /// @brief Finds out which threads there are, and remembers their processor time
    void refresh() {
      for (KnownThread& thread : m_threads) {
        thread.isPresent = false;
      }

      findThreads();

      dakt::erase_if(m_threads, [](const KnownThread& thread) -> bool {
        if (!thread.isPresent) {
          ::CloseHandle(thread.handle);
        }

        return !thread.isPresent;
      });

      for (KnownThread& thread : m_threads) {
        thread.cycles     = getCycles(thread);
        thread.lastCycles = thread.cycles;
        // It may have got its name after it was found
        thread.isOurs     = dakt::nullopt;
      }
    }

    /// @returns The counters of the process and of the machine
    [[nodiscard]] auto getCounters() const -> Counters {
      constexpr usize         kMaxProcessors = 64U;

      Counters                counters;
      PROCESS_MEMORY_COUNTERS memory = {};
      ::K32GetProcessMemoryInfo(::GetCurrentProcess(), &memory, sizeof(memory));
      counters.pageFaults = memory.PageFaultCount;

      IO_COUNTERS io      = {};
      ::GetProcessIoCounters(::GetCurrentProcess(), &io);
      counters.reads     = io.ReadOperationCount;
      counters.readBytes = io.ReadTransferCount;
      counters.pageReads = getPageReads();

      ULONG64 cycles     = 0U;
      ::QueryProcessCycleTime(::GetCurrentProcess(), &cycles);
      counters.processCycles                     = cycles;

      dakt::array<ULONG64, kMaxProcessors> idle  = {};
      ULONG                                bytes = sizeof(idle);

      if (::QueryIdleProcessorCycleTime(&bytes, idle.data()) != FALSE) {
        counters.processors = dakt::min<usize>(bytes / sizeof(ULONG64), idle.size());

        for (const uint64t Cycles : dakt::span(idle).first(counters.processors)) {
          counters.idleCycles += Cycles;
        }
      }

      counters.time = __rdtsc();
      return counters;
    }

    /// @brief Finds the threads that ran most since the last call, or since @ref refresh
    /// @param except A thread that does not count, next to our own
    /// @param minimum Processor time below which a thread does not count
    [[nodiscard]] auto getRunning(uint32t except, uint64t minimum) -> dakt::vector<RunningThread> {
      dakt::vector<RunningThread> result;

      for (KnownThread& thread : m_threads) {
        const uint64t Now    = getCycles(thread);
        const uint64t Before = dakt::exchange(thread.lastCycles, Now);

        if (thread.id != except && Now > Before && Now - Before >= minimum && !isOurs(thread)) {
          result.push_back({.thread = &thread, .cycles = Now - Before});
        }
      }

      dakt::ranges::sort(result, dakt::ranges::greater(), &RunningThread::cycles);
      result.resize(dakt::min(result.size(), kMaxWorkers));
      return result;
    }

    /// @param book Names the functions that the threads began with
    /// @returns The threads that ran most since @ref refresh
    [[nodiscard]] auto getBusiest(AddressBook& book) const -> dakt::vector<SwvkStallThread> {
      dakt::vector<RunningThread> busy;

      for (const KnownThread& thread : m_threads) {
        if (const uint64t Cycles = getCycles(thread); Cycles > thread.cycles) {
          busy.push_back({.thread = &thread, .cycles = Cycles - thread.cycles});
        }
      }

      dakt::ranges::sort(busy, dakt::ranges::greater(), &RunningThread::cycles);
      busy.resize(dakt::min(busy.size(), kMaxThreads));

      dakt::vector<SwvkStallThread> result;
      result.reserve(busy.size());

      for (const RunningThread& running : busy) {
        result.push_back({.id     = running.thread->id,
                          .cycles = running.cycles,
                          .name   = getName(*running.thread),
                          .start  = book.describe(getStart(*running.thread))});
      }

      return result;
    }

    /// @returns What is known about a thread, or null
    [[nodiscard]] auto find(uint32t id) const -> const KnownThread* {
      const auto Found = dakt::ranges::find(m_threads, id, &KnownThread::id);
      return Found != m_threads.end() ? &*Found : nullptr;
    }

    /// @returns What a thread is doing right now
    [[nodiscard]] auto getState(HANDLE thread) const -> ThreadState {
      // ThreadSystemThreadInformation, which the header does not have
      constexpr int kSystemInformation = 40;
      ThreadInfo    info               = {};

      if (!query(thread, kSystemInformation, &info, sizeof(info))) {
        return {};
      }

      return {.state = uint32t{info.ThreadState}, .reason = uint32t{info.WaitReason}};
    }

    /// @returns The end of the stack of a thread, or 0
    [[nodiscard]] static auto getStackEnd(const KnownThread& thread) noexcept -> uint64t {
      NT_TIB block = {};
      return thread.block != 0U && readMemory(thread.block, &block, sizeof(block))
               ? dakt::bit_cast<uint64t>(block.StackBase)
               : 0U;
    }

  private:
    QuerySystemFn             m_query_system;
    QueryThreadFn             m_query_thread;
    GetNextThreadFn           m_get_next_thread;
    GetThreadDescriptionFn    m_get_description;
    dakt::vector<KnownThread> m_threads;

    [[nodiscard]] auto query(HANDLE thread, int what, void* target, usize size) const -> bool {
      return m_query_thread
             != nullptr
             && m_query_thread(thread,
                               static_cast<THREADINFOCLASS>(what),
                               target,
                               static_cast<ULONG>(size),
                               nullptr)
             == 0;
    }

    void findThreads() {
      constexpr ACCESS_MASK kAccess =
        THREAD_QUERY_INFORMATION | THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT;

      if (m_get_next_thread == nullptr) {
        return;
      }

      HANDLE hLast   = nullptr;
      HANDLE hThread = nullptr;
      bool   isKept  = true;

      while (m_get_next_thread(::GetCurrentProcess(), hLast, kAccess, 0U, 0U, &hThread) == 0) {
        if (!isKept) {
          ::CloseHandle(hLast);
        }

        // An open handle keeps the number from being used again
        isKept = addThread(hThread);
        hLast  = hThread;
      }

      if (!isKept) {
        ::CloseHandle(hLast);
      }
    }

    /// @returns Whether the handle is needed
    auto addThread(HANDLE thread) -> bool {
      // THREAD_BASIC_INFORMATION, which the header does not have
      struct BasicInformation {
          NTSTATUS  exitStatus = 0;
          void*     block      = nullptr;
          CLIENT_ID id         = {};
          ULONG_PTR affinity   = 0U;
          LONG      priority   = 0;
          LONG      base       = 0;
      };

      const uint32t Id    = ::GetThreadId(thread);
      const auto    Found = dakt::ranges::find(m_threads, Id, &KnownThread::id);

      if (Found != m_threads.end()) {
        Found->isPresent = true;
        return false;
      }

      BasicInformation info = {};
      dakt::ignore          = query(thread, 0, &info, sizeof(info));
      m_threads.push_back({.id        = Id,
                           .handle    = thread,
                           .block     = dakt::bit_cast<uint64t>(info.block),
                           .isPresent = true});
      return true;
    }

    /// @returns Pages that were read from the disk, for all programs
    [[nodiscard]] auto getPageReads() const -> uint32t {
      // SYSTEM_PERFORMANCE_INFORMATION, which the header does not describe: PageReadCount
      constexpr usize                          kOffset = 80U;
      constexpr usize                          kSize   = 1'024U;
      dakt::array<dakt::byte, kSize>           data    = {};
      dakt::array<dakt::byte, sizeof(uint32t)> value   = {};

      if (m_query_system
          == nullptr
          || m_query_system(
            SystemPerformanceInformation, data.data(), static_cast<ULONG>(data.size()), nullptr)
          != 0) {
        return 0U;
      }

      dakt::ranges::copy(dakt::span(data).subspan<kOffset, value.size()>(), value.begin());
      return dakt::bit_cast<uint32t>(value);
    }

    [[nodiscard]] static auto getCycles(const KnownThread& thread) noexcept -> uint64t {
      ULONG64 cycles = 0U;
      ::QueryThreadCycleTime(thread.handle, &cycles);
      return cycles;
    }

    /// @returns Whether a thread belongs to us. All of ours have a name.
    [[nodiscard]] auto isOurs(KnownThread& thread) const -> bool {
      if (!thread.isOurs) {
        thread.isOurs = thread.id == this_thread::getId() || getName(thread).starts_with("swvk-");
      }

      return *thread.isOurs;
    }

    [[nodiscard]] auto getName(const KnownThread& thread) const -> dakt::string {
      PWSTR Name = nullptr;

      if (m_get_description == nullptr || FAILED(m_get_description(thread.handle, &Name))) {
        return {};
      }

      dakt::string name = str::fromWs(Name);
      ::LocalFree(Name);
      return name;
    }

    /// @returns The address of the function that a thread began with, or 0
    [[nodiscard]] auto getStart(const KnownThread& thread) const -> uint64t {
      // ThreadQuerySetWin32StartAddress, which the header does not have
      constexpr int kStartAddress = 9;
      uint64t       address       = 0U;
      dakt::ignore                = query(thread.handle, kStartAddress, &address, sizeof(address));
      return address;
    }
};

} // namespace

/// @brief Follows one of the watched threads, on the thread of the sampler
class SwvkStallSampler::Observer {

  public:
    Observer(SwvkStallSampler& sampler, SwvkStallPlace place)
        : m_sampler(&sampler)
        , m_watch(&sampler.m_watches.at(static_cast<usize>(place)))
        , m_place(place) {}

    /// @brief Looks whether the thread is away
    /// @param ticksPerMs Clock cycles in a millisecond
    void update(ThreadTable& table, double ticksPerMs) {
      // The next look comes this much later than the one before, in milliseconds
      constexpr double kNextSample  = 7.0;
      // Looks at the other threads in the time that a stall needs to double
      constexpr double kWorkerLooks = 32.0;

      const uint64t    Now          = __rdtsc();
      const uint64t    Since        = m_watch->since.load(dakt::memory_order_acquire);

      if (m_since != 0U && Since != m_since) {
        finish(table, Now);
      }

      if (Since == 0U || Now <= Since) {
        return;
      }

      const double dAway = static_cast<double>(Now - Since) / ticksPerMs;

      if (dAway < kThreshold) {
        return;
      }

      if (m_since == 0U) {
        begin(Since, Now);
        m_next = dAway;
      }

      if (m_samples.size() < kMaxSamples && dAway >= m_next) {
        look(table, Since);
        m_next = dAway + kNextSample;
      }

      if (m_last_look == 0U) {
        // The first time only finds out what the others have done so far
        table.refresh();
        m_counters    = table.getCounters();
        m_last_look   = __rdtsc();
        m_next_worker = dAway;
      } else if (m_place == SwvkStallPlace::kGame && dAway >= m_next_worker) {
        lookAtWorkers(table);
        // A long stall is looked at less often, so that it does not have thousands of looks
        m_next_worker = dAway + (dAway / kWorkerLooks);
      }
    }

  private:
    /// @brief One look at a thread. The functions get their names at the end.
    struct Sample {
        uint64t               time   = 0U;
        uint32t               thread = 0U;
        uint64t               ran    = 0U; ///< Processor time since the look before
        uint64t               span   = 0U; ///< Time since the look before
        ThreadState           state  = {};
        dakt::vector<uint64t> stack;
    };

    SwvkStallSampler*    m_sampler;
    Watch*               m_watch;
    SwvkStallPlace       m_place;

    uint64t              m_since       = 0U; ///< 0 if there is no stall
    uint64t              m_first_look  = 0U;
    uint64t              m_last_look   = 0U; ///< At the other threads
    double               m_next        = 0.0;
    double               m_next_worker = 0.0;
    Counters             m_counters;
    SwvkStallReport      m_report;
    dakt::vector<Sample> m_samples;
    dakt::vector<Sample> m_workers;
    StackCopy            m_copy;

    void                 begin(uint64t since, uint64t now) {
      m_since          = since;
      m_first_look     = now;
      m_last_look      = 0U;
      m_report         = {};
      m_report.place   = m_place;
      m_report.frameId = m_watch->frameId.load(dakt::memory_order_relaxed);
      m_samples.clear();
      m_workers.clear();
    }

    void look(const ThreadTable& table, uint64t since) {
      Sample sample   = {.time = __rdtsc(), .stack = {}};
      bool   isCopied = false;

      {
        const dakt::scoped_lock Lock(m_watch->mutex);
        sample.state = table.getState(m_watch->handle);

        // It may have come back meanwhile. Then there is nothing to see.
        isCopied     = m_watch->since.load(dakt::memory_order_acquire)
                       == since
                       && copyStack(m_watch->handle, m_watch->stackHigh, m_copy);
      }

      if (isCopied) {
        sample.stack = readStack(m_copy, kMaxDepth);
      }

      m_samples.push_back(dakt::move(sample));
    }

    /// @brief Looks at the other threads that work, since the watched one may wait for them
    void lookAtWorkers(ThreadTable& table) {
      // A thread that ran for a smaller part of the time does not hold up anybody
      constexpr uint64t kSmallestPart = 10U;

      const uint64t     Time          = __rdtsc();
      const uint64t     Span          = Time - dakt::exchange(m_last_look, Time);
      const uint32t     Except        = m_watch->thread.load(dakt::memory_order_relaxed);

      for (const RunningThread& running : table.getRunning(Except, Span / kSmallestPart)) {
        const KnownThread& thread = *running.thread;

        // This one writes the file, and may not have had its name yet
        if (thread.id == m_sampler->m_excluded.load(dakt::memory_order_relaxed)) {
          continue;
        }

        Sample sample = {.time   = Time,
                         .thread = thread.id,
                         .ran    = running.cycles,
                         .span   = Span,
                         .state  = table.getState(thread.handle),
                         .stack  = {}};

        if (copyStack(thread.handle, ThreadTable::getStackEnd(thread), m_copy)) {
          sample.stack = readStack(m_copy, kWorkerDepth);
          m_workers.push_back(dakt::move(sample));
        }
      }
    }

    /// @brief Names the functions of a stack, not the places in them, so that looks can be compared
    static auto describeFunctions(const Sample& sample, AddressBook& book)
      -> dakt::vector<dakt::string> {
      dakt::vector<dakt::string> result;
      result.reserve(sample.stack.size());

      for (const uint64t Address : sample.stack) {
        // A call may be the last thing in a function. Then it returns to the next one.
        result.push_back(book.describe(findFunction(result.empty() ? Address : Address - 1U)));
      }

      return result;
    }

    static auto describe(const Sample& sample, AddressBook& book) -> dakt::vector<dakt::string> {
      dakt::vector<dakt::string> result;
      result.reserve(sample.stack.size());

      for (const uint64t Address : sample.stack) {
        result.push_back(book.describe(Address));
      }

      return result;
    }

    void addCounters(const Counters& now) {
      const auto Change = [](auto before, auto after) -> decltype(after) {
        return after > before ? after - before : 0U;
      };

      const uint64t All      = (now.time - m_counters.time) * now.processors;
      const uint64t Idle     = Change(m_counters.idleCycles, now.idleCycles);

      m_report.processCycles = Change(m_counters.processCycles, now.processCycles);
      // What was neither idle nor ours
      m_report.otherCycles   = Change(Idle + m_report.processCycles, All);
      m_report.reads         = Change(m_counters.reads, now.reads);
      m_report.readBytes     = Change(m_counters.readBytes, now.readBytes);
      m_report.pageFaults    = Change(m_counters.pageFaults, now.pageFaults);
      // Windows only counts the reads of all programs together
      m_report.hardFaults =
        dakt::min(m_report.pageFaults, Change(m_counters.pageReads, now.pageReads));
    }

    void finish(const ThreadTable& table, uint64t now) {
      AddressBook book;

      addCounters(table.getCounters());
      m_report.end       = SwvkFrameLog::now();
      m_report.ticks     = now - m_since;
      m_report.seenTicks = now - m_first_look;
      m_report.threads   = table.getBusiest(book);

      for (const Sample& sample : m_samples) {
        m_report.samples.push_back({.ticks  = sample.time - m_since,
                                    .state  = sample.state.state,
                                    .reason = sample.state.reason,
                                    .stack  = describe(sample, book)});
      }

      for (const Sample& sample : m_workers) {
        m_report.workers.push_back({
         .look   = {.ticks  = sample.time - m_since,
                    .state  = sample.state.state,
                    .reason = sample.state.reason,
                    .stack  = describeFunctions(sample, book)},
         .thread = sample.thread,
         .ran    = sample.ran,
         .span   = sample.span
        });
      }

      m_report.modules = book.getModules();
      m_since          = 0U;

      const dakt::scoped_lock Lock(m_sampler->m_report_mutex);

      if (m_sampler->m_reports.size() < kMaxReports) {
        m_sampler->m_reports.push_back(dakt::move(m_report));
      }
    }
};

SwvkStallSampler::SwvkStallSampler()
    : m_thread([this] -> void { run(); }) {
}

SwvkStallSampler::~SwvkStallSampler() {
  if (this_thread::isInModuleDetachment()) {
    // The thread is gone already
    if (m_thread.joinable()) {
      m_thread.detach();
    }

    return;
  }

  try {
    m_is_stopped = true;
    m_thread.join();
  } catch (...) {
    // It would go on using this object
    dakt::terminate();
  }

  for (const Watch& watch : m_watches) {
    if (watch.handle != nullptr) {
      ::CloseHandle(watch.handle);
    }
  }
}

auto SwvkStallSampler::take() -> dakt::vector<SwvkStallReport> {
  const dakt::scoped_lock Lock(m_report_mutex);
  return dakt::exchange(m_reports, {});
}

void SwvkStallSampler::setThread(Watch& watch) noexcept {
  constexpr DWORD kAccess = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION;

  // The function wants to give both
  ULONG_PTR low           = 0U;
  ULONG_PTR high          = 0U;
  ::GetCurrentThreadStackLimits(&low, &high);

  HANDLE                  hThread = ::OpenThread(kAccess, FALSE, ::GetCurrentThreadId());

  const dakt::scoped_lock Lock(watch.mutex);
  HANDLE                  hOld = dakt::exchange(watch.handle, hThread);
  watch.stackHigh              = high;
  watch.thread.store(this_thread::getId(), dakt::memory_order_relaxed);

  if (hOld != nullptr) {
    ::CloseHandle(hOld);
  }
}

void SwvkStallSampler::run() {
  // Time between two looks, in units of 0.1 us: 2 ms
  constexpr int64t kInterval = 20'000;

  env::setThreadName("swvk-stalls");

  // It has to get a processor when others do not, and only needs it for a moment
  ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

  // The normal timer is as slow as 15.6 ms, and a faster one would be faster for the game as well
  HANDLE hTimer = ::CreateWaitableTimerExW(
    nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);

  if (hTimer == nullptr) {
    Logger::warn("SwvkStallSampler: There is no timer that is precise enough");
    return;
  }

  try {
    const uint64t FirstTick = __rdtsc();
    const int64t  FirstTime = SwvkFrameLog::now();
    // Each remembers the processor time at the begin of its own stall
    ThreadTable gameTable;
    ThreadTable presentTable;
    Observer    game(*this, SwvkStallPlace::kGame);
    Observer    present(*this, SwvkStallPlace::kPresent);

    while (!m_is_stopped) {
      LARGE_INTEGER due = {};
      due.QuadPart      = -kInterval;

      if (::SetWaitableTimer(hTimer, &due, 0, nullptr, nullptr, FALSE)
          == FALSE
          || ::WaitForSingleObject(hTimer, INFINITE)
          != WAIT_OBJECT_0) {
        break;
      }

      const auto   Ticks       = static_cast<double>(__rdtsc() - FirstTick);
      const auto   Time        = static_cast<double>(SwvkFrameLog::now() - FirstTime);
      const double dTicksPerMs = Ticks * kNsPerMs / Time;

      game.update(gameTable, dTicksPerMs);
      present.update(presentTable, dTicksPerMs);
    }
  } catch (const dakt::exception& e) {
    Logger::error(dakt::format("SwvkStallSampler: {}", e.what()));
  }

  ::CloseHandle(hTimer);
}

DAKTLIB_END_NAMESPACE_SWVK
