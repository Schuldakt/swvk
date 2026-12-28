/// @file frame_log.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the thread of the game waited for in each frame, and when each frame was done
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <ios>
#include <string>
#include <string_view>

#include <com/include.hxx>
#include <intrin.h>
#include <log/log.hxx>
#include <processthreadsapi.h>
#include <psapi.h>
#include <realtimeapiset.h>
#include <swtor-vk/frame_log.hxx>
#include <util/env.hxx>
#include <util/time.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr dakt::array<dakt::string_view, kFrameWaitCount> kWaitNames = {
 "backlog", "commands", "resource", "upload", "image", "latency", "submission", "creation"};

constexpr dakt::array<dakt::string_view, kFrameFlushCount> kFlushNames = {
 "target", "scene", "capacity", "present", "wait", "other"};

constexpr double kNsPerMs         = 1e6;
constexpr double kPercent         = 100.0;

/// Frames that take this long get a line in the log, in nanoseconds
constexpr int64t kSlowFrameTime   = 100'000'000;
/// Highest number of these lines
constexpr uint32t kMaxSlowLines   = 100U;

/// Draws are timed, and the probes run, in one of this many frames
constexpr uint64t kDetailInterval = 8U;

/// Steps of the loop that only depends on the clock of the processor, about 5 microseconds
constexpr uint32t kClockSteps     = 6'000U;
/// Factor and summand of a linear congruential generator, by Numerical Recipes. With an odd
/// distance, one with a power of two as modulus goes through all numbers.
constexpr uint32t kLcgFactor      = 1'664'525U;
constexpr uint32t kLcgSummand     = 1'013'904'223U;

/// Elements of the list for the cache misses: 4 MiB, too much for the cache of one core
constexpr usize kProbeSize        = usize{1U} << 20U;
/// Distance of neighbors in the list, an odd number
constexpr uint32t kProbeStride    = 611'953U;
/// Number of misses, about 5 microseconds
constexpr uint32t kProbeSteps     = 256U;

auto              toMs(int64t ns) noexcept -> double {
  return static_cast<double>(ns) / kNsPerMs;
}

/// @returns Share of the time in which the thread ran, in percent
auto getBusyShare(uint64t cycles, uint64t wallCycles) noexcept -> double {
  return wallCycles != 0U ? kPercent * static_cast<double>(cycles) / static_cast<double>(wallCycles)
                          : 0.0;
}

auto getThreadCycles() noexcept -> uint64t {
  ULONG64 cycles = 0U;
  ::QueryThreadCycleTime(::GetCurrentThread(), &cycles);
  return cycles;
}

/// @returns Time that this thread has spent in the system so far, in nanoseconds
auto getKernelTime() noexcept -> int64t {
  constexpr int64t kNsPerUnit = 100;
  constexpr int    kHighBits  = 32;

  FILETIME         created    = {};
  FILETIME         ended      = {};
  FILETIME         kernel     = {};
  FILETIME         user       = {};
  ::GetThreadTimes(::GetCurrentThread(), &created, &ended, &kernel, &user);

  return ((static_cast<int64t>(kernel.dwHighDateTime) << kHighBits) | kernel.dwLowDateTime)
         * kNsPerUnit;
}

auto getPageFaults() noexcept -> uint32t {
  PROCESS_MEMORY_COUNTERS counters = {};
  ::K32GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters));
  return counters.PageFaultCount;
}

} // namespace

void SwvkFrameTotals::add(const SwvkFrameRecord& record) noexcept {
  const int64t Time  = record.end - record.begin;

  frames            += 1U;
  time              += Time;
  cycles            += record.cycles;
  wallCycles        += record.wallCycles;

  if (Time > longest) {
    longest   = Time;
    longestId = record.frameId;
  }

  for (usize i = 0U; i < kFrameWaitCount; i++) {
    waitTime[i]  += record.waitTime[i];
    waitCount[i] += record.waitCount[i];
    waitMax[i]    = dakt::max(waitMax[i], record.waitTime[i]);
  }

  shaderWait += record.shaderWait;

  for (usize i = 0U; i < kFrameFlushCount; i++) {
    flushes[i] += record.flushes[i];
  }
}

