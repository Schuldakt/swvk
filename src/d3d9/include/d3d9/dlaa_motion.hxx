/// @file dlaa_motion.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The cameras of two frames, as the pass for motion vectors takes them
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_D3D9_DLAA_MOTION_HXX
#define SWVK_D3D9_DLAA_MOTION_HXX

#include <core/config>

#include <optional>

#include <d3d9/dlaa_camera.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <swtor-vk/motion_vectors.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Makes the matrix of a camera that stays at the origin and only turns
///
/// Stands in for the sky camera, which turns as the camera of the world does.
[[nodiscard]] auto makeTurningViewProj(const DlaaCamera& camera) noexcept -> DlaaMatrix;

/// @brief Collects the cameras of a frame and of the one before
///
/// The sky needs its camera in both frames. Without, both get the turn of the world camera.
/// @param frame A frame that is ready
/// @param previous The one before, or nothing if it is of no use. Nothing moves then.
[[nodiscard]] auto makeMotionCameras(const DlaaFrame&                 frame,
                                     const dakt::optional<DlaaFrame>& previous) noexcept
  -> SwvkMotionCameras;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DLAA_MOTION_HXX
