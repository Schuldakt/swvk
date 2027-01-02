/// @file meta_motion.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Pipelines for motion vectors
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_SWTOR_VK_META_MOTION_HXX
#define SWVK_SWTOR_VK_META_MOTION_HXX

#include <core/config>

#include <array>

#include <swtor-vk/object_motion.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Push data of the pipelines for objects. The layout is that of @c object_motion.vert and
///        @c object_motion.frag.
struct SwvkObjectMotionArgs {
    SwvkObjectMotionRows rows;
    /// Middle of the picture in window coordinates
    dakt::array<float, 2U> center     = {};
    /// Half of its size
    dakt::array<float, 2U> halfExtent = {};
    /// How far the depth of a pixel can be from that of the object that it shows
    float tolerance                   = 0.0F;
    /// The same as a part of the change of depth from one pixel to the next, which is added
    float slopeTolerance              = 0.0F;
};

/// @brief The pipelines that calculate motion vectors
///
/// The first gets them from depth. The storage image for the vectors is the first binding, depth
/// the second. The push data is a @ref SwvkMotionVectorInfo.
///
/// The others draw objects into an image of the format @ref kObjectFormat. The first two bindings
/// are the rows of this frame and of the one before, the third is the depth of the scene. Vertex
/// bindings 0 to 2 are positions, weights and bones, each with a dynamic stride.
class SwvkMetaMotionObjects {

  public:
    /// Size of a workgroup in both dimensions
    static constexpr uint32t  kGroupSize    = 8U;
    static constexpr VkFormat kObjectFormat = VK_FORMAT_R16G16_SFLOAT;

    /// @throws SwvkError if a pipeline cannot be created
    explicit SwvkMetaMotionObjects(SwvkDevice* device);

    ~SwvkMetaMotionObjects();

    SwvkMetaMotionObjects(const SwvkMetaMotionObjects&)                                  = delete;
    SwvkMetaMotionObjects(SwvkMetaMotionObjects&&)                                       = delete;
    auto               operator=(const SwvkMetaMotionObjects&) -> SwvkMetaMotionObjects& = delete;
    auto               operator=(SwvkMetaMotionObjects&&) -> SwvkMetaMotionObjects&      = delete;

    [[nodiscard]] auto layout() const noexcept -> const SwvkPipelineLayout* { return m_layout; }

    [[nodiscard]] auto pipeline() const noexcept -> VkPipeline { return m_pipeline; }

    /// @brief Creates what @ref objectPipeline returns, unless it is there
    /// @throws SwvkError if a pipeline cannot be created
    void prepareObjects();

    /// @returns Whether @ref prepareObjects was successful
    [[nodiscard]] auto hasObjects() const noexcept -> bool {
      return m_skinned_pipeline != VK_NULL_HANDLE;
    }

    [[nodiscard]] auto objectLayout() const noexcept -> const SwvkPipelineLayout* {
      return m_object_layout;
    }

    [[nodiscard]] auto objectPipeline(bool isSkinned) const noexcept -> VkPipeline {
      return isSkinned ? m_skinned_pipeline : m_rigid_pipeline;
    }

  private:
    SwvkDevice*               m_device           = nullptr;
    const SwvkPipelineLayout* m_layout           = nullptr;
    VkPipeline                m_pipeline         = VK_NULL_HANDLE;
    const SwvkPipelineLayout* m_object_layout    = nullptr;
    VkPipeline                m_rigid_pipeline   = VK_NULL_HANDLE;
    VkPipeline                m_skinned_pipeline = VK_NULL_HANDLE;

    void                      destroyPipelines() noexcept;

    [[nodiscard]] auto        createObjectPipeline(bool isSkinned) const -> VkPipeline;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_META_MOTION_HXX
