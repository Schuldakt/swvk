/// @file motion_vectors.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Motion vectors of what only moves because the camera does, from the depth buffer
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_SWTOR_VK_MOTION_VECTORS_HXX
#define SWVK_SWTOR_VK_MOTION_VECTORS_HXX

#include <core/config>

#include <array>

#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Longest vector in each direction, in pixels. A half float cannot hold twice as much.
inline constexpr double kMaxMotion = 32'768.0;

/// @brief Rows of a matrix for column vectors: <tt>clip[i] = dot(matrix[i], position)</tt>
///
/// The same type as @c DlaaMatrix of the frontend.
using SwvkMotionMatrix             = dakt::array<dakt::array<double, 4U>, 4U>;

/// @brief The matrices of a camera in two frames, from the world to clip space, without jitter
///
/// Clip space is that of Direct3D: y up, depth from 0 to 1.
struct SwvkMotionCamera {
    SwvkMotionMatrix current  = {};
    SwvkMotionMatrix previous = {};
};

/// @brief All that the motion of a pixel depends on
struct SwvkMotionCameras {
    SwvkMotionCamera world;
    SwvkMotionCamera sky;
    /// What the picture was moved by, in pixels, x to the right and y down
    dakt::array<double, 2U> jitter         = {};
    /// The same for the frame before. **Has no effect:** the vectors lead to where something would
    /// have been without jitter. Here so that callers need not know that.
    dakt::array<double, 2U> previousJitter = {};
    /// Size of the scene in pixels. Its viewport begins at (0, 0) and has this size.
    VkExtent2D extent                      = {};
    /// Pixels with this depth or more belong to the sky camera
    double skyDepth                        = 1.0;
    /// Depth range of the viewport that the scene was drawn with
    double minDepth                        = 0.0;
    double maxDepth                        = 1.0;
};

/// @brief Moves of one camera, as the shader computes them
///
/// With <tt>q = (pixel - center, depth - pivot, 1)</tt>, the motion in pixels is
/// <tt>(dot(x, q), dot(y, q)) - (pixel - center) * dot(w, q)</tt>, divided by
/// <tt>1 + dot(w, q)</tt>. All rows are 0 if the camera has not moved.
struct SwvkMotionTransform {
    dakt::array<float, 4U> x = {};
    dakt::array<float, 4U> y = {};
    dakt::array<float, 4U> w = {};
};

/// @brief Push data of the shader. The layout is that of @c motion_vectors.comp.
struct SwvkMotionVectorInfo {
    SwvkMotionTransform    world;
    SwvkMotionTransform    sky;
    dakt::array<float, 2U> center       = {};
    /// Depth of what is infinitely far away. The difference to it is exact for far pixels.
    float                    worldPivot = 0.0F;
    float                    skyPivot   = 0.0F;
    dakt::array<uint32t, 2U> extent     = {};
    float                    skyDepth   = 1.0F;
};

/// @brief Prepares the motion vectors of a frame
///
/// Everything that needs more precision than the shader has is done here. A camera whose current
/// matrix has no inverse gives no motion.
[[nodiscard]] auto makeMotionVectorInfo(const SwvkMotionCameras& cameras) -> SwvkMotionVectorInfo;

/// @brief Calculates the motion of a pixel step by step in double precision. For tests.
/// @param cameras The cameras
/// @param pixelX Column of the pixel, its center is at the whole number
/// @param pixelY Row of the pixel, from the top
/// @param depth Its value in the depth buffer
/// @returns Position in the previous frame minus that in the current one, in pixels, x to the
///          right and y down. (0, 0) for what was behind the previous camera.
[[nodiscard]] auto
referenceMotion(const SwvkMotionCameras& cameras, double pixelX, double pixelY, double depth)
  -> dakt::array<double, 2U>;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_MOTION_VECTORS_HXX
