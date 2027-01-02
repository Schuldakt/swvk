/// @file object_motion.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Motion vectors of objects that move on their own
/// @version 0.1
/// @date 2026-12-29

#ifndef SWVK_SWTOR_VK_OBJECT_MOTION_HXX
#define SWVK_SWTOR_VK_OBJECT_MOTION_HXX

#include <core/config>

#include <array>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Bones of a skinned object. Their rotations come first, one quaternion each, then as many
/// translations.
inline constexpr uint32t kMotionBoneCount  = 100U;

/// Rows of all bones of an object
inline constexpr uint32t kMotionBoneRows   = 2U * kMotionBoneCount;

/// Rows of a matrix from the object to clip space
inline constexpr uint32t kMotionMatrixRows = 4U;

/// @brief Where the data of an object is, as numbers of rows with four floats
///
/// The layout is that of the push constants of @c object_motion.vert.
struct SwvkObjectMotionRows {
    uint32t currentMatrix  = 0U;
    /// Matrix of the frame before, which is in the rows of the current frame as well
    uint32t previousMatrix = 0U;
    /// Only for skinned objects
    uint32t currentBones   = 0U;
    /// Likewise, in the rows of the frame before
    uint32t previousBones  = 0U;
};

/// @brief A list of triangles with 16-bit indices that is drawn once more for its motion
///
/// The position is the first element of each vertex and has three floats.
struct SwvkObjectMotionDraw {
    Rc<SwvkBuffer> vertices;
    Rc<SwvkBuffer> indices;
    /// Where the first vertex begins
    VkDeviceSize vertexOffset         = 0U;
    uint32t      vertexStride         = 0U;
    /// Offsets of the weights and the numbers of the bones in a vertex, both @c D3DCOLOR
    uint32t              weightOffset = 0U;
    uint32t              boneOffset   = 0U;
    uint32t              firstIndex   = 0U;
    uint32t              indexCount   = 0U;
    int32t               baseVertex   = 0;
    VkCullModeFlags      cullMode     = VK_CULL_MODE_NONE;
    bool                 isSkinned    = false;
    SwvkObjectMotionRows rows         = {};
};

/// @brief All objects of a frame
struct SwvkObjectMotionInfo {
    dakt::vector<SwvkObjectMotionDraw> draws;
    /// Rows of this frame and of the one before
    Rc<SwvkBuffer> current;
    Rc<SwvkBuffer> previous;
    /// What the picture was moved by, in pixels, x to the right and y down
    dakt::array<float, 2U> jitter = {};
    /// Size of the scene. Its viewport begins at (0, 0) and has this size.
    VkExtent2D extent             = {};
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_OBJECT_MOTION_HXX
