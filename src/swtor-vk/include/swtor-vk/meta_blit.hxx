/// @file meta_blit.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Graphics pipelines that scale, convert and resolve images
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_META_BLIT_HXX
#define SWVK_SWTOR_VK_META_BLIT_HXX

#include <core/config>

#include <unordered_map>

#include <swtor-vk/hash.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Resolve mode for multisampled blits
enum class SwvkMetaBlitResolveMode : uint8t {
  kFilterNearest  = 0U, ///< Takes the closest sample
  kFilterLinear   = 1U, ///< Interpolates between the closest samples
  kResolveAverage = 2U, ///< Average of the samples of a pixel, for blits that do not scale
};

/// @brief Meta blit pipeline
///
/// Used for all sorts of different 2D operations that cannot be modeled as regular copies,
/// resolves or Vulkan blits. A very common use case includes blits involving multisampled images.
/// The only binding is the sampled image view, for the vertex and fragment stages.
struct SwvkMetaBlit {
    /// @brief Shader arguments for blit pipeline
    struct Args {
        /// Source coordinates, in pixels, of the top-left and bottom-right corner of the viewport
        VkOffset3D srcCoord0 = {};
        VkOffset3D srcCoord1 = {};
        /// Index of the sampler in the sampler heap
        uint32t sampler      = 0U;
        /// Source and destination layer of the draw. Ignored for 3D views, where there is one
        /// instance per layer.
        uint32t layerIndex   = 0U;
        uint32t layerCount   = 0U;
    };

    /// @brief Look-up info for blit pipeline
    struct Key {
        VkImageViewType       srcViewType        = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        VkFormat              dstFormat          = VK_FORMAT_UNDEFINED;
        VkSampleCountFlagBits dstSamples         = VK_SAMPLE_COUNT_1_BIT;
        VkSampleCountFlagBits srcSamples         = VK_SAMPLE_COUNT_1_BIT;
        /// Only affects the pipeline if the source is multisampled
        SwvkMetaBlitResolveMode      resolveMode = SwvkMetaBlitResolveMode::kFilterNearest;

        [[nodiscard]] constexpr auto eq(const Key& other) const noexcept -> bool {
          return srcViewType
                 == other.srcViewType
                 && dstFormat
                 == other.dstFormat
                 && dstSamples
                 == other.dstSamples
                 && srcSamples
                 == other.srcSamples
                 && resolveMode
                 == other.resolveMode;
        }

        [[nodiscard]] constexpr auto hash() const noexcept -> usize {
          SwvkHashState state;
          state.add(static_cast<uint32t>(srcViewType));
          state.add(static_cast<uint32t>(dstFormat));
          state.add(static_cast<uint32t>(dstSamples));
          state.add(static_cast<uint32t>(srcSamples));
          state.add(static_cast<uint32t>(resolveMode));
          return state.value();
        }
    };

    const SwvkPipelineLayout* layout   = nullptr;
    VkPipeline                pipeline = VK_NULL_HANDLE;
};

/// @brief Blitter objects
///
/// Stores the pipelines that are used for blits, and for mip map generation where the compute
/// shader cannot be used. There is one pipeline per image format.
class SwvkMetaBlitObjects {

  public:
    explicit SwvkMetaBlitObjects(SwvkDevice* device);

    ~SwvkMetaBlitObjects();

    SwvkMetaBlitObjects(const SwvkMetaBlitObjects&)                    = delete;
    SwvkMetaBlitObjects(SwvkMetaBlitObjects&&)                         = delete;
    auto operator=(const SwvkMetaBlitObjects&) -> SwvkMetaBlitObjects& = delete;
    auto operator=(SwvkMetaBlitObjects&&) -> SwvkMetaBlitObjects&      = delete;

    /// @brief Creates or retrieves a blit pipeline
    ///
    /// Thread-safe. The pipeline belongs to this object.
    /// @param key Pipeline properties
    /// @returns Pipeline and layout
    /// @throws SwvkError if the pipeline cannot be created
    [[nodiscard]] auto getPipeline(const SwvkMetaBlit::Key& key) -> SwvkMetaBlit;

  private:
    SwvkDevice*                                                            m_device = nullptr;

    Mutex                                                                  m_mutex;
    dakt::unordered_map<SwvkMetaBlit::Key, SwvkMetaBlit, SwvkHash, SwvkEq> m_pipelines;

    [[nodiscard]] auto createPipeline(const SwvkMetaBlit::Key& key) const -> SwvkMetaBlit;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_META_BLIT_HXX
