/// @file motion_vectors_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the motion of pixels against cameras with a known movement, and its precision
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string_view>

#include <log/log.hxx>
#include <support/check.hxx>
#include <support/motion_cameras.hxx>
#include <swtor-vk/motion_vectors.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::motion::getFocalLength;
using test::motion::kDepth24Max;
using test::motion::kJitters;
using test::motion::kSkyDepth;
using test::motion::kWorldDepth;
using test::motion::makeCameras;
using test::motion::Pose;
using test::motion::toRadians;
using test::motion::Vector2;

constexpr VkExtent2D kExtent = {.width = 3'440U, .height = 1'440U};
/// Far from the origin, where floats are coarse
constexpr Pose kStart        = {
 .position = {430.0, 5.0, -230.0},
   .yaw = 37.0, .pitch = -8.0
};

/// Of the double precision path, which goes through the coordinates of the world
constexpr double kExact = 1e-6;

constexpr auto   kDistances =
  dakt::to_array<double>({0.0226, 0.05, 0.2, 1.0, 3.0, 10.0, 50.0, 200.0, 700.0, 1'100.0});

/// Steps of the grids in pixels, which hit no pattern
constexpr uint32t kStepX = 53U;
constexpr uint32t kStepY = 47U;

auto              distance(const Vector2& a, const Vector2& b) noexcept -> double {
  return dakt::hypot(a[0U] - b[0U], a[1U] - b[1U]);
}

auto isNear(const Vector2& a, const Vector2& b, double tolerance = kExact) noexcept -> bool {
  return distance(a, b) <= tolerance;
}

/// @returns The nearest value that a depth buffer with 24 bits can hold
auto quantize(double depth) noexcept -> double {
  return dakt::round(dakt::clamp(depth, 0.0, 1.0) * kDepth24Max) / kDepth24Max;
}

auto dot(const dakt::array<float, 4U>& row, const dakt::array<float, 4U>& vector) noexcept
  -> float {
  return (row[0U] * vector[0U])
         + (row[1U] * vector[1U])
         + (row[2U] * vector[2U])
         + (row[3U] * vector[3U]);
}

/// @returns What the shader calculates, with the same operations on floats
auto shaderMotion(const SwvkMotionVectorInfo& info, uint32t x, uint32t y, double depth) noexcept
  -> Vector2 {
  const auto                   Depth  = static_cast<float>(depth);
  const bool                   bSky   = Depth >= info.skyDepth;
  const SwvkMotionTransform&   move   = bSky ? info.sky : info.world;
  const dakt::array<float, 4U> Vector = {static_cast<float>(x) - info.center[0U],
                                         static_cast<float>(y) - info.center[1U],
                                         Depth - (bSky ? info.skyPivot : info.worldPivot),
                                         1.0F};
  const float                  fDelta = dot(move.w, Vector);
  const float                  fW     = 1.0F + fDelta;

  if (fW <= 0.0F) {
    return {};
  }

  constexpr auto kLimit = static_cast<float>(kMaxMotion);

  return {
   dakt::clamp((dot(move.x, Vector) - (Vector[0U] * fDelta)) / fW, -kLimit, kLimit),
   dakt::clamp((dot(move.y, Vector) - (Vector[1U] * fDelta)) / fW, -kLimit, kLimit),
  };
}

/// @brief One matrix of floats from a pixel and its depth to the previous position, as a shader
///        would do it at first
class PlainShader {

  public:
    explicit PlainShader(const SwvkMotionCameras& cameras) {
      // The images of five points give the matrix: it is linear in clip space
      const SwvkMotionVectorInfo Info     = makeMotionVectorInfo(cameras);
      const double               dPivot   = Info.worldPivot;
      const double               dCenterX = Info.center[0U];
      const double               dCenterY = Info.center[1U];

      // position before * w = motion * w + pixel * w, with everything moved back to the origin
      const auto Expand = [&](const dakt::array<float, 4U>& row) -> dakt::array<double, 4U> {
        return {row[0U],
                row[1U],
                row[2U],
                row[3U] - (row[0U] * dCenterX) - (row[1U] * dCenterY) - (row[2U] * dPivot)};
      };

      const auto X = Expand(Info.world.x);
      const auto Y = Expand(Info.world.y);
      const auto W = Expand(Info.world.w);

      for (usize i = 0U; i < X.size(); i++) {
        m_x[i] = static_cast<float>(X[i] + (dCenterX * W[i]) + (i == 0U ? 1.0 : 0.0));
        m_y[i] = static_cast<float>(Y[i] + (dCenterY * W[i]) + (i == 1U ? 1.0 : 0.0));
        m_w[i] = static_cast<float>(W[i] + (i == 3U ? 1.0 : 0.0));
      }
    }

    [[nodiscard]] auto getMotion(uint32t x, uint32t y, double depth) const noexcept -> Vector2 {
      const dakt::array<float, 4U> Vector = {
       static_cast<float>(x), static_cast<float>(y), static_cast<float>(depth), 1.0F};
      const float fW = dot(m_w, Vector);
      return {(dot(m_x, Vector) / fW) - Vector[0U], (dot(m_y, Vector) / fW) - Vector[1U]};
    }

  private:
    dakt::array<float, 4U> m_x = {};
    dakt::array<float, 4U> m_y = {};
    dakt::array<float, 4U> m_w = {};
};

template <typename Fn> void forEachPixel(const Fn& fn) {
  for (uint32t y = 0U; y < kExtent.height; y += kStepY) {
    for (uint32t x = 0U; x < kExtent.width; x += kStepX) {
      fn(x, y);
    }
  }
}

void checkStill(test::Checker& checker) {
  constexpr auto kSkyDepths = dakt::to_array<double>({0.8001, 0.9, 0.99999, 1.0});

  for (const auto& [current, previous] : kJitters) {
    SwvkMotionCameras cameras       = makeCameras(kStart, kStart, kExtent);
    cameras.jitter                  = current;
    cameras.previousJitter          = previous;

    const SwvkMotionVectorInfo Info = makeMotionVectorInfo(cameras);

    forEachPixel([&](uint32t x, uint32t y) -> void {
      const auto Check = [&](double depth) -> void {
        const Vector2 Motion = shaderMotion(Info, x, y, depth);
        checker.check(Motion[0U] == 0.0 && Motion[1U] == 0.0, "nothing moves, exactly");
        checker.check(isNear(referenceMotion(cameras, x, y, depth), {}), "nor in the reference");
      };

      for (const double dDistance : kDistances) {
        Check(quantize(kWorldDepth.toDepth(dDistance)));
      }

      for (const double dDepth : kSkyDepths) {
        Check(dDepth);
      }
    });
  }
}

void checkTranslation(test::Checker& checker) {
  constexpr double kMove    = 0.25;
  // The error of a depth that floats and matrices far from the origin leave
  constexpr double  kFloat  = 0.01;

  const double      dFocal  = getFocalLength(kExtent);
  constexpr Pose    kOrigin = {};
  constexpr uint32t kX      = 2'500U;
  constexpr uint32t kY      = 300U;
  const double dFromCenterX = static_cast<double>(kX) - (static_cast<double>(kExtent.width) / 2.0);
  const double dFromCenterY = static_cast<double>(kY) - (static_cast<double>(kExtent.height) / 2.0);

  const auto   Check        = [&](const Pose& now, double depth, const Vector2& expected) -> void {
    const SwvkMotionCameras Cameras = makeCameras(now, kOrigin, kExtent);
    checker.check(isNear(referenceMotion(Cameras, kX, kY, depth), expected), "a known movement");
    checker.check(
      isNear(shaderMotion(makeMotionVectorInfo(Cameras), kX, kY, depth), expected, kFloat),
      "a known movement in the shader");
  };

  constexpr auto kFar = dakt::to_array<double>({1.0, 3.0, 10.0, 200.0, 1'100.0});

  for (const double dDistance : kFar) {
    const double dDepth  = kWorldDepth.toDepth(dDistance);
    const double dPixels = dFocal * kMove / dDistance;

    // The camera went to the right, so everything was further to the right before
    Check(
      {
       .position = {kMove, 0.0, 0.0}
    },
      dDepth,
      {dPixels, 0.0});
    // Up: everything was higher before, where y is smaller
    Check(
      {
       .position = {0.0, kMove, 0.0}
    },
      dDepth,
      {0.0, -dPixels});
    // Forward: everything was closer to the center
    const double dShrink = (dDistance / (dDistance + kMove)) - 1.0;
    Check(
      {
       .position = {0.0, 0.0, kMove}
    },
      dDepth,
      {dFromCenterX * dShrink, dFromCenterY * dShrink});
  }

  // The sky does not move with the camera
  Check(
    {
     .position = {kMove, kMove, kMove}
  },
    1.0,
    {});
}

void checkRotation(test::Checker& checker) {
  constexpr double  kTurn    = 3.0;
  constexpr double  kFloat   = 0.01;
  constexpr uint32t kCenterX = kExtent.width / 2U;
  constexpr uint32t kCenterY = kExtent.height / 2U;
  constexpr uint32t kSide    = 900U;

  const double      dFocal   = getFocalLength(kExtent);
  const auto        Check    = [&](const SwvkMotionCameras& cameras,
                                   uint32t                  x,
                                   double                   depth,
                                   const Vector2&           expected) -> void {
    checker.check(isNear(referenceMotion(cameras, x, kCenterY, depth), expected), "a known turn");
    checker.check(
      isNear(shaderMotion(makeMotionVectorInfo(cameras), x, kCenterY, depth), expected, kFloat),
      "a known turn in the shader");
  };

  const SwvkMotionCameras Right = makeCameras({.yaw = kTurn}, {}, kExtent);
  const SwvkMotionCameras Up    = makeCameras({.pitch = kTurn}, {}, kExtent);

  // The angle of each point was larger before, whatever its distance is. Same for the sky.
  const double dSideAngle       = dakt::atan(static_cast<double>(kSide) / dFocal);
  const double dSide =
    (dFocal * dakt::tan(dSideAngle + toRadians(kTurn))) - static_cast<double>(kSide);
  const double   dCenter = dFocal * dakt::tan(toRadians(kTurn));

  constexpr auto kDepths =
    dakt::to_array<double>({kWorldDepth.toDepth(0.5), kWorldDepth.toDepth(1'000.0), 0.9, 1.0});

  for (const double dDepth : kDepths) {
    Check(Right, kCenterX, dDepth, {dCenter, 0.0});
    Check(Right, kCenterX + kSide, dDepth, {dSide, 0.0});
    Check(Up, kCenterX, dDepth, {0.0, -dCenter});
  }
}

void checkSkyLimit(test::Checker& checker) {
  constexpr Pose kNow = {
   .position = {0.5, 0.0, 0.0}
  };
  constexpr double        kStep   = 1.0 / kDepth24Max;
  constexpr uint32t       kX      = 1'000U;
  constexpr uint32t       kY      = 500U;

  const SwvkMotionCameras Cameras = makeCameras(kNow, {}, kExtent);
  const auto              Info    = makeMotionVectorInfo(Cameras);
  const double            dLimit  = Cameras.skyDepth;

  // The world still moves a little in front of the limit
  constexpr double kSteps         = 64.0;
  const double     dNearest       = dLimit - (kSteps * kStep);

  checker.check(referenceMotion(Cameras, kX, kY, dNearest)[0U] > 0.0, "the world before the limit");
  checker.check(shaderMotion(Info, kX, kY, dNearest)[0U] > 0.0, "the same in the shader");
  checker.check(isNear(referenceMotion(Cameras, kX, kY, dLimit), {}), "the sky at the limit");
  checker.check(isNear(shaderMotion(Info, kX, kY, dLimit), {}), "the same in the shader");
}

/// The vector of a point is the same wherever the jitter puts it
void checkJitter(test::Checker& checker) {
  constexpr Pose kNow = {
   .position = {430.2, 5.05, -230.1},
     .yaw = 38.0, .pitch = -8.5
  };
  constexpr double kX        = 1'234.0;
  constexpr double kY        = 321.0;
  constexpr double kDistance = 2.0;

  const double     dDepth    = kWorldDepth.toDepth(kDistance);
  const auto       Still     = makeCameras(kNow, kStart, kExtent);

  for (const auto& [current, previous] : kJitters) {
    SwvkMotionCameras cameras = Still;
    cameras.jitter            = current;
    cameras.previousJitter    = previous;

    for (const double dUsed : {dDepth, 1.0}) {
      checker.check(isNear(referenceMotion(cameras, kX + current[0U], kY + current[1U], dUsed),
                           referenceMotion(Still, kX, kY, dUsed)),
                    "the same point has the same vector with each jitter");
    }

    const auto Info        = makeMotionVectorInfo(cameras);
    cameras.previousJitter = {};
    const auto Without     = makeMotionVectorInfo(cameras);
    checker.check(Info.world.x
                    == Without.world.x
                    && Info.world.y
                    == Without.world.y
                    && Info.world.w
                    == Without.world.w,
                  "the previous jitter does not matter");
  }
}

void checkDepthRange(test::Checker& checker) {
  constexpr double kMin      = 0.25;
  constexpr double kMax      = 0.75;
  constexpr double kFloat    = 0.05;
  constexpr double kDistance = 1.5;
  constexpr Pose   kNow      = {
   .position = {430.2, 5.05, -230.1},
     .yaw = 38.0, .pitch = -8.5
  };

  const auto        Full = makeCameras(kNow, kStart, kExtent);
  SwvkMotionCameras part = Full;
  part.minDepth          = kMin;
  part.maxDepth          = kMax;
  part.skyDepth          = kMin + (Full.skyDepth * (kMax - kMin));

  const auto Info        = makeMotionVectorInfo(part);

  forEachPixel([&](uint32t x, uint32t y) -> void {
    for (const double dDepth : {kWorldDepth.toDepth(kDistance), 1.0}) {
      const double  dMapped   = kMin + (dDepth * (kMax - kMin));
      const Vector2 Reference = referenceMotion(Full, x, y, dDepth);
      checker.check(isNear(referenceMotion(part, x, y, dMapped), Reference), "part of the depth");
      checker.check(isNear(shaderMotion(Info, x, y, dMapped), Reference, kFloat),
                    "part of the depth in the shader");
    }
  });
}

void checkSpecialCases(test::Checker& checker) {
  constexpr uint32t kX   = 1'720U;
  constexpr uint32t kY   = 720U;

  // One unit in front of the camera, which was ten units further ahead before
  constexpr Pose kBefore = {
   .position = {0.0, 0.0, 10.0}
  };
  const auto   Behind = makeCameras({}, kBefore, kExtent);
  const double dDepth = kWorldDepth.toDepth(1.0);

  checker.check(isNear(referenceMotion(Behind, kX, kY, dDepth), {}, 0.0), "behind the camera");
  checker.check(isNear(shaderMotion(makeMotionVectorInfo(Behind), kX, kY, dDepth), {}, 0.0),
                "behind the camera in the shader");

  // A camera that was never set
  SwvkMotionCameras empty = makeCameras(kStart, {}, kExtent);
  empty.sky               = {};
  checker.check(isNear(referenceMotion(empty, kX, kY, 1.0), {}, 0.0), "no camera, no motion");
  checker.check(isNear(shaderMotion(makeMotionVectorInfo(empty), kX, kY, 1.0), {}, 0.0),
                "no camera, no motion in the shader");
}

struct Movement {
    dakt::string_view name;
    Pose              now;
    /// Largest error of the shader that is accepted, in pixels
    double limit = 0.0;
};

/// @brief Largest errors in pixels
struct Errors {
    double shader = 0.0;
    double plain  = 0.0;
    /// Because of the 24 bits of the depth buffer, with exact arithmetic
    double depth  = 0.0;
};

auto isOnScreen(uint32t x, uint32t y, const Vector2& motion) noexcept -> bool {
  const double dX = static_cast<double>(x) + motion[0U];
  const double dY = static_cast<double>(y) + motion[1U];
  return dX
         >= 0.0
         && dY
         >= 0.0
         && dX
         < static_cast<double>(kExtent.width)
         && dY
         < static_cast<double>(kExtent.height);
}

/// Pixels whose previous position is not on the screen have no history, so they do not count
void checkPrecision(test::Checker& checker) {
  // From kStart. The last two are the fastest move and turn of all captures.
  constexpr auto kMovements = dakt::to_array<Movement>({
   {   .name  = "slow",
    .now   = {.position = {430.01, 5.001, -230.01}, .yaw = 37.05, .pitch = -8.02},
    .limit = 0.0005},
   {    .name  = "run",
    .now   = {.position = {430.1, 5.0, -229.9}, .yaw = 39.0, .pitch = -8.5},
    .limit = 0.0005},
   {   .name  = "fast",
    .now   = {.position = {430.35, 5.0, -229.65}, .yaw = 52.5, .pitch = -8.0},
    .limit = 0.002 },
   {.name  = "extreme",
    .now   = {.position = {430.35, 5.0, -229.65}, .yaw = 67.1, .pitch = -8.0},
    .limit = 0.002 },
  });

  for (const Movement& movement : kMovements) {
    const auto        Cameras = makeCameras(movement.now, kStart, kExtent);
    const auto        Info    = makeMotionVectorInfo(Cameras);
    const PlainShader Plain(Cameras);

    dakt::cout << "  " << movement.name << ", errors in pixels: shader, one float matrix, D24\n";

    Errors all;

    for (const double dDistance : kDistances) {
      const double dDepth  = kWorldDepth.toDepth(dDistance);
      const double dStored = quantize(dDepth);
      Errors       errors;

      forEachPixel([&](uint32t x, uint32t y) -> void {
        const Vector2 Exact  = referenceMotion(Cameras, x, y, dDepth);
        const Vector2 Stored = referenceMotion(Cameras, x, y, dStored);

        if (!isOnScreen(x, y, Stored)) {
          return;
        }

        errors.shader =
          dakt::max(errors.shader, distance(shaderMotion(Info, x, y, dStored), Stored));
        errors.plain = dakt::max(errors.plain, distance(Plain.getMotion(x, y, dStored), Stored));
        errors.depth = dakt::max(errors.depth, distance(Exact, Stored));
      });

      dakt::cout
        << "    distance "
        << dDistance
        << ": "
        << errors.shader
        << ", "
        << errors.plain
        << ", "
        << errors.depth
        << '\n';

      all.shader = dakt::max(all.shader, errors.shader);
      all.plain  = dakt::max(all.plain, errors.plain);
      all.depth  = dakt::max(all.depth, errors.depth);
    }

    double sky = 0.0;

    forEachPixel([&](uint32t x, uint32t y) -> void {
      const Vector2 Reference = referenceMotion(Cameras, x, y, 1.0);

      if (isOnScreen(x, y, Reference)) {
        sky = dakt::max(sky, distance(shaderMotion(Info, x, y, 1.0), Reference));
      }
    });

    dakt::cout
      << "    worst: "
      << all.shader
      << ", "
      << all.plain
      << ", "
      << all.depth
      << ", sky "
      << sky
      << '\n';

    checker.check(all.shader <= movement.limit && sky <= movement.limit, "precise enough");
    checker.check(all.shader <= all.plain, "better than one matrix");
  }
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::swvk::checkStill(checker);
    dakt::swvk::checkTranslation(checker);
    dakt::swvk::checkRotation(checker);
    dakt::swvk::checkSkyLimit(checker);
    dakt::swvk::checkJitter(checker);
    dakt::swvk::checkDepthRange(checker);
    dakt::swvk::checkSpecialCases(checker);
    dakt::swvk::checkPrecision(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
