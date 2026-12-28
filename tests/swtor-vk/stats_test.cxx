/// @file stats_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the stat counters and the signal tracker
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>

#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <swtor-vk/signal.hxx>
#include <swtor-vk/stats.hxx>
#include <sync/signal.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

void checkCounters(test::Checker& checker) {
  constexpr uint64t kDraws   = 120U;
  constexpr uint64t kSubmits = 7U;

  SwvkStatCounters  counters;
  checker.check(counters.getCtr(SwvkStatCounter::kCmdDrawCalls)
                  == 0U
                  && counters.getCtr(SwvkStatCounter::kDescriptorCopyBusyTicks)
                  == 0U,
                "counters start at zero");

  counters.setCtr(SwvkStatCounter::kCmdDrawCalls, kDraws);
  counters.addCtr(SwvkStatCounter::kQueueSubmitCount, kSubmits);
  counters.addCtr(SwvkStatCounter::kQueueSubmitCount, 1U);
  checker.check(counters.getCtr(SwvkStatCounter::kCmdDrawCalls)
                  == kDraws
                  && counters.getCtr(SwvkStatCounter::kQueueSubmitCount)
                  == kSubmits
                  + 1U,
                "set and add");

  SwvkStatCounters earlier = counters;
  counters.addCtr(SwvkStatCounter::kCmdDrawCalls, 3U);

  const SwvkStatCounters Delta = counters.diff(earlier);
  checker.check(Delta.getCtr(SwvkStatCounter::kCmdDrawCalls)
                  == 3U
                  && Delta.getCtr(SwvkStatCounter::kQueueSubmitCount)
                  == 0U,
                "diff");

  earlier.merge(Delta);
  checker.check(earlier.getCtr(SwvkStatCounter::kCmdDrawCalls) == kDraws + 3U, "merge");

  earlier.clrCtr(SwvkStatCounter::kCmdDrawCalls);
  checker.check(earlier.getCtr(SwvkStatCounter::kCmdDrawCalls)
                  == 0U
                  && earlier.getCtr(SwvkStatCounter::kQueueSubmitCount)
                  == kSubmits
                  + 1U,
                "clrCtr resets one counter");

  earlier.reset();
  checker.check(earlier.getCtr(SwvkStatCounter::kQueueSubmitCount) == 0U, "reset");
}

void checkSignalTracker(test::Checker& checker) {
  constexpr uint64t     kHigh  = 9U;
  constexpr uint64t     kLow   = 4U;

  const Rc<sync::Fence> First  = makeRc<sync::Fence>();
  const Rc<sync::Fence> Second = makeRc<sync::Fence>();

  SwvkSignalTracker     tracker;
  tracker.add(First, kHigh);
  tracker.add(Second, kLow);

  // Upstream tracked this a second time and signalled the lower value last
  tracker.add(First, kLow);
  checker.check(First->value() == 0U && Second->value() == 0U,
                "nothing is signalled before notify");

  tracker.notify();
  checker.check(First->value() == kHigh, "a signal ends at the highest value it was added with");
  checker.check(Second->value() == kLow, "each signal gets its own value");

  tracker.reset();
  First->signal(0U);
  tracker.notify();
  checker.check(First->value() == 0U, "a reset tracker notifies nothing");
}

auto run() -> int {
  test::Checker checker;

  checkCounters(checker);
  checkSignalTracker(checker);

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
