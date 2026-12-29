/// @file thread.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Threads, mutexes and condition variables built on Win32
/// @version 0.1
/// @date 2026-12-21

#ifndef SWVK_UTIL_THREAD_HXX
#define SWVK_UTIL_THREAD_HXX

#include <core/config>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <utility>

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Thread priority
enum class ThreadPriority : uint8t {
  kNormal,
  kLowest,
};

/// @brief Function a thread runs
using ThreadProc = dakt::function<void()>;

/// @brief State shared between a thread and the Thread object that owns it
///
/// Starts with two references: one for the running thread and one for the owner.
struct ThreadData {
    explicit ThreadData(ThreadProc&& threadProc)
        : proc(dakt::move(threadProc)) {}

    ThreadData(const ThreadData&)                    = delete;
    ThreadData(ThreadData&&)                         = delete;
    auto operator=(const ThreadData&) -> ThreadData& = delete;
    auto operator=(ThreadData&&) -> ThreadData&      = delete;

    ~ThreadData() {
      if (handle != nullptr) {
        ::CloseHandle(handle);
      }
    }

    void decRef() noexcept {
      if (refs.fetch_sub(1U) == 1U) {
        delete this;
      }
    }

    HANDLE                handle = nullptr;
    DWORD                 id     = 0U;
    dakt::atomic<uint32t> refs   = {2U};
    ThreadProc            proc;
};

/// @brief Thread
///
/// Uses plain Win32 threads. Like @c std::thread, the destructor terminates the program if the
/// thread is still joinable.
class Thread {

  public:
    Thread() noexcept = default;

    /// @brief Starts a thread that runs @p proc
    /// @throws dakt::system_error if the thread cannot be created
    explicit Thread(ThreadProc&& proc);

    Thread(Thread&& other) noexcept
        : m_data(dakt::exchange(other.m_data, nullptr)) {}

    auto operator=(Thread&& other) noexcept -> Thread& {
      ThreadData* pData = dakt::exchange(other.m_data, nullptr);

      if (m_data != nullptr) {
        m_data->decRef();
      }

      m_data = pData;
      return *this;
    }

    Thread(const Thread&)                    = delete;
    auto operator=(const Thread&) -> Thread& = delete;

    ~Thread();

    [[nodiscard]] auto joinable() const noexcept -> bool { return m_data != nullptr; }

    /// @brief Waits for the thread to finish
    /// @throws dakt::system_error if the thread is not joinable or is the calling thread
    void join();

    void detach() noexcept {
      m_data->decRef();
      m_data = nullptr;
    }

    void swap(Thread& other) noexcept { dakt::swap(m_data, other.m_data); }

    void setPriority(ThreadPriority priority) noexcept;

    /// @returns Number of logical processors
    [[nodiscard]] static auto hardwareConcurrency() noexcept -> uint32t;

  private:
    ThreadData*        m_data = nullptr;

    static auto WINAPI threadProc(void* arg) -> DWORD;
};

namespace this_thread {

inline void yield() noexcept {
  ::SwitchToThread();
}

/// @returns Identifier of the calling thread, never 0
[[nodiscard]] inline auto getId() noexcept -> uint32t {
  return uint32t{::GetCurrentThreadId()};
}

/// @returns Whether the process is shutting down and DLLs are being detached
[[nodiscard]] auto isInModuleDetachment() noexcept -> bool;

/// @brief Changes the priority of the calling thread
void setPriority(ThreadPriority priority) noexcept;

/// @brief Declares the calling thread as one that nobody waits for in general
///
/// Without this, @ref LowPriorityScope does nothing.
void setBackground() noexcept;

} // namespace this_thread

/// @brief Gives a thread of this process the normal priority
///
/// For threads that wait for one with a lower priority. That one may not get any processor time
/// while others with normal priority keep all processors busy.
/// @param threadId What @ref this_thread::getId returns on the thread. 0 does nothing.
void raiseThreadPriority(uint32t threadId) noexcept;

/// @brief Lets threads that wait for a piece of work speed it up
///
/// Belongs to the work, and outlives it. A thread in the background may do the work with a low
/// priority, and gets no processor time while others keep all processors busy. Whoever has to wait
/// calls @ref hurry first.
class WorkPriority {

  public:
    /// @brief Asks for the work to be done with normal priority from now on
    ///
    /// Works whether it has begun or not. Does nothing if the calling thread is in the background
    /// itself, unless somebody waits for what that one does.
    void               hurry() noexcept;

    [[nodiscard]] auto isUrgent() const noexcept -> bool { return m_is_urgent.load(); }

  private:
    friend class BackgroundWork;

    /// The thread that does the work, 0 if there is none
    dakt::atomic<uint32t> m_thread    = {0U};
    dakt::atomic<bool>    m_is_urgent = {false};
};