auto describeFrame(const SwvkFrameRecord& record) -> dakt::string {
  dakt::string text = dakt::format("Frame {} took {:.1f} ms, busy {:.0f} %, CS thread {} chunks "
                                   "behind, waits:",
                                   record.frameId,
                                   toMs(record.end - record.begin),
                                   getBusyShare(record.cycles, record.wallCycles),
                                   record.backlog);

  bool         bAny = false;

  for (usize i = 0U; i < kFrameWaitCount; i++) {
    if (record.waitCount[i] != 0U) {
      text += dakt::format(
        " {} {:.1f} ms ({})", kWaitNames[i], toMs(record.waitTime[i]), record.waitCount[i]);
      bAny = true;
    }
  }

  if (!bAny) {
    text += " none";
  }

  if (record.shaderWait != 0) {
    text += dakt::format("; CS thread waited {:.1f} ms for shaders", toMs(record.shaderWait));
  }

  return text;
}

auto describeFrames(const SwvkFrameTotals& totals) -> dakt::string {
  if (totals.frames == 0U) {
    return "Frames: none";
  }

  const auto   Frames = static_cast<double>(totals.frames);

  dakt::string text =
    dakt::format("Frames: {}, mean {:.2f} ms, longest {:.1f} ms (frame {}), busy {:.0f} %; waits, "
                 "ms per frame and longest:",
                 totals.frames,
                 toMs(totals.time) / Frames,
                 toMs(totals.longest),
                 totals.longestId,
                 getBusyShare(totals.cycles, totals.wallCycles));

  for (usize i = 0U; i < kFrameWaitCount; i++) {
    text += dakt::format(" {} {:.3f} {:.1f}",
                         kWaitNames[i],
                         toMs(totals.waitTime[i]) / Frames,
                         toMs(totals.waitMax[i]));
  }

  text += dakt::format("; CS thread waited {:.1f} ms for shaders in all; submissions per frame:",
                       toMs(totals.shaderWait));

  for (usize i = 0U; i < kFrameFlushCount; i++) {
    text +=
      dakt::format(" {} {:.2f}", kFlushNames[i], static_cast<double>(totals.flushes[i]) / Frames);
  }

  return text;
}

SwvkFrameLog::SwvkFrameLog() {
  const dakt::string Path = env::getEnvVar("SWVK_FRAME_LOG");

  if (Path.empty()) {
    return;
  }

  m_file.open(Path, dakt::ios::binary | dakt::ios::trunc);
  m_has_file = m_file.good();

  if (!m_has_file) {
    Logger::warn("SwvkFrameLog: The file in SWVK_FRAME_LOG cannot be written");
    return;
  }

  createProbe();

  m_file << "frame\tbegin\tend\tcycles\twall_cycles\tprocessor\tbacklog\tdraws\tclock\tcache\t"
            "executed\tcs_cycles\tpresented\tcompleted\tlongest_wait\tlongest_wait_at\tshader_"
            "wait\tkernel_time\tpage_faults";

  for (const dakt::string_view Name : kWaitNames) {
    m_file << "\twait_" << Name << "\tn_" << Name;
  }

  for (const dakt::string_view Name : kFlushNames) {
    m_file << "\tflush_" << Name;
  }

  m_file << '\n';
}

SwvkFrameLog::~SwvkFrameLog() {
  if (m_totals.frames == 0U) {
    return;
  }

  try {
    Logger::info(describeFrames(m_totals));
  } catch (...) {
    // The numbers are not worth more than this
    m_has_file = false;
  }
}

auto SwvkFrameLog::now() noexcept -> int64t {
  return HighResolutionClock::now().time_since_epoch().count();
}

void SwvkFrameLog::addWait(SwvkFrameWait wait, int64t start) noexcept {
  if (m_thread.load(dakt::memory_order_relaxed) != ::GetCurrentThreadId()) {
    return;
  }

  const auto   Index             = static_cast<usize>(wait);

  const int64t Elapsed           = now() - start;

  m_current.waitTime.at(Index)  += Elapsed;
  m_current.waitCount.at(Index) += 1U;

  if (Elapsed > m_current.longestWait) {
    m_current.longestWait   = Elapsed;
    m_current.longestWaitAt = start;
  }
}

void SwvkFrameLog::addFlush(SwvkFrameFlush cause) noexcept {
  m_current.flushes.at(static_cast<usize>(cause)) += 1U;
}

