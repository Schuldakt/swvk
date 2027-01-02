/// @file sleep.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Accurate sleeping for frame pacing
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <bit>
#include <chrono>
#include <format>
#include <mutex>
#include <thread>

#include <com/include.hxx>
#include <log/log.hxx>
#include <timeapi.h>
#include <util/library.hxx>
#include <util/sleep.hxx>
#include <util/time.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

FineTimer::FineTimer(uint32t period) noexcept
    : m_period(period != 0U && ::timeBeginPeriod(period) == TIMERR_NOERROR ? period : 0U) {
}

FineTimer::~FineTimer() {
  if (m_period != 0U) {
    ::timeEndPeriod(m_period);
  }
}

auto Sleep::instance() -> Sleep& {
  static Sleep sleeper;
  return sleeper;
}

void Sleep::initialize() {
  // Sleeps shorter than this many granules are spent spinning
  constexpr int64t        kThresholdGranules = 4;

  const dakt::scoped_lock Lock(m_mutex);

  if (m_initialized.load()) {
    return;
  }

  initializePlatformSpecifics();
  m_sleep_threshold = kThresholdGranules * m_sleep_granularity;

  m_initialized.store(true);
}

void Sleep::initializePlatformSpecifics() {
  using NtQueryTimerResolutionFn        = LONG(NTAPI*)(ULONG*, ULONG*, ULONG*);
  using NtSetTimerResolutionFn          = LONG(NTAPI*)(ULONG, BOOLEAN, ULONG*);

  constexpr double kTicksPerMicrosecond = 10.0;

  const HMODULE    Ntdll                = ::GetModuleHandleW(L"ntdll.dll");

  if (Ntdll == nullptr) {
    // Assume 1ms sleep granularity by default
    m_sleep_granularity = dakt::chrono::duration_cast<TimerDuration>(dakt::chrono::milliseconds(1));
    return;
  }

  m_nt_delay_execution = util::procAddress<NtDelayExecutionFn>(Ntdll, "NtDelayExecution");

  auto* pfnQueryTimerResolution =
    util::procAddress<NtQueryTimerResolutionFn>(Ntdll, "NtQueryTimerResolution");
  auto* pfnSetTimerResolution =
    util::procAddress<NtSetTimerResolutionFn>(Ntdll, "NtSetTimerResolution");

  ULONG min = 0U;
  ULONG max = 0U;
  ULONG cur = 0U;

  // Wine's implementation of these functions is a stub as of 6.10, which is fine since it uses
  // select() in NtDelayExecution. This is only relevant for Windows.
  if (pfnQueryTimerResolution != nullptr && pfnQueryTimerResolution(&min, &max, &cur) == 0) {
    m_sleep_granularity = TimerDuration(cur);

    if (pfnSetTimerResolution != nullptr && pfnSetTimerResolution(max, TRUE, &cur) == 0) {
      Logger::info(dakt::format("Setting timer interval to {} us",
                                static_cast<double>(max) / kTicksPerMicrosecond));
      m_sleep_granularity = TimerDuration(max);
    }
  }
}

auto Sleep::sleep(TimePoint t0, TimerDuration duration) -> TimePoint {
  // Share of the duration that is added to the part spent spinning
  constexpr int64t kSpinDivisor = 6;

  if (duration <= TimerDuration::zero()) {
    return t0;
  }

  // If necessary, initialize function pointers and some values
  if (!m_initialized.load()) {
    initialize();
  }

  // Busy-wait for the last couple of milliseconds since sleeping on Windows is highly inaccurate
  // and inconsistent.
  TimerDuration sleepThreshold = m_sleep_threshold;

  if (m_sleep_granularity != TimerDuration::zero()) {
    sleepThreshold += duration / kSpinDivisor;
  }

  TimerDuration remaining = duration;
  TimePoint     t1        = t0;

  while (remaining > sleepThreshold) {
    const TimerDuration SleepDuration = remaining - sleepThreshold;

    if (m_nt_delay_execution != nullptr) {
      // A negative value is a relative time
      auto ticks = dakt::bit_cast<LARGE_INTEGER>(int64t{-SleepDuration.count()});
      m_nt_delay_execution(FALSE, &ticks);
    } else {
      dakt::this_thread::sleep_for(SleepDuration);
    }

    t1         = HighResolutionClock::now();
    remaining -= dakt::chrono::duration_cast<TimerDuration>(t1 - t0);
    t0         = t1;
  }

  // Busy-wait until we have slept long enough
  while (remaining > TimerDuration::zero()) {
    t1         = HighResolutionClock::now();
    remaining -= dakt::chrono::duration_cast<TimerDuration>(t1 - t0);
    t0         = t1;
  }

  return t1;
}

DAKTLIB_END_NAMESPACE_SWVK
