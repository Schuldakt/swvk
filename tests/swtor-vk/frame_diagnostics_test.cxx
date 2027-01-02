/// @file frame_diagnostics_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the recording of calls, gaps and events, what counts as a hitch, and the file
/// @version 0.1
/// @date 2026-12-29

#include <core/config>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/stall_sampler.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance("");

namespace {

constexpr int64t kNsPerMs = 1'000'000;

/// @brief A file that is gone afterwards
class TemporaryFile {

  public:
    TemporaryFile()
        : m_path(dakt::filesystem::temp_directory_path() / "swvk_frame_diagnostics_test.jsonl") {
      dakt::filesystem::remove(m_path);
    }

    ~TemporaryFile() {
      dakt::error_code error;
      dakt::filesystem::remove(m_path, error);
    }

    TemporaryFile(const TemporaryFile&)                                  = delete;
    TemporaryFile(TemporaryFile&&)                                       = delete;
    auto               operator=(const TemporaryFile&) -> TemporaryFile& = delete;
    auto               operator=(TemporaryFile&&) -> TemporaryFile&      = delete;

    [[nodiscard]] auto path() const -> const dakt::filesystem::path& { return m_path; }

    [[nodiscard]] auto options() const -> SwvkFrameDiagnosticsOptions {
      SwvkFrameDiagnosticsOptions result;
      result.path = m_path.string();
      result.key  = 0;
      return result;
    }

    /// @returns The lines of a type
    [[nodiscard]] auto lines(dakt::string_view type) const -> dakt::vector<dakt::string> {
      const dakt::string         Begin = dakt::string(R"({"type":")") + dakt::string(type) + '"';
      dakt::ifstream             file(m_path, dakt::ios::binary);
      dakt::vector<dakt::string> result;
      dakt::string               line;

      while (dakt::getline(file, line)) {
        if (line.starts_with(Begin)) {
          result.push_back(line);
        }
      }

      return result;
    }

  private:
    dakt::filesystem::path m_path;
};

/// @brief Hands frames of any duration to a writer
class FrameSource {

  public:
    explicit FrameSource(SwvkHitchWriter& writer) noexcept
        : m_writer(&writer) {}

    void add(int64t ms, bool isMarked = false) {
      auto frame             = dakt::make_unique<SwvkFrameDetails>();
      m_id                  += 1U;
      frame->record.frameId  = m_id;
      frame->record.begin    = m_time;
      m_time                += ms * kNsPerMs;
      frame->record.end      = m_time;
      frame->isMarked        = isMarked;
      m_writer->add(dakt::move(frame), 1.0);
    }

    void addMany(uint32t count, int64t ms) {
      for (uint32t i = 0U; i < count; i++) {
        add(ms);
      }
    }

