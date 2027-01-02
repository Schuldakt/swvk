/// @file motion_cameras.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Cameras like those of the game, for tests of motion vectors
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_TESTS_SUPPORT_MOTION_CAMERAS_HXX
#define SWVK_TESTS_SUPPORT_MOTION_CAMERAS_HXX

#include <core/config>

#include <array>
#include <cmath>
#include <numbers>

#include <swtor-vk/motion_vectors.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::motion {

using Vector2 = dakt::array<double, 2U>;
using Vector3 = dakt::array<double, 3U>;

/// @brief Where a camera is, and where it looks. Angles in degrees.
struct Pose {
    Vector3 position = {};
    double  yaw      = 0.0;
    double  pitch    = 0.0;
};

/// @brief <tt>depth = scale + offset / distance</tt>
struct DepthMapping {
    double                       scale  = 0.0;
    double                       offset = 0.0;

    [[nodiscard]] constexpr auto toDepth(double distance) const noexcept -> double {
      return scale + (offset / distance);
    }
};

// As in the captures of the game
inline constexpr DepthMapping kWorldDepth  = {.scale = 0.8001, .offset = -0.018};
inline constexpr DepthMapping kSkyDepth    = {.scale = 1.0001, .offset = -0.002};
inline constexpr Vector3      kSkyPosition = {0.0, -400.0, 0.0};
inline constexpr double       kFieldOfView = 50.0;

inline constexpr double       kHalf        = 0.5;

/// Largest value of a depth buffer with 24 bits
inline constexpr double kDepth24Max        = 16'777'215.0;

/// Pairs of offsets below a pixel, for this frame and the one before
inline constexpr auto     kJitters         = dakt::to_array<dakt::array<Vector2, 2U>>({
 {        Vector2{0.0, 0.0},       Vector2{0.0, 0.0}},
 {  Vector2{0.0, -0.166667},  Vector2{-0.25, 0.1667}},
 {Vector2{-0.375, -0.05556},   Vector2{0.125, 0.277}},
 {Vector2{0.4375, 0.462963},     Vector2{-0.5, -0.5}},
 {      Vector2{-0.5, -0.5}, Vector2{0.4999, 0.4999}},
});

[[nodiscard]] inline auto toRadians(double degrees) noexcept -> double {
  constexpr double kHalfCircle = 180.0;
  return degrees * dakt::numbers::pi / kHalfCircle;
}

/// @returns Pixels per unit of length at a distance of one unit
[[nodiscard]] inline auto getFocalLength(VkExtent2D extent) noexcept -> double {
  return static_cast<double>(extent.height) * kHalf / dakt::tan(toRadians(kFieldOfView * kHalf));
}

[[nodiscard]] inline auto
makeViewProj(const Pose& pose, const DepthMapping& depth, VkExtent2D extent) -> SwvkMotionMatrix {
  const double  dYaw    = toRadians(pose.yaw);
  const double  dPitch  = toRadians(pose.pitch);

  const Vector3 Right   = {dakt::cos(dYaw), 0.0, -dakt::sin(dYaw)};
  const Vector3 Forward = {
   dakt::sin(dYaw) * dakt::cos(dPitch), dakt::sin(dPitch), dakt::cos(dYaw) * dakt::cos(dPitch)};
  const Vector3 Up = {
   -dakt::sin(dYaw) * dakt::sin(dPitch), dakt::cos(dPitch), -dakt::cos(dYaw) * dakt::sin(dPitch)};

  const double dFocal  = getFocalLength(extent);
  const double dScaleX = 2.0 * dFocal / static_cast<double>(extent.width);
  const double dScaleY = 2.0 * dFocal / static_cast<double>(extent.height);

  const auto   MakeRow =
    [&pose](const Vector3& axis, double scale, double offset) -> dakt::array<double, 4U> {
    const double dMove = (axis[0U] * pose.position[0U])
                         + (axis[1U] * pose.position[1U])
                         + (axis[2U] * pose.position[2U]);
    return dakt::array<double, 4U>{
     axis[0U] * scale, axis[1U] * scale, axis[2U] * scale, offset - (dMove * scale)};
  };

  return {MakeRow(Right, dScaleX, 0.0),
          MakeRow(Up, dScaleY, 0.0),
          MakeRow(Forward, depth.scale, depth.offset),
          MakeRow(Forward, 1.0, 0.0)};
}

/// @returns The two cameras of the game. That of the sky turns with the other one, but stays where
///          it is.
[[nodiscard]] inline auto makeCameras(const Pose& current, const Pose& previous, VkExtent2D extent)
  -> SwvkMotionCameras {
  const auto MakeSky = [extent](Pose pose) -> SwvkMotionMatrix {
    pose.position = kSkyPosition;
    return makeViewProj(pose, kSkyDepth, extent);
  };

  SwvkMotionCameras result;
  result.world    = {.current  = makeViewProj(current, kWorldDepth, extent),
                     .previous = makeViewProj(previous, kWorldDepth, extent)};
  result.sky      = {.current = MakeSky(current), .previous = MakeSky(previous)};
  result.extent   = extent;
  result.skyDepth = kWorldDepth.scale;
  return result;
}

} // namespace test::motion

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_MOTION_CAMERAS_HXX