auto SwvkFrameLog::endFrame(uint64t frameId, uint64t backlog) -> SwvkFrameRecord {
  // Somebody may present from another thread than before. Its processor time started elsewhere.
  const uint32t Thread     = ::GetCurrentThreadId();
  const bool    bNewThread = m_thread.exchange(Thread, dakt::memory_order_relaxed) != Thread;

  const uint64t Cycles     = getThreadCycles();
  const uint64t Wall       = __rdtsc();

  m_current.frameId        = frameId;
  m_current.end            = now();
  m_current.backlog        = static_cast<uint32t>(backlog);
  m_current.processor      = ::GetCurrentProcessorNumber();

  if (!bNewThread) {
    m_current.cycles     = Cycles - m_last_cycles;
    m_current.wallCycles = Wall - m_last_wall;
  } else {
    m_current.begin = m_current.end;
  }

  m_last_cycles  = Cycles;
  m_last_wall    = Wall;
  m_frame_count += 1U;

  if (m_time_draws) {
    runProbes(m_current);
  }

  m_time_draws           = !m_probe.empty() && m_frame_count % kDetailInterval == 0U;

  SwvkFrameRecord result = m_current;
  m_current              = {};
  m_current.begin        = result.end;
  return result;
}

void SwvkFrameLog::setExecuted(SwvkFrameRecord& record) noexcept {
  record.executed = now();
  record.csCycles = getThreadCycles();
}

void SwvkFrameLog::finishFrame(const SwvkFrameRecord& record) {
  m_totals.add(record);

  if (record.end - record.begin >= kSlowFrameTime && m_slow_line_count < kMaxSlowLines) {
    m_slow_line_count += 1U;
    Logger::info(describeFrame(record));
  }

  if (m_has_file) {
    writeLine(record);
  }
}

void SwvkFrameLog::createProbe() {
  // One cycle through all elements, with steps that no prefetcher follows
  m_probe.resize(kProbeSize);

  for (usize i = 0U; i < kProbeSize; i++) {
    m_probe[i] = static_cast<uint32t>(((i * kLcgFactor) + kProbeStride) % kProbeSize);
  }
}

void SwvkFrameLog::runProbes(SwvkFrameRecord& record) const noexcept {
  const int64t Start = now();
  auto         value = static_cast<uint32t>(record.frameId);

  for (uint32t i = 0U; i < kClockSteps; i++) {
    // The square keeps the compiler from finding a shorter formula
    value = (value * value) + kLcgSummand;
  }

  const int64t Middle = now();
  // Depends on the result of the first loop, so that neither is left out
  usize index         = value % kProbeSize;

  for (uint32t i = 0U; i < kProbeSteps; i++) {
    index = m_probe[index];
  }

  record.clockProbe = Middle - Start;
  record.cacheProbe = now() - Middle + static_cast<int64t>(index == kProbeSize);
  record.kernelTime = getKernelTime();
  record.pageFaults = getPageFaults();
}

void SwvkFrameLog::writeLine(const SwvkFrameRecord& record) {
  m_file
    << record.frameId
    << '\t'
    << record.begin
    << '\t'
    << record.end
    << '\t'
    << record.cycles
    << '\t'
    << record.wallCycles
    << '\t'
    << record.processor
    << '\t'
    << record.backlog
    << '\t'
    << record.drawTime
    << '\t'
    << record.clockProbe
    << '\t'
    << record.cacheProbe
    << '\t'
    << record.executed
    << '\t'
    << record.csCycles
    << '\t'
    << record.presented
    << '\t'
    << record.completed
    << '\t'
    << record.longestWait
    << '\t'
    << record.longestWaitAt
    << '\t'
    << record.shaderWait
    << '\t'
    << record.kernelTime
    << '\t'
    << record.pageFaults;

  for (usize i = 0U; i < kFrameWaitCount; i++) {
    m_file << '\t' << record.waitTime[i] << '\t' << record.waitCount[i];
  }

  for (const uint32t Count : record.flushes) {
    m_file << '\t' << Count;
  }

  // Programs that replay a trace end without destroying the device
  constexpr uint64t kFlushInterval = 64U;
  m_file << '\n';

  if (record.frameId % kFlushInterval == 0U) {
    m_file.flush();
  }
}

DAKTLIB_END_NAMESPACE_SWVK
