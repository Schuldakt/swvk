/// @file dlaa_motion.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The cameras of two frames, as the pass for motion vectors takes them
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <array>
#include <optional>

#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_motion.hxx>
#include <swtor-vk/motion_vectors.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto makeTurningViewProj(const DlaaCamera& camera) noexcept -> DlaaMatrix {
  // Any mapping of depth will do, since distance does not matter to a camera that only turns. This
  // is the one of the game's sky camera.
  constexpr DlaaDepthMapping kDepth = {.scale = 1.0, .offset = -0.002};

  const auto                 Row    = [](const DlaaVector& axis, double scale, double offset) noexcept -> dakt::array<double, 4U> {
    return dakt::array<double, 4U>{axis[0U] * scale, axis[1U] * scale, axis[2U] * scale, offset};
  };

  return {Row(camera.right, camera.scaleX, 0.0),
          Row(camera.up, camera.scaleY, 0.0),
          Row(camera.forward, kDepth.scale, kDepth.offset),
          Row(camera.forward, 1.0, 0.0)};
}

auto makeMotionCameras(const DlaaFrame&                 frame,
                       const dakt::optional<DlaaFrame>& previous) noexcept -> SwvkMotionCameras {
  SwvkMotionCameras result;
  result.extent   = {.width = frame.width, .height = frame.height};
  result.skyDepth = frame.getSkyDepth();
  result.jitter   = {frame.jitter.x, frame.jitter.y};

  const DlaaFrame& before = previous && previous->world ? *previous : frame;
  result.previousJitter   = {before.jitter.x, before.jitter.y};

  if (!frame.world || !before.world) {
    return result;
  }

  const DlaaCamera& world       = frame.world->camera;
  const DlaaCamera& worldBefore = before.world->camera;
  result.world                  = {.current = world.viewProj, .previous = worldBefore.viewProj};

  if (frame.sky && before.sky) {
    result.sky = {.current = frame.sky->camera.viewProj, .previous = before.sky->camera.viewProj};
  } else {
    result.sky = {.current  = makeTurningViewProj(world),
                  .previous = makeTurningViewProj(worldBefore)};
  }

  return result;
}

DAKTLIB_END_NAMESPACE_SWVK
