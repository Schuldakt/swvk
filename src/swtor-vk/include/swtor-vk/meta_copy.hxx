/// @file meta_copy.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Pipelines that copy between images, and between images and buffers
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_META_COPY_HXX
#define SWVK_SWTOR_VK_META_COPY_HXX

#include <core/config>

#include <array>
#include <unordered_map>

#include <swtor-vk/hash.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Image-to-image copy pipeline
///
/// The use case for these pipelines is to implement copies between color and depth images on
/// devices that do not support maintenance8, as well as depth-stencil copies on older AMD drivers
/// where the native copy is inefficient. Binding 0 is the color or depth view of the source and
/// binding 1 its stencil view, both for the fragment stage.
struct SwvkMetaImageCopy {
    /// @brief Shader args for image to image copies
    struct Args {
        VkOffset3D srcOffset = {};
        VkExtent3D srcExtent = {};
        /// Source and destination layer of the draw. Ignored for 3D views, where there is one
        /// instance per layer.
        uint32t layerIndex   = 0U;
        /// Stencil bit that the draw writes, for pipelines with @c bitwiseStencil
        uint32t stencilBit   = 0U;
    };

    /// @brief Look-up key for image copy pipelines
    struct Key {
        VkImageViewType       srcViewType           = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        VkFormat              dstFormat             = VK_FORMAT_UNDEFINED;
        VkImageAspectFlags    dstAspects            = 0U;
        VkSampleCountFlagBits samples               = VK_SAMPLE_COUNT_1_BIT;
        /// Whether to write stencil one bit per draw, for devices that cannot export it from
        /// shaders. The stencil write mask is dynamic then, and stencil has to be the only aspect.
        VkBool32                     bitwiseStencil = VK_FALSE;

        [[nodiscard]] constexpr auto eq(const Key& other) const noexcept -> bool {
          return srcViewType
                 == other.srcViewType
                 && dstFormat
                 == other.dstFormat
                 && dstAspects
                 == other.dstAspects
                 && samples
                 == other.samples
                 && bitwiseStencil
                 == other.bitwiseStencil;
        }

        [[nodiscard]] constexpr auto hash() const noexcept -> usize {
          SwvkHashState state;
          state.add(static_cast<uint32t>(srcViewType));
          state.add(static_cast<uint32t>(dstFormat));
          state.add(dstAspects);
          state.add(static_cast<uint32t>(samples));
          state.add(bitwiseStencil);
          return state.value();
        }
    };

    const SwvkPipelineLayout* layout   = nullptr;
    VkPipeline                pipeline = VK_NULL_HANDLE;
};

/// @brief Input attachment to image copy pipeline
///
/// Copies from a render target within the render pass that writes it. Binding 0 is the input
/// attachment and binding 1 the storage image, both for the fragment stage.
struct SwvkMetaInputAttachmentImageCopy {
    /// @brief Shader args for input attachment copies
    struct Args {
        VkOffset2D srcOffset = {};
        VkOffset2D dstOffset = {};
        /// Layer of the render pass that the draw goes to
        uint32t srcLayer     = 0U;
        uint32t dstLayer     = 0U;
    };

    /// @brief Look-up key for input attachment copy pipelines
    struct Key {
        VkImageViewType srcViewType                              = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        VkImageViewType dstViewType                              = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        VkFormat        dstFormat                                = VK_FORMAT_UNDEFINED;
        /// Index of the render target to read
        uint32t srcAttachment                                    = 0U;
        /// Formats of the render pass
        dakt::array<VkFormat, kMaxNumRenderTargets> colorFormats = {};
        VkFormat                                    depthFormat  = VK_FORMAT_UNDEFINED;

        [[nodiscard]] constexpr auto                eq(const Key& other) const noexcept -> bool {
          return srcViewType
                 == other.srcViewType
                 && dstViewType
                 == other.dstViewType
                 && dstFormat
                 == other.dstFormat
                 && srcAttachment
                 == other.srcAttachment
                 && colorFormats
                 == other.colorFormats
                 && depthFormat
                 == other.depthFormat;
        }

        [[nodiscard]] constexpr auto hash() const noexcept -> usize {
          SwvkHashState state;
          state.add(static_cast<uint32t>(srcViewType));
          state.add(static_cast<uint32t>(dstViewType));
          state.add(static_cast<uint32t>(dstFormat));
          state.add(srcAttachment);

          for (const VkFormat Format : colorFormats) {
            state.add(static_cast<uint32t>(Format));
          }

          state.add(static_cast<uint32t>(depthFormat));
          return state.value();
        }
    };

