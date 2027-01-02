/// @file frame_diagnostics.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Whose time a frame took: every call of the application, the gaps between them, and what
///        was created
/// @version 0.1
/// @date 2026-12-29

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <deque>
#include <exception>
#include <format>
#include <ios>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <intrin.h>
#include <log/log.hxx>
#include <psapi.h>
#include <swtor-vk/frame_calls.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/stall_sampler.hxx>
#include <util/env.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Version of the format of the file
constexpr uint32t kFormatVersion                                       = 2U;

/// The file does not grow any more beyond this
constexpr uint64t kMaxFileSize                                         = uint64t{512U} << 20U;

constexpr double  kNsPerMs                                             = 1e6;
constexpr double  kNsPerSecond                                         = 1e9;

/// Time between two summaries, in nanoseconds
constexpr int64t kSummaryInterval                                      = 60'000'000'000;

/// Names of @ref SwvkFrameEvent, in its order
constexpr dakt::array<dakt::string_view, kFrameEventCount> kEventNames = {"texture",
                                                                          "target",
                                                                          "surface",
                                                                          "buffer",
                                                                          "shader",
                                                                          "pipeline_link",
                                                                          "pipeline_wait",
                                                                          "memory",
                                                                          "memory_free",
                                                                          "reset",
                                                                          "swapchain",
                                                                          "dlaa_model",
                                                                          "dlaa_history"};

auto                                                       toMs(int64t ns) noexcept -> double {
  return static_cast<double>(ns) / kNsPerMs;
}

/// @returns The text in quotation marks
auto quote(dakt::string_view text) -> dakt::string {
  dakt::string result = "\"";

  for (const char cLetter : text) {
    if (cLetter == '"' || cLetter == '\\') {
      result += '\\';
    }

    // Nothing that is written here has control characters, except for what a driver may do
    result += static_cast<unsigned char>(cLetter) < static_cast<unsigned char>(' ') ? ' ' : cLetter;
  }

  return result + '"';
}

/// @returns The time of day, for somebody who remembers when it was
auto getClock() -> dakt::string {
  SYSTEMTIME time = {};
  ::GetLocalTime(&time);
  return dakt::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}",
                      time.wYear,
                      time.wMonth,
                      time.wDay,
                      time.wHour,
                      time.wMinute,
                      time.wSecond);
}

/// @brief Writes the members of a JSON object, with commas in between
class JsonObject {

  public:
    explicit JsonObject(dakt::string& text)
        : m_text(&text) {
      *m_text += '{';
    }

    ~JsonObject()                                    = default;

    JsonObject(const JsonObject&)                    = delete;
    JsonObject(JsonObject&&)                         = delete;
    auto operator=(const JsonObject&) -> JsonObject& = delete;
    auto operator=(JsonObject&&) -> JsonObject&      = delete;

    /// @brief Adds a member
    /// @param value Its value in JSON
    void add(dakt::string_view name, dakt::string_view value) {
      dakt::format_to(
        dakt::back_inserter(*m_text), "{}\"{}\":{}", m_is_empty ? "" : ",", name, value);
      m_is_empty = false;
    }

    void addTime(dakt::string_view name, double ms) { add(name, dakt::format("{:.3f}", ms)); }

    template <typename T> void addNumber(dakt::string_view name, T value) {
      add(name, dakt::format("{}", value));
    }

    void end() { *m_text += '}'; }

  private:
    dakt::string* m_text;
    bool          m_is_empty = true;
};

/// @returns The value that a share of sorted values is not larger than
auto getPercentile(const dakt::vector<double>& sorted, double share) -> double {
  const auto Index = static_cast<usize>(share * static_cast<double>(sorted.size()));
  return sorted[dakt::min(Index, sorted.size() - 1U)];
}

auto describeCalls(const SwvkFrameDetails& frame, double nsPerTick) -> dakt::string {
  dakt::string text;
  JsonObject   calls(text);

  for (usize i = 0U; i < kFrameCallCount; i++) {
    const SwvkFrameCallSum& sum = frame.calls[i];

    if (sum.ticks != 0U) {
      calls.add(kFrameCallInfos[i].name,
                dakt::format(
                  "[{},{:.4f}]", sum.count, static_cast<double>(sum.ticks) * nsPerTick / kNsPerMs));
    }
  }

  calls.end();
  return text;
}

auto describeWaits(const SwvkFrameRecord& record) -> dakt::string {
  dakt::string text;
  JsonObject   waits(text);

  for (usize i = 0U; i < kFrameWaitCount; i++) {
    if (record.waitCount[i] != 0U) {
      waits.add(kFrameWaitNames[i],
                dakt::format("[{},{:.4f}]", record.waitCount[i], toMs(record.waitTime[i])));
    }
  }

  waits.end();
  return text;
}

