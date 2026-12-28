/// @file thread.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Threads, mutexes and condition variables built on Win32
/// @version 0.1
/// @date 2026-12-21

#include <core/config>

#include <exception>
#include <memory>
#include <system_error>
#include <utility>

#include <com/include.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

auto convertPriority(ThreadPriority priority) noexcept -> int {
  return priority == ThreadPriority::kLowest ? THREAD_PRIORITY_LOWEST : THREAD_PRIORITY_NORMAL;
}

/// @brief What a thread does in the background
struct BackgroundState {
    /// The innermost piece of work
    const BackgroundWork* work         = nullptr;
    bool                  isBackground = false;
    /// Whether there is a @ref LowPriorityScope
    bool isLow                         = false;
};

auto backgroundState() noexcept -> BackgroundState& {
  thread_local BackgroundState state;
  return state;
}

} // namespace

Thread::Thread(ThreadProc&& proc) {
  constexpr SIZE_T kStackSize = 0x100000U;

  auto             data       = dakt::make_unique<ThreadData>(dakt::move(proc));
  data->handle                = ::CreateThread(nullptr,
                                               kStackSize,
                                               &Thread::threadProc,
                                               data.get(),
                                               STACK_SIZE_PARAM_IS_A_RESERVATION,
                                               &data->id);

  if (data->handle == nullptr) {
    throw dakt::system_error(dakt::make_error_code(dakt::errc::resource_unavailable_try_again),
                             "Failed to create thread");
  }

  // The thread and this object now hold one reference each
  m_data = data.release();
}

Thread::~Thread() {
  if (joinable()) {
    dakt::terminate();
  }
}

void Thread::join() {
  if (!joinable()) {
    throw dakt::system_error(dakt::make_error_code(dakt::errc::invalid_argument),
                             "Thread not joinable");
  }

  if (m_data->id == ::GetCurrentThreadId()) {
    throw dakt::system_error(dakt::make_error_code(dakt::errc::resource_deadlock_would_occur),
                             "Cannot join current thread");
  }

  if (::WaitForSingleObjectEx(m_data->handle, INFINITE, FALSE) == WAIT_FAILED) {
    throw dakt::system_error(dakt::make_error_code(dakt::errc::invalid_argument),
                             "Joining thread failed");
  }

  detach();
}

void Thread::setPriority(ThreadPriority priority) noexcept {
  if (m_data != nullptr) {
    ::SetThreadPriority(m_data->handle, convertPriority(priority));
  }
}

void this_thread::setPriority(ThreadPriority priority) noexcept {
  ::SetThreadPriority(::GetCurrentThread(), convertPriority(priority));
}

void this_thread::setBackground() noexcept {
  backgroundState().isBackground = true;
}

void raiseThreadPriority(uint32t threadId) noexcept {
  HANDLE hThread = threadId != 0U ? ::OpenThread(THREAD_SET_INFORMATION, FALSE, threadId) : nullptr;

  if (hThread != nullptr) {
    ::SetThreadPriority(hThread, THREAD_PRIORITY_NORMAL);
    ::CloseHandle(hThread);
  }
}

void WorkPriority::hurry() noexcept {
  if (backgroundState().isBackground && !BackgroundWork::isCurrentUrgent()) {
    return;
  }

  // In this order: the other thread looks at the flag after it has lowered its priority
  m_is_urgent.store(true);
  raiseThreadPriority(m_thread.load());
}

BackgroundWork::BackgroundWork(WorkPriority& priority) noexcept
    : m_priority(&priority)
    , m_outer(dakt::exchange(backgroundState().work, this)) {
  priority.m_thread.store(this_thread::getId());
}

BackgroundWork::~BackgroundWork() {
  m_priority->m_thread.store(0U);
  backgroundState().work = m_outer;
}

auto BackgroundWork::isCurrentUrgent() noexcept -> bool {
  for (const BackgroundWork* pWork = backgroundState().work; pWork != nullptr;
       pWork                       = pWork->m_outer) {
    if (pWork->m_priority->isUrgent()) {
      return true;
    }
  }

  return false;
}

LowPriorityScope::LowPriorityScope() noexcept {
  BackgroundState& state = backgroundState();

  if (!state.isBackground || state.isLow) {
    return;
  }

  m_is_active = true;
  state.isLow = true;
  this_thread::setPriority(ThreadPriority::kLowest);

  // Somebody may have raised the priority right before that
  if (BackgroundWork::isCurrentUrgent()) {
    this_thread::setPriority(ThreadPriority::kNormal);
  }
}

LowPriorityScope::~LowPriorityScope() {
  if (m_is_active) {
    this_thread::setPriority(ThreadPriority::kNormal);
    backgroundState().isLow = false;
  }
}

auto Thread::hardwareConcurrency() noexcept -> uint32t {
  SYSTEM_INFO info = {};
  ::GetSystemInfo(&info);
  return info.dwNumberOfProcessors;
}

auto WINAPI Thread::threadProc(void* arg) -> DWORD {
  auto* pData    = static_cast<ThreadData*>(arg);
  DWORD exitCode = 0U;

  try {
    pData->proc();
  } catch (...) {
    exitCode = 1U;
  }

  pData->decRef();
  return exitCode;
}

namespace this_thread {

auto isInModuleDetachment() noexcept -> bool {
  using ShutdownInProgressFn            = BOOLEAN(NTAPI*)();

  static const auto kShutdownInProgress = util::procAddress<ShutdownInProgressFn>(
    ::GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress");

  return kShutdownInProgress != nullptr && kShutdownInProgress() != 0;
}

} // namespace this_thread

DAKTLIB_END_NAMESPACE_SWVK