    const SwvkPipelineLayout* layout   = nullptr;
    VkPipeline                pipeline = VK_NULL_HANDLE;
};

/// @brief Buffer-to-image copy pipeline
///
/// The primary use case for these pipelines is to support interleaved depth-stencil uploads, as
/// well as moving data to multisampled images. The only binding is the uniform texel buffer to copy
/// from, for the fragment stage.
struct SwvkMetaBufferToImageCopy {
    /// @brief Shader args for buffer to image copies
    struct Args {
        VkOffset3D srcOffset = {};
        /// Row length and number of rows per layer in the buffer, in texels
        VkExtent2D srcExtent = {};
        VkExtent3D dstExtent = {};
        /// Destination layer of the draw. Ignored for 3D views, where there is one instance per
        /// layer.
        uint32t layerIndex   = 0U;
        /// Stencil bit that the draw writes, for pipelines with @c bitwiseStencil
        uint32t stencilBit   = 0U;
    };

    /// @brief Look-up key for copy pipelines
    struct Key {
        /// Type of the image, where 3D images are not 2D arrays
        VkImageViewType dstViewType                 = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        /// Format of the data in the buffer
        VkFormat srcFormat                          = VK_FORMAT_UNDEFINED;
        VkFormat dstFormat                          = VK_FORMAT_UNDEFINED;
        /// Format of the texel buffer view
        VkFormat              bufferFormat          = VK_FORMAT_UNDEFINED;
        VkImageAspectFlags    dstAspects            = 0U;
        VkSampleCountFlagBits samples               = VK_SAMPLE_COUNT_1_BIT;
        /// See @ref SwvkMetaImageCopy::Key
        VkBool32                     bitwiseStencil = VK_FALSE;

        [[nodiscard]] constexpr auto eq(const Key& other) const noexcept -> bool {
          return dstViewType
                 == other.dstViewType
                 && srcFormat
                 == other.srcFormat
                 && dstFormat
                 == other.dstFormat
                 && bufferFormat
                 == other.bufferFormat
                 && dstAspects
                 == other.dstAspects
                 && samples
                 == other.samples
                 && bitwiseStencil
                 == other.bitwiseStencil;
        }

        [[nodiscard]] constexpr auto hash() const noexcept -> usize {
          SwvkHashState state;
          state.add(static_cast<uint32t>(dstViewType));
          state.add(static_cast<uint32t>(dstFormat));
          state.add(dstAspects);
          state.add(static_cast<uint32t>(srcFormat));
          state.add(static_cast<uint32t>(bufferFormat));
          state.add(static_cast<uint32t>(samples));
          state.add(bitwiseStencil);
          return state.value();
        }
    };

    const SwvkPipelineLayout* layout   = nullptr;
    VkPipeline                pipeline = VK_NULL_HANDLE;
};

/// @brief Image to buffer copy pipeline
///
/// Used primarily to write out interleaved depth-stencil data to buffers. Binding 0 is the storage
/// texel buffer, binding 1 the color or depth view of the source and binding 2 its stencil view,
/// all for the compute stage.
struct SwvkMetaImageToBufferCopy {
    /// @brief Shader args for image to buffer copies
    struct Args {
        VkOffset3D dstOffset = {};
        /// Row length and number of rows per layer in the buffer, in texels
        VkExtent2D dstExtent = {};
        VkOffset3D srcOffset = {};
        VkExtent3D srcExtent = {};
    };

    /// @brief Look-up key for copy pipelines
    struct Key {
        VkImageViewType srcViewType            = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        /// Format of the data in the buffer
        VkFormat srcFormat                     = VK_FORMAT_UNDEFINED;
        /// Format of the texel buffer view
        VkFormat                     dstFormat = VK_FORMAT_UNDEFINED;

        [[nodiscard]] constexpr auto eq(const Key& other) const noexcept -> bool {
          return srcViewType
                 == other.srcViewType
                 && srcFormat
                 == other.srcFormat
                 && dstFormat
                 == other.dstFormat;
        }

        [[nodiscard]] constexpr auto hash() const noexcept -> usize {
          SwvkHashState state;
          state.add(static_cast<uint32t>(srcViewType));
          state.add(static_cast<uint32t>(srcFormat));
          state.add(static_cast<uint32t>(dstFormat));
          return state.value();
        }
    };

    const SwvkPipelineLayout* layout   = nullptr;
    VkPipeline                pipeline = VK_NULL_HANDLE;
    /// The number of workgroups is the extent divided by this, and in the third dimension
    /// multiplied by the number of layers
    VkExtent3D workgroupSize           = {};
};