auto describeEventSums(const SwvkFrameDetails& frame) -> dakt::string {
  dakt::string text;
  JsonObject   sums(text);

  for (usize i = 0U; i < kFrameEventCount; i++) {
    const SwvkFrameEventSum& sum = frame.eventSums[i];

    if (sum.count != 0U) {
      sums.add(kEventNames[i],
               dakt::format("[{},{},{:.4f}]", sum.count, sum.bytes, toMs(sum.duration)));
    }
  }

  sums.end();
  return text;
}

auto describeEvents(const SwvkFrameDetails& frame) -> dakt::string {
  dakt::string text = "[";

  for (const SwvkFrameEventInfo& info : frame.events) {
    if (text.size() > 1U) {
      text += ',';
    }

    JsonObject event(text);
    event.add("what", quote(kEventNames[static_cast<usize>(info.event)]));
    event.addTime("at", toMs(info.start - frame.record.begin));
    event.addTime("ms", toMs(info.duration));

    if (info.bytes != 0U) {
      event.addNumber("bytes", info.bytes);
    }

    event.add("thread", info.isGameThread ? "\"game\"" : "\"other\"");
    event.add("text", quote(info.text));
    event.end();
  }

  return text + ']';
}

auto describeGaps(const SwvkFrameDetails& frame, double nsPerTick) -> dakt::string {
  dakt::string text = "[";

  for (const SwvkFrameSpan& gap : frame.gaps) {
    if (gap.ticks == 0U) {
      continue;
    }

    if (text.size() > 1U) {
      text += ',';
    }

    // The first gap may have begun with the frame, but not before
    const uint64t Start = gap.start - frame.beginTick;

    JsonObject    object(text);
    object.addTime("ms", static_cast<double>(gap.ticks) * nsPerTick / kNsPerMs);
    object.addTime("at", static_cast<double>(Start) * nsPerTick / kNsPerMs);
    object.add("after", quote(getInfo(gap.before).name));
    object.add("before", quote(getInfo(gap.after).name));
    object.end();
  }

  return text + ']';
}

auto describeStack(const SwvkStallSample& sample) -> dakt::string {
  dakt::string text = "[";

  for (const dakt::string& address : sample.stack) {
    text += (text.size() > 1U ? "," : "") + quote(address);
  }

  return text + ']';
}

auto describeSamples(const SwvkStallReport& stall, double nsPerTick) -> dakt::string {
  dakt::string text = "[";

  for (const SwvkStallSample& sample : stall.samples) {
    if (text.size() > 1U) {
      text += ',';
    }

    JsonObject object(text);
    object.addTime("at", static_cast<double>(sample.ticks) * nsPerTick / kNsPerMs);
    object.addNumber("state", sample.state);
    object.addNumber("reason", sample.reason);
    object.add("stack", describeStack(sample));
    object.end();
  }

  return text + ']';
}

auto describeWorkers(const SwvkStallReport& stall, double nsPerTick) -> dakt::string {
  dakt::string text = "[";

  for (const SwvkStallWorker& worker : stall.workers) {
    if (text.size() > 1U) {
      text += ',';
    }

    JsonObject object(text);
    object.addTime("at", static_cast<double>(worker.look.ticks) * nsPerTick / kNsPerMs);
    object.addNumber("thread", worker.thread);
    object.addTime("ran", static_cast<double>(worker.ran) * nsPerTick / kNsPerMs);
    object.addTime("span", static_cast<double>(worker.span) * nsPerTick / kNsPerMs);
    object.addNumber("state", worker.look.state);
    object.addNumber("reason", worker.look.reason);
    object.add("stack", describeStack(worker.look));
    object.end();
  }

  return text + ']';
}

auto describeOtherCalls(const SwvkFrameDetails& frame, double nsPerTick) -> dakt::string {
  // A call may have begun in an earlier frame
  const auto ToMs = [&frame, nsPerTick](uint64t tick) -> double {
    return tick > frame.beginTick
             ? static_cast<double>(tick - frame.beginTick) * nsPerTick / kNsPerMs
             : 0.0;
  };

  dakt::string text = "[";

  for (const SwvkFrameOtherCall& sum : frame.otherCalls) {
    if (text.size() > 1U) {
      text += ',';
    }

    JsonObject object(text);
    object.addNumber("thread", sum.thread);
    object.add("name", quote(getInfo(sum.call).name));
    object.addNumber("count", sum.count);
    object.addTime("ms", static_cast<double>(sum.ticks) * nsPerTick / kNsPerMs);
    object.addTime("at", ToMs(sum.first));
    object.addTime("until", ToMs(sum.last));
    object.end();
  }

  return text + ']';
}

