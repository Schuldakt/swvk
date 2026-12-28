/// @file meta_resolve.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Views and graphics pipelines that resolve multisampled images
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_META_RESOLVE_HXX
#define SWVK_SWTOR_VK_META_RESOLVE_HXX

#include <core/config>

#include <unordered_map>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Resolve pipeline properties
///
/// This is used in a few situations where render pass resolves won't work, e.g. if the source and
/// destination offsets differ, or when unsupported resolve modes are used, such as SAMPLE_ZERO on
/// color formats for implicit resolves. Binding 0 is the color or depth view of the source and
/// binding 1 its stencil view, both for the fragment stage.
struct SwvkMetaResolve {
    /// @brief Shader arguments for resolve pipeline
    struct Args {
        VkOffset2D srcOffset = {};
        VkExtent2D extent    = {};
        /// Source and destination layer of the draw
        uint32t layer        = 0U;
        /// Stencil bit that the draw writes, for pipelines with @c bitwiseStencil
        uint32t stencilBit   = 0U;
    };

    /// @brief Look-up key for resolve pipelines
    struct Key {
        VkImageViewType       viewType              = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        VkFormat              format                = VK_FORMAT_UNDEFINED;
        VkSampleCountFlagBits samples               = VK_SAMPLE_COUNT_1_BIT;
        /// Resolve mode of color or depth. With NONE, depth is not written.
        VkResolveModeFlagBits mode                  = VK_RESOLVE_MODE_NONE;
        /// With NONE, stencil is not written
        VkResolveModeFlagBits modeStencil           = VK_RESOLVE_MODE_NONE;
        /// Whether to write stencil one bit per draw, for devices that cannot export it from
        /// shaders. The stencil write mask is dynamic then, and depth must not be resolved with the
        /// same pipeline.
        VkBool32                     bitwiseStencil = VK_FALSE;
        /// Sample that @c SAMPLE_ZERO takes, for all aspects
        uint32t                      sample         = 0U;

        [[nodiscard]] constexpr auto eq(const Key& other) const noexcept -> bool {
          return viewType
                 == other.viewType
                 && format
                 == other.format
                 && samples
                 == other.samples
                 && mode
                 == other.mode
                 && modeStencil
                 == other.modeStencil
                 && bitwiseStencil
                 == other.bitwiseStencil
                 && sample
                 == other.sample;
        }

        [[nodiscard]] constexpr auto hash() const noexcept -> usize {
          SwvkHashState state;
          state.add(static_cast<uint32t>(viewType));
          state.add(static_cast<uint32t>(format));
          state.add(static_cast<uint32t>(samples));
          state.add(static_cast<uint32t>(mode));
          state.add(static_cast<uint32t>(modeStencil));
          state.add(bitwiseStencil);
          state.add(sample);
          return state.value();
        }
    };

    const SwvkPipelineLayout* layout   = nullptr;
    VkPipeline                pipeline = VK_NULL_HANDLE;
};

/// @brief Meta resolve views
///
/// Creates views for attachment resolves if shader stage is 0, or for pipeline-based resolves and
/// copies using the given shader stage.
struct SwvkMetaResolveViews {
    /// @param dstImage Image to write
    /// @param dstSubresources Subresources to write
    /// @param dstFormat Format of the destination view
    /// @param srcImage Image to read
    /// @param srcSubresources Subresources to read
    /// @param srcFormat Format of the source views
    /// @param shaderStage Shader stage that reads the source image, or 0
    SwvkMetaResolveViews(SwvkImage&                      dstImage,
                         const VkImageSubresourceLayers& dstSubresources,
                         VkFormat                        dstFormat,
                         SwvkImage&                      srcImage,
                         const VkImageSubresourceLayers& srcSubresources,
                         VkFormat                        srcFormat,
                         VkShaderStageFlags              shaderStage);

    Rc<SwvkImageView> dstView;
    /// All aspects of the source, except stencil if a shader reads it. If there is only stencil,
    /// this is the same view as @ref srcStencilView. Never null, so its layout can always be
    /// queried.
    Rc<SwvkImageView> srcView;
    /// Stencil aspect of the source. Null if there is none, or if no shader reads it.
    Rc<SwvkImageView> srcStencilView;

    /// @brief Determines the view type for some layers of an image
    /// @param image The image
    /// @param subresources The layers
    /// @param usage Usage of the view. Render target views of 3D images are 2D arrays.
    /// @returns The view type
    [[nodiscard]] static auto viewType(const SwvkImage&                image,
                                       const VkImageSubresourceLayers& subresources,
                                       VkImageUsageFlags usage) noexcept -> VkImageViewType;
};

/// @brief Meta resolve objects
///
/// Implements resolve operations in fragment shaders when using different formats.
class SwvkMetaResolveObjects {

  public:
    explicit SwvkMetaResolveObjects(SwvkDevice* device);

    ~SwvkMetaResolveObjects();

    SwvkMetaResolveObjects(const SwvkMetaResolveObjects&)                    = delete;
    SwvkMetaResolveObjects(SwvkMetaResolveObjects&&)                         = delete;
    auto operator=(const SwvkMetaResolveObjects&) -> SwvkMetaResolveObjects& = delete;
    auto operator=(SwvkMetaResolveObjects&&) -> SwvkMetaResolveObjects&      = delete;

    /// @brief Creates or retrieves a resolve pipeline
    ///
    /// Thread-safe. The pipeline belongs to this object.
    /// @param key Requested resolve pipeline properties
    /// @returns Compatible pipeline for the operation
    /// @throws SwvkError if the pipeline cannot be created
    [[nodiscard]] auto getPipeline(const SwvkMetaResolve::Key& key) -> SwvkMetaResolve;

  private:
    SwvkDevice*                                                                  m_device = nullptr;

    Mutex                                                                        m_mutex;
    dakt::unordered_map<SwvkMetaResolve::Key, SwvkMetaResolve, SwvkHash, SwvkEq> m_pipelines;

    [[nodiscard]] auto createPipeline(const SwvkMetaResolve::Key& key) const -> SwvkMetaResolve;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_META_RESOLVE_HXX
