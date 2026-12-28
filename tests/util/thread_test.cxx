/// @file thread_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks Thread, Mutex and ConditionVariable against the std semantics DXVK relies on
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <utility>

#include <com/include.hxx>
#include <support/check.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr dakt::chrono::milliseconds kShortWait{20};
constexpr dakt::chrono::seconds      kLongWait{30};

void                                 checkThread(test::Checker& checker) {
  Thread empty;
  checker.check(!empty.joinable(), "default thread is not joinable");
  checker.check(Thread::hardwareConcurrency() > 0U, "hardwareConcurrency");

  const uint32t         MainId  = this_thread::getId();
  dakt::atomic<uint32t> otherId = {0U};

  Thread                thread([&otherId] -> void { otherId = this_thread::getId(); });
  checker.check(thread.joinable(), "started thread is joinable");

  Thread moved = dakt::move(thread);
  checker.check(moved.joinable(), "move keeps the thread");

  moved.setPriority(ThreadPriority::kLowest);
  moved.setPriority(ThreadPriority::kNormal);
  moved.join();

  checker.check(!moved.joinable(), "joined thread is not joinable");
  checker.check(MainId != 0U && otherId != 0U && otherId != MainId, "thread ids are unique");
  checker.check(this_thread::getId() == MainId, "thread id is stable");
  checker.check(!this_thread::isInModuleDetachment(), "not in module detachment");
}

void checkTimedWaits(test::Checker& checker) {
  Mutex                   mutex;
  ConditionVariable       cond;
  ConditionVariable::Lock lock(mutex);

  const auto              Start = dakt::chrono::steady_clock::now();
  checker.check(!cond.waitFor(lock, kShortWait, [] -> bool { return false; }), "waitFor times out");
  checker.check(dakt::chrono::steady_clock::now() - Start >= kShortWait,
                "waitFor with a predicate waits for the whole timeout");

  checker.check(cond.waitFor(lock, kLongWait, [] -> bool { return true; }),
                "waitFor returns at once when the predicate holds");

  const auto Past = dakt::chrono::steady_clock::now() - kShortWait;
  checker.check(cond.waitUntil(lock, Past) == dakt::cv_status::timeout,
                "waitUntil a past time times out");
  checker.check(!cond.waitUntil(lock, Past, [] -> bool { return false; }),
                "waitUntil a past time reports the predicate");

  // Upstream passed `now - time` here, which waited forever on Windows
  const auto BeforeFuture = dakt::chrono::steady_clock::now();
  checker.check(cond.waitUntil(lock, BeforeFuture + kShortWait)
                  == dakt::cv_status::timeout
                  || dakt::chrono::steady_clock::now()
                  - BeforeFuture
                  < kLongWait,
                "waitUntil a future time returns");
}

void checkNotify(test::Checker& checker) {
  Mutex             mutex;
  ConditionVariable cond;
  bool              ready = false;
  bool              done  = false;

  Thread            waiter([&] -> void {
    ConditionVariable::Lock lock(mutex);
    cond.wait(lock, [&ready] -> bool { return ready; });
    done = true;
    cond.notifyAll();
  });

  {
    const dakt::scoped_lock Lock(mutex);
    ready = true;
  }
  cond.notifyOne();

  {
    ConditionVariable::Lock lock(mutex);
    checker.check(cond.waitFor(lock, kLongWait, [&done] -> bool { return done; }),
                  "notified thread ran and notified back");
  }

  waiter.join();
}

/// @returns Priority of the calling thread as Windows counts it
auto getPriority() noexcept -> int {
  return ::GetThreadPriority(::GetCurrentThread());
}

/// Only threads in the background change their priority, and only within the scope
void checkLowPriority(test::Checker& checker) {
  {
    const LowPriorityScope Low;
    checker.check(getPriority() == THREAD_PRIORITY_NORMAL, "an ordinary thread stays as it is");
  }

  Thread([&checker] -> void {
    this_thread::setBackground();
    checker.check(getPriority() == THREAD_PRIORITY_NORMAL, "normal outside of a scope");

    WorkPriority outer;
    WorkPriority inner;

    {
      const BackgroundWork   OuterWork(outer);
      const LowPriorityScope Low;
      checker.check(getPriority() == THREAD_PRIORITY_LOWEST, "low inside");

      {
        const LowPriorityScope Nested;
      }

      checker.check(getPriority() == THREAD_PRIORITY_LOWEST, "only the outer scope counts");
    }

    checker.check(getPriority() == THREAD_PRIORITY_NORMAL, "normal afterwards");

    // A thread in the background cannot speed up others, unless somebody waits for its own work
    inner.hurry();
    checker.check(!inner.isUrgent(), "nobody is in a hurry");
  }).join();
}

/// Work is sped up whether it has begun or not, and as part of other work
void checkHurry(test::Checker& checker) {
  WorkPriority before;
  before.hurry();

  Thread([&checker, &before] -> void {
    this_thread::setBackground();

    WorkPriority         inner;

    const BackgroundWork Work(before);
    const BackgroundWork InnerWork(inner);

    {
      const LowPriorityScope Low;
      checker.check(getPriority() == THREAD_PRIORITY_NORMAL, "somebody waits already");
    }

    WorkPriority other;
    other.hurry();
    checker.check(other.isUrgent(), "a hurry is passed on");
  }).join();

  // A thread that waits for a lock speeds up the one that holds it
  Mutex              mutex;
  WorkPriority       priority;
  dakt::atomic<bool> isHeld = {false};
  dakt::atomic<bool> raised = {false};

  Thread             worker([&] -> void {
    this_thread::setBackground();

    const auto             Lock = lockAndHurry(mutex, priority);
    const BackgroundWork   Work(priority);
    const LowPriorityScope Low;
    isHeld.store(true);
    isHeld.notify_all();

    // Until the other thread waits, or the test has failed
    const auto Deadline = dakt::chrono::steady_clock::now() + kLongWait;

    while (
      getPriority() != THREAD_PRIORITY_NORMAL && dakt::chrono::steady_clock::now() < Deadline) {
      this_thread::yield();
    }

    raised.store(getPriority() == THREAD_PRIORITY_NORMAL);
  });

  isHeld.wait(false);

  {
    const auto Lock = lockAndHurry(mutex, priority);
    checker.check(Lock.owns_lock() && raised.load(), "whoever holds the lock is sped up");
  }

  worker.join();
}

auto run() -> int {
  test::Checker checker;

  checkThread(checker);
  checkTimedWaits(checker);
  checkNotify(checker);
  checkLowPriority(checker);
  checkHurry(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