/// @returns The modules of this process
auto getModules() -> dakt::vector<SwvkStallModule> {
  constexpr usize               kMaxModules = 1'024U;

  dakt::vector<HMODULE>         handles(kMaxModules);
  dakt::vector<SwvkStallModule> result;
  DWORD                         size = 0U;

  if (::K32EnumProcessModules(::GetCurrentProcess(),
                              handles.data(),
                              static_cast<DWORD>(handles.size() * sizeof(HMODULE)),
                              &size)
      == FALSE) {
    return result;
  }

  handles.resize(dakt::min(handles.size(), size / sizeof(HMODULE)));

  for (const HMODULE Module : handles) {
    // Only the name of the file: the folder may have the name of the user
    dakt::array<char, MAX_PATH> name = {};
    MODULEINFO                  info = {};

    if (::K32GetModuleBaseNameA(
          ::GetCurrentProcess(), Module, name.data(), static_cast<DWORD>(name.size()))
        != 0U
        && ::K32GetModuleInformation(::GetCurrentProcess(), Module, &info, sizeof(info))
        != FALSE) {
      result.push_back({.name = dakt::string(name.data()), .size = uint32t{info.SizeOfImage}});
    }
  }

  return result;
}

auto describeModules(const dakt::vector<SwvkStallModule>& modules) -> dakt::string {
  dakt::string text;
  JsonObject   object(text);

  for (const SwvkStallModule& module : modules) {
    object.addNumber(module.name, module.size);
  }

  object.end();
  return text;
}

auto describeThreads(const SwvkStallReport& stall, double nsPerTick) -> dakt::string {
  dakt::string text = "[";

  for (const SwvkStallThread& thread : stall.threads) {
    if (text.size() > 1U) {
      text += ',';
    }

    JsonObject object(text);
    object.addNumber("id", thread.id);
    object.add("name", quote(thread.name));
    object.add("start", quote(thread.start));
    object.addTime("ms", static_cast<double>(thread.cycles) * nsPerTick / kNsPerMs);
    object.end();
  }

  return text + ']';
}

/// @returns A number from an environment variable, or @p fallback if there is none above 0
auto readNumber(const char* name, double fallback) -> double {
  const dakt::string Text  = env::getEnvVar(name);
  double             value = 0.0;

  if (Text.empty()) {
    return fallback;
  }

  const auto Result =
    dakt::from_chars(dakt::to_address(Text.begin()), dakt::to_address(Text.end()), value);

  if (Result.ec != dakt::errc() || !dakt::isfinite(value) || value <= 0.0) {
    Logger::warn(dakt::format("{} is not a number above 0, using {}", name, fallback));
    return fallback;
  }

  return value;
}

auto getPageFaults() noexcept -> uint32t {
  PROCESS_MEMORY_COUNTERS counters = {};
  ::K32GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters));
  return counters.PageFaultCount;
}

} // namespace

auto parseMarkerKey(dakt::string_view name) -> dakt::optional<int> {
  constexpr int kLastFunctionKey = 24;
  constexpr int kLastKey         = 254;
  constexpr int kHexadecimal     = 16;
  constexpr int kDecimal         = 10;

  dakt::string  lower(name);
  dakt::ranges::transform(lower, lower.begin(), [](unsigned char letter) -> char {
    return static_cast<char>(dakt::tolower(letter));
  });

  if (lower == "none") {
    return 0;
  }

  if (lower == "pause") {
    return VK_PAUSE;
  }

  if (lower == "scroll") {
    return VK_SCROLL;
  }

  if (lower == "insert") {
    return VK_INSERT;
  }

  const bool        bFunction = lower.starts_with('f');
  const bool        bHex      = lower.starts_with("0x");
  dakt::string_view digits    = lower;
  digits.remove_prefix(bHex ? 2U : static_cast<usize>(bFunction));

  int        value  = 0;
  const auto Result = dakt::from_chars(dakt::to_address(digits.begin()),
                                       dakt::to_address(digits.end()),
                                       value,
                                       bHex ? kHexadecimal : kDecimal);

  if (Result.ec
      != dakt::errc()
      || Result.ptr
      != dakt::to_address(digits.end())
      || value
      < 1
      || value
      > (bFunction ? kLastFunctionKey : kLastKey)) {
    return dakt::nullopt;
  }

  return bFunction ? VK_F1 + value - 1 : value;
}

auto SwvkFrameDiagnosticsOptions::fromEnvironment() -> dakt::optional<SwvkFrameDiagnosticsOptions> {
  SwvkFrameDiagnosticsOptions options;
  options.path = env::getEnvVar("SWVK_HITCH_LOG");

  if (options.path.empty()) {
    return dakt::nullopt;
  }

  options.minimum        = readNumber("SWVK_HITCH_MIN_MS", kDefaultMinimum);
  options.factor         = readNumber("SWVK_HITCH_FACTOR", kDefaultFactor);

  const dakt::string Key = env::getEnvVar("SWVK_HITCH_KEY");

  if (!Key.empty()) {
    const dakt::optional<int> Code = parseMarkerKey(Key);

    if (!Code) {
      Logger::warn("SWVK_HITCH_KEY is not a key, using Pause");
    }

    options.key = Code.value_or(kDefaultKey);
  }

  return options;
}

// Writer

