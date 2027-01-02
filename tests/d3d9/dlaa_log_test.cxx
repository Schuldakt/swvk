/// @file dlaa_log_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the sums and the file of the DLAA analysis
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>

#include <com/include.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_log.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// @returns A frame that is ready
auto makeFrame(double error) -> DlaaFrame {
  constexpr double kDepthScale = 0.8;

  DlaaFrame        result;
  result.state                     = DlaaFrameState::kReady;
  result.world                     = DlaaSceneCamera();
  result.world->largestError       = error;
  result.world->camera.depth.scale = kDepthScale;
  return result;
}

void checkTotals(test::Checker& checker) {
  constexpr double  kLargeError      = 5.0;
  constexpr double  kSmallError      = 0.03;
  constexpr uint64t kCycles          = 3'000U;
  constexpr double  kCyclesPerSecond = 1e9;

  DlaaTotals        totals;
  totals.add(DlaaFrame(), {.cycles = kCycles, .viewportUpdates = 1U});
  checker.check(totals.frames == 1U && totals.states[1U] == 1U && totals.cycles == 0U, "no scene");

  DlaaFrame first      = makeFrame(kLargeError);
  first.reset          = DlaaReset::kNoHistory | DlaaReset::kDevice;
  first.earlyInterface = 1U;
  totals.add(first, {.cycles = kCycles, .viewportUpdates = 1U, .movingObjects = 3U});

  DlaaFrame second = makeFrame(kSmallError);
  second.lateDraws = 3U;
  totals.add(second, {.cycles = kCycles, .viewportUpdates = 2U, .movingObjects = 4U});

  // A scene that was drawn with an offset for nothing
  constexpr float kOffset = 0.25F;
  DlaaFrame       wasted;
  wasted.state  = DlaaFrameState::kNoCamera;
  wasted.jitter = {.x = kOffset};
  totals.add(wasted, {.cycles = kCycles});
  wasted.state = DlaaFrameState::kNoScene;
  totals.add(wasted, {.cycles = kCycles});

  checker.check(totals.states[0U] == 2U && totals.resetFrames == 1U, "ready frames");
  checker.check(totals.resets[0U] == 1U && totals.resets[1U] == 1U && totals.resets[2U] == 0U,
                "reasons");
  checker.check(totals.errors[2U] == 1U && totals.errors.back() == 1U, "errors");
  checker.check(totals.lateFrames == 1U && totals.earlyFrames == 1U, "draws in the wrong place");
  checker.check(describeDlaaTotals(totals, kCyclesPerSecond)
                  == "DLAA analysis: 5 frames, ready 2, no scene 2, no point 0, no camera 1; "
                     "1 resets: no history 1, device 1, size 0, projection 0, move 0, turn 0; "
                     "largest camera error in pixels: <=0.001 0, <=0.01 0, <=0.05 1, <=0.1 0, "
                     "<=0.5 0, <=1 0, more 1; frames with scene after the point 1, interface "
                     "before it 1; 3.0 us per frame; 1.5 viewport updates per frame for the "
                     "jitter; 3.5 moving objects per frame; "
                     "jitter without DLAA 1",
                "the line");
}

void checkFile(test::Checker& checker) {
  const dakt::filesystem::path Path =
    dakt::filesystem::temp_directory_path() / "swvk_dlaa_log_test.tsv";

  ::SetEnvironmentVariableW(L"SWVK_DLAA_LOG", Path.c_str());

  {
    const DlaaSurface Target = {.id = &Path, .width = 64U, .height = 32U};
    DlaaLog           log(false);
    checker.check(log.hasFile(), "a file");

    const DlaaSurface Sampled = {.id = &log, .width = 4U, .height = 4U};
    log.addClear(Target, 1U);
    log.addDraw({.target = Target, .writesColor = true}, {}, {});
    log.addDraw({.target = Target, .writesColor = true}, {}, {});
    log.addDraw({.target = Target}, {.isPoint = true}, {&Sampled, 1U});
    log.addCopy(Target, Sampled, true);
    log.endFrame(makeFrame(1.0), {.cycles = 1U});
    log.endFrame(DlaaFrame(), {.cycles = 1U});
  }

  ::SetEnvironmentVariableW(L"SWVK_DLAA_LOG", nullptr);

  {
    dakt::ifstream     file(Path, dakt::ios::binary);
    const dakt::string Text{dakt::istreambuf_iterator<char>(file), {}};
    const auto         Lines = dakt::ranges::count(Text, '\n');
    const auto         Tabs  = dakt::ranges::count(Text, '\t');
    checker.check(Lines == 3 && Tabs % Lines == 0, "a line of equal width per frame");
    checker.check(
      Text.contains("\tclear1 0:64x32*1|other 0:64x32 -*2|POINT other/nocolor 0:64x32 - "
                    "<1:4x4*1|copy/depth 0:64x32 >1:4x4*1|\n"),
      "the passes");
  }

  dakt::filesystem::remove(Path);

  const DlaaLog Log(false);
  checker.check(!Log.hasFile(), "no file without the variable");
}

auto run() -> int {
  test::Checker checker;

  checkTotals(checker);
  checkFile(checker);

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