/// @brief Declares that the calling thread does a piece of work, as long as this object exists
///
/// Work can contain other work. The thread is in a hurry if somebody waits for any part.
class BackgroundWork {

  public:
    explicit BackgroundWork(WorkPriority& priority) noexcept;
    ~BackgroundWork();

    BackgroundWork(const BackgroundWork&)                    = delete;
    BackgroundWork(BackgroundWork&&)                         = delete;
    auto operator=(const BackgroundWork&) -> BackgroundWork& = delete;
    auto operator=(BackgroundWork&&) -> BackgroundWork&      = delete;

    /// @returns Whether anybody waits for what the calling thread does
    [[nodiscard]] static auto isCurrentUrgent() noexcept -> bool;

  private:
    WorkPriority*         m_priority = nullptr;
    const BackgroundWork* m_outer    = nullptr;
};

/// @brief Gives a thread in the background a low priority, as long as this object exists
///
/// For the parts that take long. Do not hold a lock that others need, unless they call
/// @ref WorkPriority::hurry before they wait for it: a thread that gets no processor time does not
/// release it. This is why such a thread has a normal priority everywhere else.
class LowPriorityScope {

  public:
    LowPriorityScope() noexcept;
    ~LowPriorityScope();

    LowPriorityScope(const LowPriorityScope&)                    = delete;
    LowPriorityScope(LowPriorityScope&&)                         = delete;
    auto operator=(const LowPriorityScope&) -> LowPriorityScope& = delete;
    auto operator=(LowPriorityScope&&) -> LowPriorityScope&      = delete;

  private:
    bool m_is_active = false;
};

/// @brief Mutex
///
/// Uses Win32 SRW locks, which Wine implements with futexes. Meets the standard @c Lockable
/// requirements, so it works with @c dakt::scoped_lock and @c dakt::unique_lock.
class Mutex {

  public:
    constexpr Mutex() noexcept             = default;
    ~Mutex()                               = default;

    Mutex(const Mutex&)                    = delete;
    Mutex(Mutex&&)                         = delete;
    auto operator=(const Mutex&) -> Mutex& = delete;
    auto operator=(Mutex&&) -> Mutex&      = delete;

    void lock() noexcept { ::AcquireSRWLockExclusive(&m_lock); }

    void unlock() noexcept { ::ReleaseSRWLockExclusive(&m_lock); }

    // NOLINTNEXTLINE(readability-identifier-naming)
    [[nodiscard]] auto try_lock() noexcept -> bool {
      return ::TryAcquireSRWLockExclusive(&m_lock) != 0;
    }

    [[nodiscard]] auto nativeHandle() noexcept -> PSRWLOCK { return &m_lock; }

  private:
    SRWLOCK m_lock = SRWLOCK_INIT;
};

/// @brief Locks a mutex that is held while a piece of work is done
/// @param mutex The mutex
/// @param priority Belongs to the work, which is sped up if this thread has to wait
[[nodiscard]] inline auto lockAndHurry(Mutex& mutex, WorkPriority& priority)
  -> dakt::unique_lock<Mutex> {
  dakt::unique_lock lock(mutex, dakt::try_to_lock);

  if (!lock.owns_lock()) {
    priority.hurry();
    lock.lock();
  }

  return lock;
}

/// @brief Shared mutex
///
/// Uses Win32 SRW locks. Meets the standard @c SharedLockable requirements, so it works with
/// @c dakt::shared_lock.
class SharedMutex {

  public:
    constexpr SharedMutex() noexcept                   = default;
    ~SharedMutex()                                     = default;

    SharedMutex(const SharedMutex&)                    = delete;
    SharedMutex(SharedMutex&&)                         = delete;
    auto operator=(const SharedMutex&) -> SharedMutex& = delete;
    auto operator=(SharedMutex&&) -> SharedMutex&      = delete;

    void lock() noexcept { ::AcquireSRWLockExclusive(&m_lock); }

    void unlock() noexcept { ::ReleaseSRWLockExclusive(&m_lock); }

    // NOLINTNEXTLINE(readability-identifier-naming)
    [[nodiscard]] auto try_lock() noexcept -> bool {
      return ::TryAcquireSRWLockExclusive(&m_lock) != 0;
    }

    // NOLINTNEXTLINE(readability-identifier-naming)
    void lock_shared() noexcept { ::AcquireSRWLockShared(&m_lock); }

    // NOLINTNEXTLINE(readability-identifier-naming)
    void unlock_shared() noexcept { ::ReleaseSRWLockShared(&m_lock); }

    // NOLINTNEXTLINE(readability-identifier-naming)
    [[nodiscard]] auto try_lock_shared() noexcept -> bool {
      return ::TryAcquireSRWLockShared(&m_lock) != 0;
    }

  private:
    SRWLOCK m_lock = SRWLOCK_INIT;
};