SwvkHitchWriter::SwvkHitchWriter(const SwvkFrameDiagnosticsOptions& options)
    : m_minimum(options.minimum)
    , m_factor(options.factor)
    // Adds to the file, since a program may create more than one device
    , m_file(options.path, dakt::ios::binary | dakt::ios::app)
    , m_is_open(m_file.good()) {
}

void SwvkHitchWriter::begin(dakt::string_view device, dakt::string_view driver) {
  dakt::string kinds;
  JsonObject   kindObject(kinds);

  for (usize i = 1U; i < kFrameCallCount; i++) {
    const SwvkFrameCallInfo& info = kFrameCallInfos[i];
    kindObject.add(info.name, quote(kFrameCallKindNames[static_cast<usize>(info.kind)]));
  }

  kindObject.end();

  dakt::string line;
  JsonObject   object(line);
  object.add("type", "\"start\"");
  object.addNumber("version", kFormatVersion);
  object.add("clock", quote(getClock()));
  object.add("device", quote(device));
  object.add("driver", quote(driver));
  object.addNumber("minimum_ms", m_minimum);
  object.addNumber("factor", m_factor);
  object.addNumber("median_frames", kMedianFrames);
  object.add("kinds", kinds);
  object.end();
  writeLine(line);
  flush();
}

void SwvkHitchWriter::measureTimer() {
  using QueryTimerFn       = LONG(NTAPI*)(ULONG*, ULONG*, ULONG*);

  constexpr double kUnits  = 1e4; // in a millisecond
  constexpr usize  kSleeps = 5U;

  auto*            pfnQueryTimer =
    util::procAddress<QueryTimerFn>(::GetModuleHandleW(L"ntdll.dll"), "NtQueryTimerResolution");
  ULONG coarsest = 0U;
  ULONG finest   = 0U;
  ULONG current  = 0U;

  if (pfnQueryTimer != nullptr && pfnQueryTimer(&coarsest, &finest, &current) == 0) {
    m_timer_period = static_cast<double>(current) / kUnits;
  }

  dakt::array<int64t, kSleeps> times = {};

  for (int64t& time : times) {
    const int64t Start = SwvkFrameLog::now();
    ::Sleep(1U);
    time = SwvkFrameLog::now() - Start;
  }

  dakt::ranges::sort(times);
  m_shortest_wait = toMs(times[kSleeps / 2U]);
}

auto SwvkHitchWriter::isTimerDue() const noexcept -> bool {
  // More than the writer waits between two looks at the frames
  constexpr int64t kAhead = 250'000'000;
  return m_shortest_wait
         == 0.0
         || (m_summary_time
             != 0
             && SwvkFrameLog::now()
             - m_summary_time
             >= kSummaryInterval
             - kAhead);
}

auto SwvkHitchWriter::getMedian() const noexcept -> double {
  return m_sorted.empty() ? 0.0 : m_sorted[m_sorted.size() / 2U];
}

void SwvkHitchWriter::addTime(double time) {
  if (m_recent.size() == kMedianFrames) {
    m_sorted.erase(dakt::ranges::lower_bound(m_sorted, m_recent.front()));
    m_recent.pop_front();
  }

  m_recent.push_back(time);
  m_sorted.insert(dakt::ranges::upper_bound(m_sorted, time), time);
}

void SwvkHitchWriter::add(dakt::unique_ptr<SwvkFrameDetails> frame, double nsPerTick) {
  const SwvkFrameRecord& record = frame->record;

  if (m_first_time == 0) {
    m_first_time   = record.begin;
    m_summary_time = record.begin;
  }

  m_last_time = record.end;

  KeptFrame kept;
  kept.time      = toMs(record.end - record.begin);
  kept.median    = getMedian();
  kept.nsPerTick = nsPerTick;
  // The median means nothing at first
  kept.isHitch   = m_recent.size()
                   == kMedianFrames
                   && kept.time
                   >= m_minimum
                   && kept.time
                   >= m_factor
                   * kept.median;
  kept.details   = dakt::move(frame);

  addTime(kept.time);
  m_summary.push_back(kept.time);
  m_summary_hitches  += kept.isHitch ? 1U : 0U;

  const bool bHitch   = kept.isHitch;
  const bool bMarked  = kept.details->isMarked;

  if (m_frames.size() == kKeptFrames) {
    m_frames.pop_front();
  }

  m_frames.push_back(dakt::move(kept));
  m_unwritten = dakt::min(m_unwritten + 1U, m_frames.size());

  if (bMarked) {
    writeKept(kKeptFrames);
    writeMarker(m_frames.back());
    m_wanted = dakt::max(m_wanted, kFramesAfterMarker);
  } else if (bHitch) {
    writeKept(kFramesAround + 1U);
    m_wanted = dakt::max(m_wanted, kFramesAround);
  } else if (m_wanted != 0U) {
    writeKept(1U);
    m_wanted -= 1U;
  }

  if (m_last_time - m_summary_time >= kSummaryInterval) {
    writeSummary();
  }
}

