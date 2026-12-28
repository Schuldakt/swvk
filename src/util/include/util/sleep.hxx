/// @file sleep.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Accurate sleeping for frame pacing
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_UTIL_SLEEP_HXX
#define SWVK_UTIL_SLEEP_HXX

#include <core/config>

#include <atomic>
#include <chrono>
#include <ratio>

#include <com/include.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Utility class for accurate sleeping
///
/// System sleeps are coarse and inconsistent, so this sleeps for most of the requested time and
/// spins for the rest.
class Sleep {

  public:
    using TimePoint = HighResolutionClock::time_point;

    /// @brief Sleeps for a given period of time
    /// @param t0 Current time
    /// @param duration Sleep duration
    /// @returns Time after sleep has finished
    template <typename Rep, typename Period>
    static auto sleepFor(TimePoint t0, dakt::chrono::duration<Rep, Period> duration) -> TimePoint {
      return instance().sleep(t0, dakt::chrono::duration_cast<TimerDuration>(duration));
    }

    /// @brief Sleeps until a given time point
    ///
    /// Convenience function that sleeps for the time difference between @p t1 and @p t0.
    /// @param t0 Current time
    /// @param t1 Target time
    /// @returns Time after sleep has finished
    static auto sleepUntil(TimePoint t0, TimePoint t1) -> TimePoint {
      return sleepFor(t0, t1 - t0);
    }

  private:
    // NtDelayExecution has units of 100ns
    static constexpr intmaxt kTicksPerSecond = 10'000'000;

    using TimerDuration      = dakt::chrono::duration<int64t, dakt::ratio<1, kTicksPerSecond>>;
    using NtDelayExecutionFn = LONG(NTAPI*)(BOOLEAN, LARGE_INTEGER*);

    NtDelayExecutionFn m_nt_delay_execution = nullptr;

    Mutex              m_mutex;
    dakt::atomic<bool> m_initialized       = {false};

    TimerDuration      m_sleep_granularity = TimerDuration::zero();
    TimerDuration      m_sleep_threshold   = TimerDuration::zero();

    Sleep()                                = default;

    /// @returns The one sleeper of the process
    static auto instance() -> Sleep&;

    void        initialize();
    void        initializePlatformSpecifics();

    auto        sleep(TimePoint t0, TimerDuration duration) -> TimePoint;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_SLEEP_HXX
