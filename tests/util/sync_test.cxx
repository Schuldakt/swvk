/// @file sync_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the spin locks, the scoped device lock and the fence under contention
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <mutex>
#include <string_view>

#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <sync/scoped.hxx>
#include <sync/signal.hxx>
#include <sync/spinlock.hxx>
#include <sync/ticketlock.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr usize   kThreadCount = 4U;
constexpr uint32t kIterations  = 20'000U;

/// @brief Increments an unprotected counter from several threads; any lost update shows a broken
///        lock
template <typename Lock> void checkMutualExclusion(test::Checker& checker, dakt::string_view what) {
  Lock                              lock;
  uint64t                           counter = 0U;

  dakt::array<Thread, kThreadCount> threads;

  for (auto& thread : threads) {
    thread = Thread([&lock, &counter] -> void {
      for (uint32t i = 0U; i < kIterations; i++) {
        const dakt::scoped_lock Guard(lock);
        counter += 1U;
      }
    });
  }

  for (auto& thread : threads) {
    thread.join();
  }

  checker.check(counter == uint64t{kThreadCount} * kIterations, what);
  checker.check(lock.try_lock(), "free lock can be taken");
  checker.check(!lock.try_lock(), "held lock cannot be taken again");
  lock.unlock();
}

void checkScopedDeviceLock(test::Checker& checker) {
  sync::ScopedDeviceLock disabled(false);
  {
    const auto Outer = disabled.acquire();
    const auto Inner = disabled.acquire();
  }

  sync::ScopedDeviceLock            lock(true);
  uint64t                           counter = 0U;

  dakt::array<Thread, kThreadCount> threads;

  for (auto& thread : threads) {
    thread = Thread([&lock, &counter] -> void {
      for (uint32t i = 0U; i < kIterations; i++) {
        const auto Outer  = lock.acquire();
        // The same thread can take the lock again without blocking
        const auto Inner  = lock.acquire();
        counter          += 1U;
      }
    });
  }

  for (auto& thread : threads) {
    thread.join();
  }

  checker.check(counter == uint64t{kThreadCount} * kIterations, "ScopedDeviceLock excludes");
}

void checkFence(test::Checker& checker) {
  constexpr uint64t     kTarget = 3U;

  const Rc<sync::Fence> Fence   = makeRc<sync::Fence>(1U);
  checker.check(Fence->value() == 1U, "fence starts at its initial value");

  // A value that has been reached already does not block
  Fence->wait(1U);

  Thread          signaller([Fence] -> void {
    Fence->signal(2U);
    Fence->signal(kTarget);
  });

  sync::SyncPoint point(Fence, kTarget);
  point.synchronize();
  checker.check(Fence->value() == kTarget, "synchronize waits for the value");

  // The sync point lets go of the signal after the first wait
  point.synchronize();
  signaller.join();
}

auto run() -> int {
  test::Checker checker;

  checkMutualExclusion<sync::Spinlock>(checker, "Spinlock excludes");
  checkMutualExclusion<sync::TicketLock>(checker, "TicketLock excludes");
  checkScopedDeviceLock(checker);
  checkFence(checker);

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
