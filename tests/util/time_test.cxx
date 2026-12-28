/// @file time_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks HighResolutionClock conversions and the accuracy of Sleep
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <chrono>
#include <cstdlib>
#include <string_view>

#include <log/log.hxx>
#include <support/check.hxx>
#include <util/sleep.hxx>
#include <util/time.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

void checkClock(test::Checker& checker) {
  constexpr dakt::chrono::milliseconds kSpan(250);

  const auto                           T0 = HighResolutionClock::now();
  const auto                           T1 = HighResolutionClock::now();
  checker.check(T1 >= T0 && HighResolutionClock::is_steady, "clock does not go backwards");

  checker.check(HighResolutionClock::getFrequency() > 0, "frequency");

  // One second of ticks is the frequency, and counters convert to time points at that rate
  const int64t Second = HighResolutionClock::getTicks(dakt::chrono::seconds(1));
  checker.check(Second == HighResolutionClock::getFrequency(), "one second of ticks");

  const int64t Ticks = HighResolutionClock::getTicks(kSpan);
  checker.check(HighResolutionClock::getTimeFromCounter(Ticks)
                  - HighResolutionClock::getTimeFromCounter(0)
                  == kSpan,
                "ticks convert back to the duration");

  const int64t Counter = HighResolutionClock::getCounter();
  const auto   Now     = HighResolutionClock::now();
  checker.check(HighResolutionClock::getTimeFromCounter(Counter) <= Now,
                "the counter and now() share a time base");
}

void checkSleep(test::Checker& checker) {
  constexpr dakt::chrono::milliseconds kDuration(5);
  constexpr dakt::chrono::milliseconds kSlack(50);

  const auto                           T0 = HighResolutionClock::now();
  const auto                           T1 = Sleep::sleepFor(T0, kDuration);

  checker.check(T1 - T0 >= kDuration, "sleepFor sleeps at least the requested time");
  checker.check(T1 - T0 < kDuration + kSlack, "sleepFor does not oversleep by much");
  checker.check(HighResolutionClock::now() >= T1, "the returned time has passed");

  checker.check(Sleep::sleepFor(T1, -kDuration) == T1, "a negative duration returns at once");

  const auto T2 = Sleep::sleepUntil(T1, T1 + kDuration);
  checker.check(T2 - T1 >= kDuration, "sleepUntil reaches the target");
  checker.check(Sleep::sleepUntil(T2, T1) == T2, "a target in the past returns at once");
}

auto run() -> int {
  test::Checker checker;

  checkClock(checker);
  checkSleep(checker);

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