/// @brief Pair of view formats for copy operation
struct SwvkMetaCopyFormats {
    VkFormat dstFormat = VK_FORMAT_UNDEFINED;
    VkFormat srcFormat = VK_FORMAT_UNDEFINED;
};

/// @brief Meta copy objects
///
/// Meta copy operations are necessary in order to copy data between color and depth images. All
/// functions are thread-safe, and the pipelines belong to this object.
class SwvkMetaCopyObjects {

  public:
    explicit SwvkMetaCopyObjects(SwvkDevice* device);

    ~SwvkMetaCopyObjects();

    SwvkMetaCopyObjects(const SwvkMetaCopyObjects&)                    = delete;
    SwvkMetaCopyObjects(SwvkMetaCopyObjects&&)                         = delete;
    auto operator=(const SwvkMetaCopyObjects&) -> SwvkMetaCopyObjects& = delete;
    auto operator=(SwvkMetaCopyObjects&&) -> SwvkMetaCopyObjects&      = delete;

    /// @brief Gets or creates pipeline for image copies
    /// @param key Pipeline properties
    /// @returns Pipeline object
    /// @throws SwvkError if the pipeline cannot be created
    [[nodiscard]] auto getPipeline(const SwvkMetaImageCopy::Key& key) -> SwvkMetaImageCopy;

    /// @brief Gets or creates pipeline for input attachment-based image copies
    /// @param key Pipeline properties
    /// @returns Pipeline object
    /// @throws SwvkError if the pipeline cannot be created
    [[nodiscard]] auto getPipeline(const SwvkMetaInputAttachmentImageCopy::Key& key)
      -> SwvkMetaInputAttachmentImageCopy;

    /// @brief Gets or creates pipeline for buffer to image copies
    /// @param key Pipeline properties
    /// @returns Pipeline object
    /// @throws SwvkError if the pipeline cannot be created
    [[nodiscard]] auto getPipeline(const SwvkMetaBufferToImageCopy::Key& key)
      -> SwvkMetaBufferToImageCopy;

    /// @brief Gets or creates pipeline for image to buffer copies
    /// @param key Pipeline properties
    /// @returns Pipeline object
    /// @throws SwvkError if the pipeline cannot be created
    [[nodiscard]] auto getPipeline(const SwvkMetaImageToBufferCopy::Key& key)
      -> SwvkMetaImageToBufferCopy;

    /// @brief Queries view formats for a copy between two images
    ///
    /// A copy between a depth and a color image needs a color format with the same bits as the
    /// depth format. Block-compressed images are copied one block per pixel.
    /// @param dstFormat Destination image format
    /// @param dstAspect Destination aspect mask
    /// @param srcFormat Source image format
    /// @param srcAspect Source aspect mask
    /// @returns Formats of the image views. Undefined if the copy is not supported.
    [[nodiscard]] static auto getCopyImageFormats(VkFormat           dstFormat,
                                                  VkImageAspectFlags dstAspect,
                                                  VkFormat           srcFormat,
                                                  VkImageAspectFlags srcAspect) noexcept
      -> SwvkMetaCopyFormats;

  private:
    template <typename Meta>
    using PipelineMap = dakt::unordered_map<typename Meta::Key, Meta, SwvkHash, SwvkEq>;

    SwvkDevice*                                   m_device = nullptr;

    Mutex                                         m_mutex;
    PipelineMap<SwvkMetaImageCopy>                m_image_copy_pipelines;
    PipelineMap<SwvkMetaInputAttachmentImageCopy> m_input_attachment_copy_pipelines;
    PipelineMap<SwvkMetaBufferToImageCopy>        m_buffer_to_image_copy_pipelines;
    PipelineMap<SwvkMetaImageToBufferCopy>        m_image_to_buffer_copy_pipelines;

    [[nodiscard]] auto createPipeline(const SwvkMetaImageCopy::Key& key) const -> SwvkMetaImageCopy;

    [[nodiscard]] auto createPipeline(const SwvkMetaInputAttachmentImageCopy::Key& key) const
      -> SwvkMetaInputAttachmentImageCopy;

    [[nodiscard]] auto createPipeline(const SwvkMetaBufferToImageCopy::Key& key) const
      -> SwvkMetaBufferToImageCopy;

    [[nodiscard]] auto createPipeline(const SwvkMetaImageToBufferCopy::Key& key) const
      -> SwvkMetaImageToBufferCopy;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_META_COPY_HXX