  private:
    SwvkHitchWriter* m_writer;
    uint64t          m_id   = 0U;
    int64t           m_time = kNsPerMs;
};

void checkKeys(test::Checker& checker) {
  constexpr int kEscape = 27;
  checker.check(parseMarkerKey("Pause") == VK_PAUSE, "a name");
  checker.check(parseMarkerKey("none") == 0, "no key");
  checker.check(parseMarkerKey("F9") == VK_F9 && parseMarkerKey("f24") == VK_F24, "function keys");
  checker.check(parseMarkerKey("0x1B") == kEscape && parseMarkerKey("27") == kEscape, "numbers");
  checker.check(!parseMarkerKey("f25") && !parseMarkerKey("f0") && !parseMarkerKey(""), "no keys");
  checker.check(!parseMarkerKey("0x100") && !parseMarkerKey("27a") && !parseMarkerKey("space bar"),
                "not a key either");
}

void checkOptions(test::Checker& checker) {
  constexpr double kMinimum = 12.5;

  checker.check(!SwvkFrameDiagnosticsOptions::fromEnvironment(), "nothing unless it is asked for");
  checker.check(SwvkFrameDiagnostics::create("GPU", "1") == nullptr, "no recording either");

  ::SetEnvironmentVariableA("SWVK_HITCH_LOG", "file");
  ::SetEnvironmentVariableA("SWVK_HITCH_MIN_MS", "12.5");
  ::SetEnvironmentVariableA("SWVK_HITCH_FACTOR", "-1");
  ::SetEnvironmentVariableA("SWVK_HITCH_KEY", "nonsense");
  const auto Options = SwvkFrameDiagnosticsOptions::fromEnvironment();
  checker.check(Options && Options->path == "file" && Options->minimum == kMinimum, "values");
  checker.check(Options
                  && Options->factor
                  == SwvkFrameDiagnosticsOptions::kDefaultFactor
                  && Options->key
                  == SwvkFrameDiagnosticsOptions::kDefaultKey,
                "defaults in the place of nonsense");

  // A folder that does not exist
  ::SetEnvironmentVariableA("SWVK_HITCH_LOG", "?/file");
  checker.check(SwvkFrameDiagnostics::create("GPU", "1") == nullptr,
                "a file that cannot be written");

  for (const char* szName :
       {"SWVK_HITCH_LOG", "SWVK_HITCH_MIN_MS", "SWVK_HITCH_FACTOR", "SWVK_HITCH_KEY"}) {
    ::SetEnvironmentVariableA(szName, nullptr);
  }
}

void checkHitches(test::Checker& checker) {
  constexpr usize     kAround = SwvkHitchWriter::kFramesAround;
  constexpr uint32t   kMany   = 200U;
  constexpr int64t    kUsual  = 6;
  constexpr int64t    kLate   = 40;

  const TemporaryFile File;
  SwvkHitchWriter     writer(File.options());
  FrameSource         source(writer);

  source.add(kLate);
  source.addMany(kMany, kUsual);
  writer.flush();
  checker.check(File.lines("frame").empty(),
                "calm frames are not written, nor what comes at first");

  source.add(3 * kUsual);
  source.add(kLate);
  source.addMany(kMany, kUsual);
  writer.flush();
  const auto Frames = File.lines("frame");
  checker.check(Frames.size() == (2U * kAround) + 1U, "a hitch and its neighbors");
  checker.check(Frames[kAround].contains(R"("ms":40.000,"median":6.000,"hitch":true)"),
                "the hitch");
  checker.check(!Frames[kAround - 1U].contains("hitch"), "18 ms are not enough");

  // Two that share neighbors, and one among frames that all take long
  source.add(kLate);
  source.addMany(4U, kUsual);
  source.add(kLate);
  source.addMany(kMany, kLate);
  writer.flush();
  const usize Both = File.lines("frame").size() - Frames.size();
  checker.check(Both < (4U * kAround) + kMany,
                "frames that are always slow are no hitches for long");

  writer.writeSummary();
  const auto Summaries = File.lines("summary");
  checker.check(!Summaries.empty() && Summaries.back().contains(R"("max":40.000)"), "a summary");
}

void checkMarker(test::Checker& checker) {
  constexpr uint32t   kMany  = 1'000U;
  constexpr int64t    kUsual = 6;

  const TemporaryFile File;
  SwvkHitchWriter     writer(File.options());
  FrameSource         source(writer);

  source.addMany(kMany, kUsual);
  source.add(kUsual, true);
  source.addMany(kMany, kUsual);
  writer.flush();

  const auto Frames = File.lines("frame");
  checker.check(Frames.size() == SwvkHitchWriter::kKeptFrames + SwvkHitchWriter::kFramesAfterMarker,
                "everything that was kept, and some more");
  checker.check(Frames[SwvkHitchWriter::kKeptFrames - 1U].contains(R"("marker":true)"), "marked");
  const auto Markers = File.lines("marker");
  checker.check(Markers.size() == 1U && Markers.front().contains(R"("frame":1001)"), "a stamp");
}

void checkStall(test::Checker& checker) {
  constexpr uint32t   kThread = 77U;
  constexpr uint64t   kRan    = 1'000'000U;

  const TemporaryFile File;
  SwvkHitchWriter     writer(File.options());
  SwvkStallReport     stall;
  stall.workers.push_back({
   .look   = {.ticks = 1U, .state = 2U, .reason = 0U, .stack = {"a.dll+0x1"}},
   .thread = kThread,
   .ran    = kRan,
   .span   = 2U * kRan
  });
  writer.addStall(stall, 1.0);
  writer.addStall(stall, 1.0);
  writer.flush();

  const auto Stalls = File.lines("stall");
  checker.check(
    Stalls.size()
      == 2U
      && Stalls.front().contains(
        R"("thread":77,"ran":1.000,"span":2.000,"state":2,"reason":0,"stack":["a.dll+0x1"])"),
    "a look at another thread");

  const auto Modules = File.lines("modules");
  checker.check(Modules.size()
                  == 1U
                  && Modules.front().contains(R"("core_frame_diagnostics_test.exe":)")
                  && !Modules.front().contains('\\'),
                "the modules, once and without folders");
}

/// @brief Ends a frame the way that a swap chain does
void present(SwvkFrameDiagnostics& diagnostics, SwvkFrameLog& log, uint64t id) {
  const SwvkFrameCallTimer Timer(&diagnostics, SwvkFrameCall::kPresent);
  const SwvkFrameRecord    Record = log.endFrame(id, 0U);
  diagnostics.endFrame(Record);
  diagnostics.finishFrame(Record);
}

void checkRecording(test::Checker& checker) {
  constexpr DWORD     kWait  = 5U;
  constexpr uint64t   kBytes = 1'000U;

  const TemporaryFile File;

  {
    SwvkFrameLog         log;
    SwvkFrameDiagnostics diagnostics(File.options(), "A \"card\"", "1.2");
    checker.check(diagnostics.isOpen(), "the file is open");

    present(diagnostics, log, 1U);

    {
      const SwvkFrameCallTimer Outer(&diagnostics, SwvkFrameCall::kUpdateTexture);
      const SwvkFrameCallTimer Inner(&diagnostics, SwvkFrameCall::kLockTexture);
      ::Sleep(kWait);
    }

    ::Sleep(2U * kWait);

    {
      const SwvkFrameCallTimer Timer(&diagnostics, SwvkFrameCall::kDrawPrimitive);
    }

    dakt::thread([&diagnostics] -> void {
      const SwvkFrameCallTimer Timer(&diagnostics, SwvkFrameCall::kCreateTexture);
      const SwvkFrameCallTimer Inner(&diagnostics, SwvkFrameCall::kLockTexture);
      diagnostics.addEvent(SwvkFrameEvent::kTexture, SwvkFrameLog::now(), kBytes, "8x8");
      diagnostics.addUpload(SwvkFrameUpload::kTexture, kBytes);
    }).join();

    {
      const SwvkFrameEventTimer Timer(&diagnostics, SwvkFrameEvent::kReset, "");
    }
    {
      const SwvkFrameEventTimer Nothing(nullptr, SwvkFrameEvent::kReset, "");
    }
    {
      const SwvkFrameCallTimer Nothing(nullptr, SwvkFrameCall::kReset);
    }

    diagnostics.mark();
    present(diagnostics, log, 2U);
    present(diagnostics, log, 3U);
  }

  const auto Start = File.lines("start");
  checker.check(Start.size() == 1U && Start.front().contains(R"("device":"A \"card\"")"),
                "a session");
  checker.check(Start.front().contains(R"("DrawPrimitive":"draw")"), "kinds of calls");

  const auto Frames = File.lines("frame");
  checker.check(Frames.size() == 2U, "the first present only begins a frame");

  if (Frames.size() != 2U) {
    return;
  }

  const dakt::string& frame = Frames.front();
  checker.check(frame.contains(R"("UpdateTexture":[1,)") && !frame.contains("LockTexture"),
                "calls within a call belong to it");
  checker.check(frame.contains(R"("longest_call":{"name":"UpdateTexture")"), "the longest call");
  checker.check(frame.contains(R"("after":"UpdateTexture","before":"DrawPrimitive")"), "the gap");
  checker.check(!frame.contains(R"("CreateTexture":)")
                  && frame.contains(R"("other_thread_calls":2)"),
                "calls of other threads are not those of the game");
  checker.check(frame.contains(R"("name":"CreateTexture","count":1,)")
                  && frame.contains(R"("other_calls":[{"thread":)"),
                "which calls of which thread");
  checker.check(frame.contains(R"("texture":[1,1000,)") && frame.contains(R"("text":"8x8")"),
                "events of other threads");
  checker.check(frame.contains(R"("upload_texture":1000)"), "uploads");
  checker.check(frame.contains(R"("reset":[1,0,)"), "an event with a duration");
  checker.check(frame.contains(R"("marker":true)") && File.lines("marker").size() == 1U,
                "the marker");
  checker.check(Frames.back().contains(R"("events":[])")
                  && Frames.back().contains(R"("other_calls":[])")
                  && !Frames.back().contains("UpdateTexture"),
                "every frame starts from zero");
}

auto run() -> int {
  test::Checker checker;

  checkKeys(checker);
  checkOptions(checker);
  checkHitches(checker);
  checkMarker(checker);
  checkStall(checker);
  checkRecording(checker);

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