void SwvkHitchWriter::writeKept(usize count) {
  const usize Count = dakt::min(count, m_unwritten);

  for (usize i = m_frames.size() - Count; i < m_frames.size(); i++) {
    writeFrame(m_frames[i]);
  }

  m_unwritten = 0U;
}

void SwvkHitchWriter::writeFrame(const KeptFrame& frame) {
  const SwvkFrameDetails& details = *frame.details;
  const SwvkFrameRecord&  record  = details.record;
  uint64t                 ticks   = 0U;

  for (const SwvkFrameCallSum& sum : details.calls) {
    ticks += sum.ticks;
  }

  // Both clocks are read one after the other, so that a frame without gaps can be a bit too long
  const double dDllTime =
    dakt::min(static_cast<double>(ticks) * frame.nsPerTick / kNsPerMs, frame.time);
  const double dRunning =
    record.wallCycles != 0U
      ? frame.time
          * dakt::min(static_cast<double>(record.cycles) / static_cast<double>(record.wallCycles),
                      1.0)
      : 0.0;

  dakt::string line;
  JsonObject   object(line);
  object.add("type", "\"frame\"");
  object.addNumber("frame", record.frameId);
  object.add("t",
             dakt::format("{:.4f}", static_cast<double>(record.end - m_first_time) / kNsPerSecond));
  object.addTime("ms", frame.time);
  object.addTime("median", frame.median);

  if (frame.isHitch) {
    object.add("hitch", "true");
  }

  if (details.isMarked) {
    object.add("marker", "true");
  }

  object.addTime("dll", dDllTime);
  object.addTime("game", frame.time - dDllTime);
  object.addTime("running", dRunning);
  object.add("calls", describeCalls(details, frame.nsPerTick));
  object.add("waits", describeWaits(record));
  object.add("gaps", describeGaps(details, frame.nsPerTick));

  if (details.longestCall.ticks != 0U) {
    const uint64t Start = details.longestCall.start - details.beginTick;
    object.add(
      "longest_call",
      dakt::format(R"({{"name":{},"ms":{:.3f},"at":{:.3f}}})",
                   quote(getInfo(details.longestCall.before).name),
                   static_cast<double>(details.longestCall.ticks) * frame.nsPerTick / kNsPerMs,
                   static_cast<double>(Start) * frame.nsPerTick / kNsPerMs));
  }

  object.addNumber("upload_buffer", details.uploads[static_cast<usize>(SwvkFrameUpload::kBuffer)]);
  object.addNumber("upload_texture",
                   details.uploads[static_cast<usize>(SwvkFrameUpload::kTexture)]);
  object.add("sums", describeEventSums(details));
  object.add("events", describeEvents(details));
  object.addNumber("page_faults", details.pageFaults);
  object.addNumber("other_thread_calls", details.otherThreadCalls);
  object.add("other_calls", describeOtherCalls(details, frame.nsPerTick));
  object.addNumber("processor", record.processor);
  object.addNumber("backlog", record.backlog);

  // When the other threads were done, counted from the end of the frame
  if (details.isFinished) {
    object.addTime("shader_wait", toMs(record.shaderWait));
    object.addTime("executed", toMs(record.executed - record.end));
    object.addTime("presented", toMs(record.presented - record.end));
    object.addTime("present_held", toMs(record.presentHeld));
    object.addTime("present_call", toMs(record.presentCall));
    object.addTime("present_fence", toMs(record.presentFence));
    object.addTime("present_acquire", toMs(record.presentAcquire));
    object.addTime("completed", toMs(record.completed - record.end));
  }

  object.end();
  writeLine(line);
}

void SwvkHitchWriter::addStall(const SwvkStallReport& stall, double nsPerTick) {
  const auto ToMs = [nsPerTick](uint64t ticks) -> double {
    return static_cast<double>(ticks) * nsPerTick / kNsPerMs;
  };

  if (m_modules.empty()) {
    writeModules();
  }

  const int64t First = m_first_time != 0 ? m_first_time : stall.end;

  dakt::string line;
  JsonObject   object(line);
  object.add("type", "\"stall\"");
  object.add("where", stall.place == SwvkStallPlace::kGame ? "\"game\"" : "\"present\"");
  object.addNumber("frame", stall.frameId);
  object.add("t", dakt::format("{:.4f}", static_cast<double>(stall.end - First) / kNsPerSecond));
  object.addTime("ms", ToMs(stall.ticks));
  object.addTime("seen", ToMs(stall.seenTicks));
  object.add("samples", describeSamples(stall, nsPerTick));
  object.add("workers", describeWorkers(stall, nsPerTick));
  object.add("threads", describeThreads(stall, nsPerTick));
  object.addTime("process", ToMs(stall.processCycles));
  object.addTime("others", ToMs(stall.otherCycles));
  object.addNumber("reads", stall.reads);
  object.addNumber("read_bytes", stall.readBytes);
  object.addNumber("page_faults", stall.pageFaults);
  object.addNumber("hard_faults", stall.hardFaults);
  object.add("modules", describeModules(stall.modules));
  object.end();
  writeLine(line);
}

