/// @file format.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Properties of the Vulkan formats the backend works with
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_FORMAT_HXX
#define SWVK_SWTOR_VK_FORMAT_HXX

#include <core/config>
#include <core/flags>

#include <array>
#include <span>

#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

enum class SwvkFormatFlag : uint8t {
  kBlockCompressed = 1U << 0U, ///< Image format is block compressed
  kSampledUInt     = 1U << 1U, ///< Sampled type is an unsigned integer type
  kSampledSInt     = 1U << 2U, ///< Sampled type is a signed integer type
  kColorSpaceSrgb  = 1U << 3U, ///< Non-linear SRGB color format
  kMultiPlane      = 1U << 4U, ///< Multi-plane format
};

using SwvkFormatFlags = dakt::Flags<SwvkFormatFlag>;

/// @brief Format support info
struct SwvkFormatFeatures {
    VkFormatFeatureFlags2 optimal = 0U;
    VkFormatFeatureFlags2 linear  = 0U;
    VkFormatFeatureFlags2 buffer  = 0U;
};

/// @brief Format support limits for a given set of image usage flags
struct SwvkFormatLimits {
    VkExtent3D                   maxExtent        = {};
    uint32t                      maxMipLevels     = 0U;
    uint32t                      maxArrayLayers   = 0U;
    VkSampleCountFlags           sampleCounts     = 0U;
    VkDeviceSize                 maxResourceSize  = 0U;
    VkExternalMemoryFeatureFlags externalFeatures = 0U;
};

/// @brief Format query info
struct SwvkFormatQuery {
    VkFormat           format                  = VK_FORMAT_UNDEFINED;
    VkImageType        type                    = VK_IMAGE_TYPE_1D;
    VkImageTiling      tiling                  = VK_IMAGE_TILING_OPTIMAL;
    VkImageUsageFlags  usage                   = 0U;
    VkImageCreateFlags flags                   = 0U;
    /// Handle type to share the image with, 0 for none
    VkExternalMemoryHandleTypeFlags handleType = 0U;
};

/// @brief Planar format info
struct SwvkPlaneFormatInfo {
    /// Byte size of a pixel in the current plane
    VkDeviceSize elementSize = 0U;
    /// Number of image pixels covered by a single pixel in the current plane
    VkExtent2D blockSize     = {.width = 1U, .height = 1U};
};

/// @brief Format info structure
///
/// Provides some useful information about a Vulkan image format.
struct SwvkFormatInfo {
    /// Size of an element in this format. For compressed formats, this is the size of a block,
    /// in bytes.
    VkDeviceSize elementSize            = 0U;
    /// Available component mask
    VkColorComponentFlags componentMask = 0U;
    /// Available image aspect flags
    VkImageAspectFlags aspectMask       = 0U;
    /// Some other format info flags
    SwvkFormatFlags flags;
    /// Size, in pixels, of a compressed block. For non-block formats, all these values are 1.
    VkExtent3D blockSize                       = {.width = 1U, .height = 1U, .depth = 1U};
    /// Plane info for multi-planar formats
    dakt::array<SwvkPlaneFormatInfo, 3> planes = {};
};

/// @brief Number of formats defined in the lookup table
inline constexpr usize kFormatCount = 157U;

/// @brief Format lookup table. Formats up to @c VK_FORMAT_BC7_SRGB_BLOCK are at their own value.
extern const dakt::array<SwvkFormatInfo, kFormatCount> kFormatInfos;

/// @brief Looks up a format that is not one of the consecutive core formats
[[nodiscard]] auto lookupFormatInfoSlow(VkFormat format) noexcept -> const SwvkFormatInfo*;

/// @brief Queries image format info
/// @param format The format to query
/// @returns Format info, or @c nullptr if the format is not in the table
[[nodiscard]] inline auto lookupFormatInfo(VkFormat format) noexcept -> const SwvkFormatInfo* {
  if (format <= VK_FORMAT_BC7_SRGB_BLOCK) [[likely]] {
    return &dakt::span(kFormatInfos)[static_cast<uint32t>(format)];
  }

  return lookupFormatInfoSlow(format);
}

/// @brief Queries default resolve mode for format
///
/// Depth-stencil and integer formats use the first sample, all others average.
/// @param format Format info
[[nodiscard]] constexpr auto getDefaultResolveMode(const SwvkFormatInfo* format) noexcept
  -> VkResolveModeFlagBits {
  if ((format->aspectMask & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))
      != 0U
      || format->flags.any(SwvkFormatFlag::kSampledSInt, SwvkFormatFlag::kSampledUInt)) {
    return VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
  }

  return VK_RESOLVE_MODE_AVERAGE_BIT;
}

/// @copydoc getDefaultResolveMode(const SwvkFormatInfo*)
[[nodiscard]] inline auto getDefaultResolveMode(VkFormat format) noexcept -> VkResolveModeFlagBits {
  return getDefaultResolveMode(lookupFormatInfo(format));
}

/// @returns The non-sRGB format that corresponds to an sRGB format, or @p format itself
[[nodiscard]] auto getLinearFormat(VkFormat format) noexcept -> VkFormat;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_FORMAT_HXX
