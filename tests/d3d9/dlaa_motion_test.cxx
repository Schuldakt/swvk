/// @file dlaa_motion_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the cameras that motion vectors are made of, and the list of frames for files
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <istream>
#include <optional>
#include <sstream>
#include <string_view>
#include <vector>

#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_dump.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_jitter.hxx>
#include <d3d9/dlaa_motion.hxx>
#include <d3d9/dlaa_scene.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/motion_vectors.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::dlaa::makeSky;
using test::dlaa::makeViewProj;
using test::dlaa::View;

constexpr double   kTolerance = 1e-6;
constexpr uint32t  kWidth     = 3'440U;
constexpr uint32t  kHeight    = 1'440U;
/// Pixels all over the picture
constexpr auto     kPixels    = dakt::to_array<dakt::array<double, 2U>>({
 {   0.0,    0.0},
 {1720.0,  720.0},
 {3439.0, 1439.0},
 { 300.0, 1200.0}
});

/// @returns A frame that is ready, as the tracker gives it
auto makeFrame(const View& view, bool hasSky, const DlaaOffset& jitter) -> DlaaFrame {
  DlaaFrame result;
  result.state  = DlaaFrameState::kReady;
  result.width  = kWidth;
  result.height = kHeight;
  result.jitter = jitter;
  result.world  = DlaaSceneCamera{.camera = *makeDlaaCamera(makeViewProj(view))};

  if (hasSky) {
    result.sky = DlaaSceneCamera{.camera = *makeDlaaCamera(makeViewProj(makeSky(view)))};
  }

  return result;
}

/// @returns Whether two matrices are the same, up to what the compiler calculates in advance
auto isClose(const DlaaMatrix& a, const DlaaMatrix& b) -> bool {
  constexpr double kRounding = 1e-9;

  for (usize i = 0U; i < a.size(); i++) {
    for (usize j = 0U; j < a.size(); j++) {
      if (!(dakt::abs(a[i][j] - b[i][j]) < kRounding)) {
        return false;
      }
    }
  }

  return true;
}

/// @returns The largest difference between the motion of two pairs of cameras at a depth
auto compare(const SwvkMotionCameras& a, const SwvkMotionCameras& b, double depth) -> double {
  double result = 0.0;

  for (const auto& [X, Y] : kPixels) {
    const auto First  = referenceMotion(a, X, Y, depth);
    const auto Second = referenceMotion(b, X, Y, depth);
    result = dakt::max(result, dakt::hypot(First[0U] - Second[0U], First[1U] - Second[1U]));
  }

  return result;
}

void checkCameras(test::Checker& checker) {
  constexpr DlaaOffset kNow    = {.x = 0.25F, .y = -0.375F};
  constexpr DlaaOffset kBefore = {.x = -0.5F, .y = 0.125F};
  constexpr double     kTurn   = 0.03;
  constexpr double     kMove   = 0.4;
  /// Depth of something in the world, and of something in the sky
  constexpr double     kNear   = 0.5;
  constexpr double     kFar    = 0.9995;
  /// The sky camera is not quite at infinity where nothing was drawn
  constexpr double     kLoose  = 1e-3;

  const View           Old;
  View                 current  = Old;
  current.yaw                  += kTurn;
  current.pitch                -= kTurn;
  current.position[0U]         += kMove;

  const DlaaFrame   Frame       = makeFrame(current, true, kNow);
  const auto        Previous    = dakt::optional(makeFrame(Old, true, kBefore));
  const auto        Cameras     = makeMotionCameras(Frame, Previous);

  checker.check(Cameras.extent.width == kWidth && Cameras.extent.height == kHeight, "the size");
  checker.check(Cameras.jitter
                  == dakt::array<double, 2U>{kNow.x, kNow.y}
                  && Cameras.previousJitter
                  == dakt::array<double, 2U>{kBefore.x, kBefore.y},
                "both offsets");
  checker.check(Cameras.skyDepth == Frame.getSkyDepth(), "the limit is that of the frame");
  checker.check(isClose(Cameras.world.current, makeViewProj(current))
                  && isClose(Cameras.world.previous, makeViewProj(Old))
                  && isClose(Cameras.sky.current, makeViewProj(makeSky(current)))
                  && isClose(Cameras.sky.previous, makeViewProj(makeSky(Old))),
                "both cameras of both frames");

  // Without a sky camera in one of the frames, the turn of the world camera is the same motion
  DlaaFrame withoutSky = Frame;
  withoutSky.sky.reset();
  auto previousWithout = Previous;
  previousWithout->sky.reset();

  for (const auto& other : {makeMotionCameras(withoutSky, Previous),
                            makeMotionCameras(Frame, previousWithout),
                            makeMotionCameras(withoutSky, previousWithout)}) {
    checker.check(compare(Cameras, other, kFar) < kTolerance, "the sky turns as the world does");
    checker.check(compare(Cameras, other, 1.0) < kLoose, "also where nothing was drawn");
    checker.check(compare(Cameras, other, kNear) == 0.0, "the world stays the same");
  }

  // The first frame of a history, with and without a sky
  for (const DlaaFrame& first : {Frame, DlaaFrame(withoutSky)}) {
    const auto Still = makeMotionCameras(first, dakt::nullopt);
    checker.check(Still.world.current == Still.world.previous
                    && Still.sky.current == Still.sky.previous,
                  "nothing moves without a frame before");
  }
}

void checkFrames(test::Checker& checker) {
  using Ranges                     = dakt::vector<DlaaFrameRange>;

  constexpr DlaaFrameRange kSingle = {.first = 12U, .last = 12U};
  constexpr DlaaFrameRange kSeveral = {.first = 800U, .last = 815U};
  constexpr uint64t        kNumber  = 17U;
  constexpr DlaaOffset     kJitter  = {.x = 0.25F, .y = -0.5F};

  checker.check(parseDlaaFrames("").empty(), "nothing");
  checker.check(parseDlaaFrames("12") == Ranges{kSingle}, "a frame");
  checker.check(parseDlaaFrames("12,800-815,12") == Ranges{kSingle, kSeveral, kSingle},
                "frames and a range");
  checker.check(parseDlaaFrames("x,12,-3,7-,1-2x") == Ranges{kSingle},
                "what is no number is left out");

  const DlaaFrame    Frame   = makeFrame(View(), true, kJitter);
  const auto         Cameras = makeMotionCameras(Frame, dakt::nullopt);
  dakt::stringstream stream(describeDlaaDump(kNumber, Cameras, true));
  uint64t            frame   = 0U;
  double             jitterX = 0.0;
  double             jitterY = 0.0;
  int                reset   = 0;
  stream >> frame >> jitterX >> jitterY >> reset;
  checker.check(frame == kNumber && jitterX == kJitter.x && jitterY == kJitter.y && reset == 1, "the line");

  for (const SwvkMotionMatrix* pMatrix : {&Cameras.world.current,
                                          &Cameras.world.previous,
                                          &Cameras.sky.current,
                                          &Cameras.sky.previous}) {
    SwvkMotionMatrix read = {};

    for (auto& row : read) {
      for (double& value : row) {
        stream >> value;
      }
    }

    checker.check(read == *pMatrix, "matrices without a loss");
  }

  checker.check(!stream.fail() && (stream >> dakt::ws).eof(), "and nothing else");
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::swvk::checkCameras(checker);
    dakt::swvk::checkFrames(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