void SwvkHitchWriter::writeModules() {
  dakt::vector<SwvkStallModule> modules = getModules();

  dakt::erase_if(modules, [this](const SwvkStallModule& module) -> bool {
    return !m_modules.insert(module.name).second;
  });

  if (modules.empty()) {
    return;
  }

  dakt::string line;
  JsonObject   object(line);
  object.add("type", "\"modules\"");
  object.add("modules", describeModules(modules));
  object.end();
  writeLine(line);
}

void SwvkHitchWriter::writeMarker(const KeptFrame& frame) {
  const SwvkFrameRecord& record = frame.details->record;

  dakt::string           line;
  JsonObject             object(line);
  object.add("type", "\"marker\"");
  object.addNumber("frame", record.frameId);
  object.add("t",
             dakt::format("{:.4f}", static_cast<double>(record.end - m_first_time) / kNsPerSecond));
  object.add("clock", quote(getClock()));
  object.end();
  writeLine(line);
}

void SwvkHitchWriter::writeSummary() {
  constexpr double kP50  = 0.5;
  constexpr double kP95  = 0.95;
  constexpr double kP99  = 0.99;
  constexpr double kP999 = 0.999;

  if (m_summary.empty()) {
    return;
  }

  dakt::ranges::sort(m_summary);

  dakt::string line;
  JsonObject   object(line);
  object.add("type", "\"summary\"");
  object.add(
    "t", dakt::format("{:.4f}", static_cast<double>(m_last_time - m_first_time) / kNsPerSecond));
  object.add(
    "seconds",
    dakt::format("{:.3f}", static_cast<double>(m_last_time - m_summary_time) / kNsPerSecond));
  object.addNumber("frames", m_summary.size());
  object.addNumber("hitches", m_summary_hitches);
  object.addTime("p50", getPercentile(m_summary, kP50));
  object.addTime("p95", getPercentile(m_summary, kP95));
  object.addTime("p99", getPercentile(m_summary, kP99));
  object.addTime("p999", getPercentile(m_summary, kP999));
  object.addTime("max", m_summary.back());
  object.addTime("timer_period", m_timer_period);
  object.addTime("shortest_wait", m_shortest_wait);
  object.end();
  writeLine(line);

  // Those that were loaded since the first stall
  if (!m_modules.empty()) {
    writeModules();
  }

  flush();

  m_summary.clear();
  m_summary_hitches = 0U;
  m_summary_time    = m_last_time;
}

void SwvkHitchWriter::writeLine(const dakt::string& line) {
  if (m_written > kMaxFileSize) {
    return;
  }

  m_file << line << '\n';
  m_written += line.size() + 1U;

  if (m_written > kMaxFileSize) {
    Logger::warn("SwvkHitchWriter: The file in SWVK_HITCH_LOG is full");
  }
}

void SwvkHitchWriter::flush() {
  m_file.flush();
}

// Recording

auto SwvkFrameDiagnostics::create(dakt::string_view device, dakt::string_view driver)
  -> dakt::unique_ptr<SwvkFrameDiagnostics> {
  const auto Options = SwvkFrameDiagnosticsOptions::fromEnvironment();

  if (!Options) {
    return nullptr;
  }

  auto result = dakt::make_unique<SwvkFrameDiagnostics>(*Options, device, driver);

  if (!result->isOpen()) {
    Logger::warn("SwvkFrameDiagnostics: The file in SWVK_HITCH_LOG cannot be written");
    return nullptr;
  }

  Logger::info("SwvkFrameDiagnostics: Recording hitches");
  return result;
}

SwvkFrameDiagnostics::SwvkFrameDiagnostics(const SwvkFrameDiagnosticsOptions& options,
                                           dakt::string_view                  device,
                                           dakt::string_view                  driver)
    : m_current(dakt::make_unique<SwvkFrameDetails>())
    , m_key(options.key)
    , m_first_tick(__rdtsc())
    , m_first_time(SwvkFrameLog::now())
    , m_writer(options)
    , m_stalls(dakt::make_unique<SwvkStallSampler>()) {
  if (m_writer.isOpen()) {
    m_writer.begin(device, driver);
    m_writer_thread = Thread([this] -> void { runWriter(); });
  }
}

SwvkFrameDiagnostics::~SwvkFrameDiagnostics() {
  // The thread is gone if the process ends, and may have had one of the locks. It writes everything
  // that is ready ten times a second, so not much is lost.
  if (this_thread::isInModuleDetachment()) {
    if (m_writer_thread.joinable()) {
      m_writer_thread.detach();
    }

    return;
  }

  try {
    if (m_writer_thread.joinable()) {
      {
        const dakt::scoped_lock Lock(m_stop_mutex);
        m_is_stopped = true;
      }

      m_stop_condition.notifyAll();
      m_writer_thread.join();
    }

    drain(true);
    m_writer.writeSummary();
    m_writer.flush();
  } catch (...) {
    // The last frames are not worth more than this
    m_is_stopped = true;
  }
}

