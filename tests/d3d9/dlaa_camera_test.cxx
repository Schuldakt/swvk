/// @file dlaa_camera_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Recovers known cameras from matrices as the game uploads them
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <array>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <span>
#include <vector>

#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_scene.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::dlaa::makeSky;
using test::dlaa::makeViewProj;
using test::dlaa::makeWorld;
using test::dlaa::Registers;
using test::dlaa::View;

constexpr uint32t kWidth  = 3'440U;
constexpr uint32t kHeight = 1'440U;

auto              isNear(double a, double b, double tolerance) -> bool {
  return dakt::abs(a - b) <= tolerance;
}

/// @returns The camera that an object tells, after its matrices were rounded to floats
auto recover(const View& view, uint32t object) -> DlaaMatrix {
  Registers registers;
  registers.set(0U, multiply(makeViewProj(view), makeWorld(object)));
  registers.set(4U, makeWorld(object), 3U);

  const auto Rows = dakt::span<const Vector4>(registers.values);
  return multiply(toDlaaMatrix(Rows.first(4U)),
                  invert(toDlaaMatrix(Rows.subspan(4U, 3U))).value_or(DlaaMatrix()));
}

void checkMatrices(test::Checker& checker) {
  constexpr double kTolerance = 1e-9;

  const DlaaMatrix Matrix     = makeWorld(3U);
  const auto       Inverse    = invert(Matrix);
  checker.check(Inverse.has_value(), "a matrix with an inverse");

  const DlaaMatrix Identity = multiply(Matrix, Inverse.value_or(DlaaMatrix()));

  for (usize i = 0U; i < Identity.size(); i++) {
    for (usize j = 0U; j < Identity.size(); j++) {
      checker.check(isNear(Identity[i][j], i == j ? 1.0 : 0.0, kTolerance), "inverse");
    }
  }

  checker.check(!invert(DlaaMatrix()), "a matrix without an inverse");

  DlaaMatrix invalid = Matrix;
  invalid[0U].fill(dakt::nan(""));
  checker.check(!invert(invalid), "a matrix that is not a number");
}

void checkCamera(test::Checker& checker) {
  constexpr double kTolerance = 1e-9;

  const View       Expected;
  const auto       Camera = makeDlaaCamera(makeViewProj(Expected));

  if (!Camera) {
    checker.check(false, "a perspective camera");
    return;
  }

  checker.check(isNear(Camera->depth.scale, Expected.depth, kTolerance)
                  && isNear(Camera->depth.offset, Expected.offset, kTolerance),
                "depth mapping");
  checker.check(isNear(Camera->scaleX, Expected.scaleX, kTolerance)
                  && isNear(Camera->scaleY, Expected.scaleY, kTolerance),
                "field of view");

  for (usize i = 0U; i < Expected.position.size(); i++) {
    checker.check(isNear(Camera->position[i], Expected.position[i], kTolerance), "position");
  }

  constexpr double kDistance          = 25.0;
  constexpr double kDistanceTolerance = 1e-6;
  constexpr double kNearPlane         = 0.0225;
  constexpr double kNearTolerance     = 1e-4;
  const double     dDepth             = Expected.depth + (Expected.offset / kDistance);
  checker.check(isNear(Camera->depth.toDistance(dDepth), kDistance, kDistanceTolerance),
                "depth to distance");
  checker.check(isNear(Camera->depth.nearPlane(), kNearPlane, kNearTolerance), "near plane");

  // An orthographic projection, as for shadow maps
  DlaaMatrix flat = makeViewProj(Expected);
  flat[3U]        = {0.0, 0.0, 0.0, 1.0};
  checker.check(!makeDlaaCamera(flat), "no camera without perspective");
}

/// @brief A known camera has to come back from what single objects tell
void checkRecovery(test::Checker& checker) {
  constexpr uint32t kObjects        = 40U;
  /// In pixels at 3440x1440, for points that are 1 to 100 units away
  constexpr double kSingleTolerance = 0.2;
  constexpr double kTolerance       = 0.05;
  constexpr double kMoveTolerance   = 1e-4;

  for (const View& view : {View{}, makeSky(View{})}) {
    const DlaaMatrix         Expected = makeViewProj(view);
    const auto               Camera   = makeDlaaCamera(Expected);
    dakt::vector<DlaaMatrix> matrices;

    for (uint32t i = 0U; i < kObjects; i++) {
      matrices.push_back(recover(view, i));
      checker.check(measureDifference(*Camera, matrices.back(), kWidth, kHeight) < kSingleTolerance,
                    "the camera of one object");
    }

    // Objects of another camera, fewer than half
    constexpr uint32t kOthers   = 15U;
    constexpr double  kOtherYaw = 2.0;
    View              other     = view;
    other.position[0U]          = 0.0;
    other.yaw                   = kOtherYaw;

    for (uint32t i = 0U; i < kOthers; i++) {
      matrices.push_back(recover(other, i));
    }

    const DlaaMatrix Combined = combineMatrices(matrices);
    checker.check(measureDifference(*Camera, Combined, kWidth, kHeight) < kTolerance,
                  "the camera of all objects");

    const auto Recovered = makeDlaaCamera(Combined);
    checker.check(Recovered && measureMove(*Recovered, *Camera) < kMoveTolerance, "its position");
  }
}

/// @brief Depth has the same mapping in the matrix of any object
void checkDepthMapping(test::Checker& checker) {
  constexpr uint32t kObjects         = 40U;
  constexpr double  kScaleTolerance  = 1e-5;
  constexpr double  kOffsetTolerance = 1e-3;

  for (const View& view : {View{}, makeSky(View{})}) {
    for (uint32t i = 0U; i < kObjects; i++) {
      Registers registers;
      registers.set(0U, multiply(makeViewProj(view), makeWorld(i)));

      const auto Mapping = getDepthMapping(registers.values[2U], registers.values[3U]);
      checker.check(Mapping
                      && isNear(Mapping->scale, view.depth, kScaleTolerance)
                      && isNear(Mapping->offset, view.offset, kOffsetTolerance),
                    "depth mapping from the matrix of an object");
    }
  }

  checker.check(!getDepthMapping(Vector4(0.0F, 0.0F, 1.0F, 0.0F), Vector4(0.0F, 0.0F, 0.0F, 1.0F)),
                "no mapping without perspective");
}

void checkChanges(test::Checker& checker) {
  constexpr double kTolerance = 1e-6;
  constexpr double kDegree    = 0.017453292519943295;
  constexpr double kRight     = 3.0;
  constexpr double kAhead     = 4.0;
  constexpr double kTurn      = 30.0;

  const View       Before;
  View             after  = Before;
  after.position[0U]     += kRight;
  after.position[2U]     -= kAhead;
  after.yaw              += kTurn * kDegree;

  // Without pitch, so that all of the turn is around one axis
  View level              = Before;
  level.pitch             = 0.0;
  after.pitch             = 0.0;

  const auto First        = makeDlaaCamera(makeViewProj(level));
  const auto Second       = makeDlaaCamera(makeViewProj(after));
  checker.check(isNear(measureMove(*First, *Second), dakt::hypot(kRight, kAhead), kTolerance),
                "distance");
  checker.check(isNear(measureTurn(*First, *Second), kTurn, kTolerance), "angle");
  checker.check(isNear(measureTurn(*First, *First), 0.0, kTolerance), "no change");
}

auto run() -> int {
  test::Checker checker;

  checkMatrices(checker);
  checkCamera(checker);
  checkRecovery(checker);
  checkDepthMapping(checker);
  checkChanges(checker);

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