/// @brief Recursive mutex
///
/// Uses Win32 critical sections. Meets the standard @c Lockable requirements.
class RecursiveMutex {

  public:
    RecursiveMutex() noexcept { ::InitializeCriticalSection(&m_lock); }
    ~RecursiveMutex() { ::DeleteCriticalSection(&m_lock); }

    RecursiveMutex(const RecursiveMutex&)                    = delete;
    RecursiveMutex(RecursiveMutex&&)                         = delete;
    auto operator=(const RecursiveMutex&) -> RecursiveMutex& = delete;
    auto operator=(RecursiveMutex&&) -> RecursiveMutex&      = delete;

    void lock() noexcept { ::EnterCriticalSection(&m_lock); }

    void unlock() noexcept { ::LeaveCriticalSection(&m_lock); }

    // NOLINTNEXTLINE(readability-identifier-naming)
    [[nodiscard]] auto try_lock() noexcept -> bool {
      return ::TryEnterCriticalSection(&m_lock) != 0;
    }

  private:
    CRITICAL_SECTION m_lock{};
};

/// @brief Condition variable that works with @c dakt::unique_lock<Mutex>
///
/// Uses Win32 condition variables on SRW locks. Timed waits follow the standard semantics:
/// the predicate overloads keep waiting through spurious wake-ups until the deadline.
class ConditionVariable {

  public:
    using Lock = dakt::unique_lock<Mutex>;

    ConditionVariable() noexcept { ::InitializeConditionVariable(&m_cond); }

    ~ConditionVariable()                                           = default;

    ConditionVariable(const ConditionVariable&)                    = delete;
    ConditionVariable(ConditionVariable&&)                         = delete;
    auto operator=(const ConditionVariable&) -> ConditionVariable& = delete;
    auto operator=(ConditionVariable&&) -> ConditionVariable&      = delete;

    void notifyOne() noexcept { ::WakeConditionVariable(&m_cond); }

    void notifyAll() noexcept { ::WakeAllConditionVariable(&m_cond); }

    /// @brief Waits until notified. May wake up spuriously.
    void wait(Lock& lock) {
      ::SleepConditionVariableSRW(&m_cond, lock.mutex()->nativeHandle(), INFINITE, 0U);
    }

    /// @brief Waits until @p pred returns @c true
    template <typename Predicate> void wait(Lock& lock, Predicate pred) {
      while (!pred()) {
        wait(lock);
      }
    }

    /// @brief Waits until notified or until @p timeout has passed
    template <typename Rep, typename Period>
    auto waitFor(Lock& lock, const dakt::chrono::duration<Rep, Period>& timeout)
      -> dakt::cv_status {
      // Round up so that a short timeout does not turn into a busy loop, and stay below INFINITE
      using Milliseconds   = dakt::chrono::duration<int64t, dakt::milli>;
      const int64t Count   = dakt::chrono::ceil<Milliseconds>(timeout).count();
      const auto   Timeout = static_cast<DWORD>(dakt::clamp<int64t>(Count, 0, INFINITE - 1U));

      return ::SleepConditionVariableSRW(&m_cond, lock.mutex()->nativeHandle(), Timeout, 0U) != 0
               ? dakt::cv_status::no_timeout
               : dakt::cv_status::timeout;
    }

    /// @brief Waits until @p pred returns @c true or until @p timeout has passed
    /// @returns The result of @p pred when the wait ended
    template <typename Rep, typename Period, typename Predicate>
    auto waitFor(Lock& lock, const dakt::chrono::duration<Rep, Period>& timeout, Predicate pred)
      -> bool {
      return waitUntil(lock, dakt::chrono::steady_clock::now() + timeout, dakt::move(pred));
    }

    /// @brief Waits until notified or until @p time is reached
    template <typename Clock, typename Duration>
    auto waitUntil(Lock& lock, const dakt::chrono::time_point<Clock, Duration>& time)
      -> dakt::cv_status {
      const auto Now = Clock::now();
      return Now < time ? waitFor(lock, time - Now) : dakt::cv_status::timeout;
    }

    /// @brief Waits until @p pred returns @c true or until @p time is reached
    /// @returns The result of @p pred when the wait ended
    template <typename Clock, typename Duration, typename Predicate>
    auto waitUntil(Lock&                                            lock,
                   const dakt::chrono::time_point<Clock, Duration>& time,
                   Predicate                                        pred) -> bool {
      while (!pred()) {
        // The system may end a wait a little before its timeout, by less than a timer tick. Only
        // the clock says whether the time is reached; if not, wait for the rest.
        if (waitUntil(lock, time) == dakt::cv_status::timeout && Clock::now() >= time) {
          return pred();
        }
      }

      return true;
    }

  private:
    CONDITION_VARIABLE m_cond{};
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_THREAD_HXX