SwvkFrameEventTimer::~SwvkFrameEventTimer() {
  if (m_diagnostics == nullptr) [[likely]] {
    return;
  }

  try {
    m_diagnostics->addEvent(m_event, m_start, 0U, dakt::string(m_text));
  } catch (...) {
    // There is no memory for it, which is a larger problem than the missing event
    m_diagnostics = nullptr;
  }
}

void SwvkFrameDiagnostics::addGap(uint64t ticks, SwvkFrameCall call) noexcept {
  const SwvkFrameSpan Gap = {
   .ticks = ticks, .start = m_last_end, .before = m_last_call, .after = call};

  if (ticks > m_current->gaps[0U].ticks) {
    m_current->gaps[1U] = m_current->gaps[0U];
    m_current->gaps[0U] = Gap;
  } else {
    m_current->gaps[1U] = Gap;
  }
}

void SwvkFrameDiagnostics::enterOther(SwvkFrameCall call) noexcept {
  const uint32t Thread = this_thread::getId();
  m_other_calls.fetch_add(1U, dakt::memory_order_relaxed);

  try {
    const dakt::scoped_lock Lock(m_other_mutex);
    const auto Found = dakt::ranges::find(m_other_threads, Thread, &OtherThread::thread);

    if (Found != m_other_threads.end()) {
      Found->depth += 1U;
    } else {
      m_other_threads.push_back({.thread = Thread, .depth = 1U, .call = call, .start = __rdtsc()});
    }
  } catch (...) {
    // There is no memory for it. The call is counted, which has to do.
    return;
  }
}

void SwvkFrameDiagnostics::leaveOther() noexcept {
  const uint32t Thread = this_thread::getId();
  const uint64t Now    = __rdtsc();

  try {
    const dakt::scoped_lock Lock(m_other_mutex);
    const auto Found = dakt::ranges::find(m_other_threads, Thread, &OtherThread::thread);

    if (Found == m_other_threads.end()) {
      return;
    }

    Found->depth -= 1U;

    if (Found->depth != 0U) {
      return;
    }

    const OtherThread Ended = *Found;
    m_other_threads.erase(Found);

    auto sum =
      dakt::ranges::find_if(m_other_sums, [&Ended](const SwvkFrameOtherCall& other) -> bool {
        return other.thread == Ended.thread && other.call == Ended.call;
      });

    if (sum == m_other_sums.end()) {
      m_other_sums.push_back({.thread = Ended.thread, .call = Ended.call, .first = Ended.start});
      sum = dakt::prev(m_other_sums.end());
    }

    sum->count += 1U;
    sum->ticks += Now - Ended.start;
    sum->last   = Now;
  } catch (...) {
    // As above
    return;
  }
}

auto SwvkFrameDiagnostics::takeOtherCalls(uint32t gameThread) -> dakt::vector<SwvkFrameOtherCall> {
  const dakt::scoped_lock Lock(m_other_mutex);

  // It was another thread until now, and its present does not end as the call of one
  dakt::erase_if(m_other_threads, [gameThread](const OtherThread& other) -> bool {
    return other.thread == gameThread;
  });

  return dakt::exchange(m_other_sums, {});
}

void SwvkFrameDiagnostics::addEvent(SwvkFrameEvent event,
                                    int64t         start,
                                    uint64t        bytes,
                                    dakt::string   text) {
  const int64t            Duration = SwvkFrameLog::now() - start;
  const bool              bGame    = isGameThread();

  const dakt::scoped_lock Lock(m_event_mutex);
  SwvkFrameEventSum&      sum  = m_event_sums.at(static_cast<usize>(event));
  sum.count                   += 1U;
  sum.bytes                   += bytes;
  sum.duration                += Duration;

  if (m_events.size() < kMaxEvents) {
    m_events.push_back({.event        = event,
                        .isGameThread = bGame,
                        .start        = start,
                        .duration     = Duration,
                        .bytes        = bytes,
                        .text         = dakt::move(text)});
  }
}

void SwvkFrameDiagnostics::endFrame(const SwvkFrameRecord& record) {
  // Somebody may present from another thread than before
  const uint32t Thread     = this_thread::getId();
  const bool    bNewThread = m_thread.exchange(Thread, dakt::memory_order_relaxed) != Thread;
  const uint64t Now        = __rdtsc();
  const uint32t Faults     = getPageFaults();

  // The part of Present up to here belongs to this frame, and the rest to the next one
  const bool bInCall       = !bNewThread && m_depth != 0U;

  if (bInCall) {
    endCall(Now);
  } else {
    m_depth     = 0U;
    m_last_call = SwvkFrameCall::kPresent;
  }

  SwvkFrameDetails& frame = *m_current;
  frame.record            = record;
  frame.endTick           = Now;
  frame.pageFaults        = Faults - dakt::exchange(m_page_faults, Faults);
  frame.otherThreadCalls  = m_other_calls.exchange(0U, dakt::memory_order_relaxed);
  frame.otherCalls        = takeOtherCalls(Thread);
  frame.isMarked          = isMarkerPressed() || frame.isMarked;

  for (usize i = 0U; i < kFrameUploadCount; i++) {
    frame.uploads[i] = m_uploads[i].exchange(0U, dakt::memory_order_relaxed);
  }

  {
    const dakt::scoped_lock Lock(m_event_mutex);
    frame.eventSums = dakt::exchange(m_event_sums, {});
    frame.events    = dakt::exchange(m_events, {});
  }

  auto next       = dakt::make_unique<SwvkFrameDetails>();
  next->beginTick = Now;

  // The present that the frame ended in belongs to the next one
  m_frame_id      = record.frameId + 1U;

  if (!bInCall) {
    m_stalls->begin(SwvkStallPlace::kGame, m_frame_id, Now);
  }

  // What came before the first frame has no beginning
  if (!bNewThread) {
    const dakt::scoped_lock Lock(m_frame_mutex);
    m_frames.push_back(dakt::move(m_current));
  }

  m_current    = dakt::move(next);
  m_call_start = Now;
  m_last_end   = Now;
}

void SwvkFrameDiagnostics::finishFrame(const SwvkFrameRecord& record) {
  const dakt::scoped_lock Lock(m_frame_mutex);

  for (const dakt::unique_ptr<SwvkFrameDetails>& frame : m_frames) {
    // Every swap chain counts its frames from 1, but no two have ended at the same time
    if (frame->record.end == record.end && frame->record.frameId == record.frameId) {
      frame->record     = record;
      frame->isFinished = true;
      return;
    }
  }
}

auto SwvkFrameDiagnostics::isMarkerPressed() noexcept -> bool {
  constexpr uint32t kDownBit = 0x8000U;

  if (m_key == 0) {
    return false;
  }

  const bool bDown    = (static_cast<uint32t>(::GetAsyncKeyState(m_key)) & kDownBit) != 0U;
  const bool bPressed = bDown && !m_is_key_down;
  m_is_key_down       = bDown;

  if (!bPressed) {
    return false;
  }

  // The key means something else in other programs
  DWORD process = 0U;
  ::GetWindowThreadProcessId(::GetForegroundWindow(), &process);
  return process == ::GetCurrentProcessId();
}

void SwvkFrameDiagnostics::drain(bool all) {
  // A frame that the GPU never gets does not hold back the others for longer than this
  constexpr usize         kMaxPending = 64U;

  const dakt::scoped_lock WriterLock(m_writer_mutex);

  if (!all && m_writer.isTimerDue()) {
    m_writer.measureTimer();
  }

  dakt::vector<dakt::unique_ptr<SwvkFrameDetails>> frames;

  {
    const dakt::scoped_lock Lock(m_frame_mutex);

    while (!m_frames.empty()
           && (all || m_frames.front()->isFinished || m_frames.size() > kMaxPending)) {
      frames.push_back(dakt::move(m_frames.front()));
      m_frames.pop_front();
    }
  }

  const dakt::vector<SwvkStallReport> Stalls = m_stalls->take();

  if (frames.empty() && Stalls.empty()) {
    return;
  }

  const uint64t Ticks = __rdtsc() - m_first_tick;
  const int64t  Time  = SwvkFrameLog::now() - m_first_time;
  const double  dNsPerTick =
    static_cast<double>(Time) / static_cast<double>(dakt::max(Ticks, uint64t{1U}));

  for (dakt::unique_ptr<SwvkFrameDetails>& frame : frames) {
    m_writer.add(dakt::move(frame), dNsPerTick);
  }

  for (const SwvkStallReport& stall : Stalls) {
    m_writer.addStall(stall, dNsPerTick);
  }

  m_writer.flush();
}

void SwvkFrameDiagnostics::runWriter() {
  constexpr dakt::chrono::milliseconds kInterval(100);

  env::setThreadName("swvk-hitches");
  m_stalls->exclude();
  this_thread::setPriority(ThreadPriority::kLowest);

  while (true) {
    {
      ConditionVariable::Lock lock(m_stop_mutex);

      if (m_stop_condition.waitFor(lock, kInterval, [this] -> bool { return m_is_stopped; })) {
        return;
      }
    }

    try {
      drain(false);
    } catch (const dakt::exception& e) {
      Logger::error(dakt::format("SwvkFrameDiagnostics: {}", e.what()));
      return;
    }
  }
}

DAKTLIB_END_NAMESPACE_SWVK
