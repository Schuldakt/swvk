/// @file util.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Helpers for image sizes, block-compressed data, component mappings and blending
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_UTIL_HXX
#define SWVK_SWTOR_VK_UTIL_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <span>
#include <string>

#include <swtor-vk/format.hxx>
#include <swtor-vk/limits.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace util {

/// @brief Debug label type
enum class SwvkDebugLabelType : uint8t {
  kExternal,               ///< App-provided scope
  kInternalRenderPass,     ///< Internal render pass markers
  kInternalBarrierControl, ///< Barrier control markers
};

/// @brief Debug label wrapper
///
/// Wraps a Vulkan debug label and owns the string.
class SwvkDebugLabel {

  public:
    SwvkDebugLabel(const VkDebugUtilsLabelEXT& label, SwvkDebugLabelType type)
        : m_text(label.pLabelName != nullptr ? label.pLabelName : "")
        , m_type(type) {
      dakt::ranges::copy(label.color, m_color.begin());
    }

    [[nodiscard]] auto type() const noexcept -> SwvkDebugLabelType { return m_type; }

    /// @returns The label. Its name points into this object.
    [[nodiscard]] auto get() const noexcept -> VkDebugUtilsLabelEXT {
      auto label = vk::makeStruct<VkDebugUtilsLabelEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT);
      label.pLabelName = m_text.c_str();
      dakt::ranges::copy(m_color, dakt::span(label.color).begin());
      return label;
    }

  private:
    dakt::string          m_text;
    dakt::array<float, 4> m_color = {};
    SwvkDebugLabelType    m_type;
};

/// @brief SPIR-V code and specialization constants of a built-in shader stage
struct SwvkBuiltInShaderStage {
    SwvkBuiltInShaderStage() = default;

    explicit SwvkBuiltInShaderStage(dakt::span<const uint32t>   dwords,
                                    const VkSpecializationInfo* specialization = nullptr) noexcept
        : code(dwords)
        , spec(specialization) {}

    /// @returns Size of the code in bytes
    [[nodiscard]] auto          size() const noexcept -> usize { return code.size_bytes(); }

    dakt::span<const uint32t>   code;
    const VkSpecializationInfo* spec = nullptr;
};

/// @brief Pipeline state of a built-in graphics pipeline
struct SwvkBuiltInGraphicsState {
    SwvkBuiltInShaderStage                        vs;
    SwvkBuiltInShaderStage                        gs;
    SwvkBuiltInShaderStage                        fs;

    dakt::array<VkFormat, kMaxNumRenderTargets>   colorFormats = {};
    VkFormat                                      depthFormat  = VK_FORMAT_UNDEFINED;

    VkSampleCountFlagBits                         sampleCount  = VK_SAMPLE_COUNT_1_BIT;

    const VkPipelineVertexInputStateCreateInfo*   viState      = nullptr;
    const VkPipelineInputAssemblyStateCreateInfo* iaState      = nullptr;
    const VkPipelineRasterizationStateCreateInfo* rsState      = nullptr;
    const VkPipelineDepthStencilStateCreateInfo*  dsState      = nullptr;
    const VkPipelineColorBlendAttachmentState*    cbAttachment = nullptr;

    dakt::span<const VkDynamicState>              dynamicStates;
};

namespace detail {

// The shader stage bits of the graphics stages line up with their pipeline stage bits when
// shifted by this much; the compute stage needs a different shift.
constexpr uint32t            kGraphicsStageShift = 3U;
constexpr uint32t            kComputeStageShift  = 6U;

constexpr VkImageAspectFlags kSinglePlaneAspects =
  VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

} // namespace detail

/// @brief Gets pipeline stage flags for shader stages
/// @param shaderStages Shader stage flags
/// @returns Corresponding pipeline stage flags
[[nodiscard]] constexpr auto pipelineStages(VkShaderStageFlags shaderStages) noexcept
  -> VkPipelineStageFlags {
  return ((shaderStages & VK_SHADER_STAGE_ALL_GRAPHICS) << detail::kGraphicsStageShift)
         | ((shaderStages & VK_SHADER_STAGE_COMPUTE_BIT) << detail::kComputeStageShift);
}

/// @brief Gets shader stage flags for pipeline stages
/// @param pipelineStages Pipeline stage flags
/// @returns Corresponding shader stage flags
[[nodiscard]] constexpr auto shaderStages(VkPipelineStageFlags pipelineStages) noexcept
  -> VkShaderStageFlags {
  return ((pipelineStages >> detail::kGraphicsStageShift) & VK_SHADER_STAGE_ALL_GRAPHICS)
         | ((pipelineStages >> detail::kComputeStageShift) & VK_SHADER_STAGE_COMPUTE_BIT);
}

/// @brief Computes number of mip levels for an image
/// @param imageSize Size of the image
/// @returns Number of mipmap layers
[[nodiscard]] constexpr auto computeMipLevelCount(VkExtent3D imageSize) noexcept -> uint32t {
  // One level per halving of the largest dimension
  return static_cast<uint32t>(
    dakt::bit_width(dakt::max({imageSize.width, imageSize.height, imageSize.depth})));
}

/// @brief Writes tightly packed image data to a buffer
/// @param dst Destination buffer, tightly packed
/// @param src Pointer to source data
/// @param blockCount Number of blocks to copy
/// @param blockSize Number of bytes per block
/// @param pitchPerRow Number of bytes between rows in the source
/// @param pitchPerLayer Number of bytes between layers in the source
void packImageData(dakt::span<dakt::byte>       dst,
                   dakt::span<const dakt::byte> src,
                   VkExtent3D                   blockCount,
                   VkDeviceSize                 blockSize,
                   VkDeviceSize                 pitchPerRow,
                   VkDeviceSize                 pitchPerLayer);

/// @brief Repacks image data to a buffer
///
/// Note that passing destination pitches of 0 means that the data is tightly packed, while a
/// source pitch of 0 will not show this behaviour in order to match client API behaviour.
/// @param dst Destination buffer
/// @param src Source data
/// @param srcRowPitch Source row pitch
/// @param srcSlicePitch Source slice pitch
/// @param dstRowPitchIn Row pitch of the destination, 0 for tightly packed
/// @param dstSlicePitchIn Slice pitch of the destination, 0 for tightly packed
/// @param imageType Image type (2D, 3D etc)
/// @param imageExtent Image extent, in pixels
/// @param imageLayers Image layer count
/// @param formatInfo Image format info
/// @param aspectMask Image aspects to pack
void packImageData(dakt::span<dakt::byte>       dst,
                   dakt::span<const dakt::byte> src,
                   VkDeviceSize                 srcRowPitch,
                   VkDeviceSize                 srcSlicePitch,
                   VkDeviceSize                 dstRowPitchIn,
                   VkDeviceSize                 dstSlicePitchIn,
                   VkImageType                  imageType,
                   VkExtent3D                   imageExtent,
                   uint32t                      imageLayers,
                   const SwvkFormatInfo*        formatInfo,
                   VkImageAspectFlags           aspectMask);

/// @brief Computes minimum extent
/// @returns Component-wise minimum
[[nodiscard]] constexpr auto minExtent3D(VkExtent3D a, VkExtent3D b) noexcept -> VkExtent3D {
  return {
   .width  = dakt::min(a.width, b.width),
   .height = dakt::min(a.height, b.height),
   .depth  = dakt::min(a.depth, b.depth),
  };
}

/// @brief Checks whether an offset is block-aligned
///
/// An offset is considered block-aligned if it is a multiple of the block size. Only
/// non-negative offset values are valid.
[[nodiscard]] constexpr auto isBlockAligned(VkOffset3D offset, VkExtent3D blockSize) noexcept
  -> bool {
  return (static_cast<uint32t>(offset.x) % blockSize.width == 0U)
         && (static_cast<uint32t>(offset.y) % blockSize.height == 0U)
         && (static_cast<uint32t>(offset.z) % blockSize.depth == 0U);
}

/// @brief Checks whether an extent is block-aligned
///
/// A block-aligned extent can be used for image copy operations that involve block-compressed
/// images. These extents must be a multiple of the block size, or reach the edge of the image.
/// @param offset The start offset
/// @param extent The extent to check
/// @param blockSize Compressed block size
/// @param imageSize Image size
[[nodiscard]] constexpr auto isBlockAligned(VkOffset3D offset,
                                            VkExtent3D extent,
                                            VkExtent3D blockSize,
                                            VkExtent3D imageSize) noexcept -> bool {
  return ((extent.width % blockSize.width == 0U)
          || (static_cast<uint32t>(offset.x) + extent.width == imageSize.width))
         && ((extent.height % blockSize.height == 0U)
             || (static_cast<uint32t>(offset.y) + extent.height == imageSize.height))
         && ((extent.depth % blockSize.depth == 0U)
             || (static_cast<uint32t>(offset.z) + extent.depth == imageSize.depth))
         && isBlockAligned(offset, blockSize);
}

/// @brief Computes mip level extent
/// @param size Base mip level extent
/// @param level mip level to compute
/// @returns Extent of the given mip level
[[nodiscard]] constexpr auto computeMipLevelExtent(VkExtent3D size, uint32t level) noexcept
  -> VkExtent3D {
  size.width  = dakt::max(1U, size.width >> level);
  size.height = dakt::max(1U, size.height >> level);
  size.depth  = dakt::max(1U, size.depth >> level);
  return size;
}

/// @brief Computes mip level offset
/// @param offset Offset in the base mip level
/// @param level mip level to compute
[[nodiscard]] constexpr auto computeMipLevelOffset(VkOffset3D offset, uint32t level) noexcept
  -> VkOffset3D {
  offset.x = offset.x >> level;
  offset.y = offset.y >> level;
  offset.z = offset.z >> level;
  return offset;
}

/// @brief Computes mip level extent of one aspect
/// @param size Base mip level extent
/// @param level mip level to compute
/// @param format Image format
/// @param aspect Image aspect to consider. Planes of multi-planar formats may be smaller.
[[nodiscard]] inline auto computeMipLevelExtent(VkExtent3D         size,
                                                uint32t            level,
                                                VkFormat           format,
                                                VkImageAspectFlags aspect) noexcept -> VkExtent3D {
  if ((aspect & detail::kSinglePlaneAspects) == 0U) [[unlikely]] {
    const SwvkPlaneFormatInfo& plane =
      dakt::span(lookupFormatInfo(format)->planes)[vk::getPlaneIndex(aspect)];
    size.width  /= plane.blockSize.width;
    size.height /= plane.blockSize.height;
  }

  return computeMipLevelExtent(size, level);
}

/// @brief Computes block offset for compressed images
///
/// Convenience function to compute the block position within a compressed image based on the
/// block size.
[[nodiscard]] constexpr auto computeBlockOffset(VkOffset3D offset, VkExtent3D blockSize) noexcept
  -> VkOffset3D {
  return {
   .x = offset.x / dakt::bit_cast<int32t>(blockSize.width),
   .y = offset.y / dakt::bit_cast<int32t>(blockSize.height),
   .z = offset.z / dakt::bit_cast<int32t>(blockSize.depth),
  };
}

/// @brief Computes block count for compressed images
///
/// Convenience function to compute the size, in blocks, of compressed images subresources.
[[nodiscard]] constexpr auto computeBlockCount(VkExtent3D extent, VkExtent3D blockSize) noexcept
  -> VkExtent3D {
  return {
   .width  = (extent.width + blockSize.width - 1U) / blockSize.width,
   .height = (extent.height + blockSize.height - 1U) / blockSize.height,
   .depth  = (extent.depth + blockSize.depth - 1U) / blockSize.depth,
  };
}

/// @brief Computes block count for compressed images
///
/// Given an aligned offset, this computes the number of blocks covered by the extent.
[[nodiscard]] constexpr auto computeMaxBlockCount(VkOffset3D offset,
                                                  VkExtent3D extent,
                                                  VkExtent3D blockSize) noexcept -> VkExtent3D {
  return {
   .width =
     (extent.width + blockSize.width - static_cast<uint32t>(offset.x) - 1U) / blockSize.width,
   .height =
     (extent.height + blockSize.height - static_cast<uint32t>(offset.y) - 1U) / blockSize.height,
   .depth =
     (extent.depth + blockSize.depth - static_cast<uint32t>(offset.z) - 1U) / blockSize.depth,
  };
}

/// @brief Snaps block-aligned image extent to image edges
///
/// Fixes up an image extent that is aligned to a compressed block so that it no longer exceeds
/// the given image size.
[[nodiscard]] constexpr auto
snapExtent3D(VkOffset3D offset, VkExtent3D extent, VkExtent3D imageExtent) noexcept -> VkExtent3D {
  return {
   .width  = dakt::min(extent.width, imageExtent.width - static_cast<uint32t>(offset.x)),
   .height = dakt::min(extent.height, imageExtent.height - static_cast<uint32t>(offset.y)),
   .depth  = dakt::min(extent.depth, imageExtent.depth - static_cast<uint32t>(offset.z)),
  };
}

/// @brief Computes block extent for compressed images
/// @param blockCount The number of blocks
/// @param blockSize Size of a pixel block
/// @returns Extent, in pixels
[[nodiscard]] constexpr auto computeBlockExtent(VkExtent3D blockCount,
                                                VkExtent3D blockSize) noexcept -> VkExtent3D {
  return {
   .width  = blockCount.width * blockSize.width,
   .height = blockCount.height * blockSize.height,
   .depth  = blockCount.depth * blockSize.depth,
  };
}

/// @brief Computes number of pixels or blocks of an image
[[nodiscard]] constexpr auto flattenImageExtent(VkExtent3D extent) noexcept -> uint32t {
  return extent.width * extent.height * extent.depth;
}

/// @brief Checks whether the depth aspect is read-only in a layout
[[nodiscard]] constexpr auto isDepthReadOnlyLayout(VkImageLayout layout) noexcept -> bool {
  return layout
         == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
         || layout
         == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL;
}

/// @brief Computes image data size, in bytes
///
/// Convenience method that can be used to compute the number of bytes required to store image
/// data in a given format.
[[nodiscard]] auto computeImageDataSize(VkFormat format, VkExtent3D extent) noexcept
  -> VkDeviceSize;

/// @copybrief computeImageDataSize(VkFormat, VkExtent3D)
/// @param aspects Aspect mask. Has to be a subset of the aspects of the format.
[[nodiscard]] auto computeImageDataSize(VkFormat           format,
                                        VkExtent3D         extent,
                                        VkImageAspectFlags aspects) noexcept -> VkDeviceSize;

/// @brief Applies a component mapping to a component mask
///
/// For each component, the component specified in the mapping is used to look up the flag of
/// the original component mask. If the component mapping is zero or one, the corresponding mask
/// bit will be set to zero.
[[nodiscard]] auto remapComponentMask(VkColorComponentFlags mask,
                                      VkComponentMapping mapping) noexcept -> VkColorComponentFlags;

/// @brief Inverts a component mapping
///
/// Transforms a component mapping so that components can be mapped back to their original
/// location. Requires that each component is used only once. For example, when given a mapping
/// of (0,0,0,R), this function will return the mapping (A,0,0,0).
[[nodiscard]] auto invertComponentMapping(VkComponentMapping mapping) noexcept
  -> VkComponentMapping;

/// @brief Resolves source component mapping
///
/// Returns the source component mapping after rearranging the destination mapping to be the
/// identity mapping.
[[nodiscard]] auto resolveSrcComponentMapping(VkComponentMapping dstMapping,
                                              VkComponentMapping srcMapping) noexcept
  -> VkComponentMapping;

/// @brief Remaps alpha blend factor to a color one
///
/// Needed when rendering to alpha-only formats that are emulated with a single-channel format.
[[nodiscard]] auto remapAlphaToColorBlendFactor(VkBlendFactor factor) noexcept -> VkBlendFactor;

/// @brief Tests whether a component swizzle is an identity mapping
[[nodiscard]] auto isIdentityMapping(VkComponentMapping mapping) noexcept -> bool;

/// @brief Computes component index for a component swizzle
/// @param component The component swizzle
/// @param identity Value for SWIZZLE_IDENTITY, and for zero and one
[[nodiscard]] auto getComponentIndex(VkComponentSwizzle component, uint32t identity) noexcept
  -> uint32t;

/// @brief Applies a component mapping to a clear color
[[nodiscard]] auto swizzleClearColor(VkClearColorValue color, VkComponentMapping mapping) noexcept
  -> VkClearColorValue;

/// @brief Tests whether a blend factor uses the blend constants
[[nodiscard]] auto isBlendConstantBlendFactor(VkBlendFactor factor) noexcept -> bool;

/// @brief Tests whether a blend factor uses dual-source blending
[[nodiscard]] auto isDualSourceBlendFactor(VkBlendFactor factor) noexcept -> bool;

/// @brief Sets up sample locations
/// @param sampleCount Sample count
/// @param center Whether to use center sample locations for everything
/// @returns Sample locations for the given sample count. They point at static data.
[[nodiscard]] auto setupSampleLocations(VkSampleCountFlagBits sampleCount, VkBool32 center) noexcept
  -> VkSampleLocationsInfoEXT;

/// @brief Computes fixed-point value of an unsigned normalized float
[[nodiscard]] constexpr auto computeUnorm(float f, uint32t bits) noexcept -> uint32t {
  constexpr float kHalf = 0.5F;

  f                     = dakt::clamp(f, 0.0F, 1.0F);
  return static_cast<uint32t>((f * static_cast<float>((1U << bits) - 1U)) + kHalf);
}

/// @brief Computes fixed-point value of a signed normalized float
/// @returns The two's complement value, sign-extended to 32 bits
[[nodiscard]] constexpr auto computeSnorm(float f, uint32t bits) noexcept -> uint32t {
  constexpr float kHalf = 0.5F;

  f                     = dakt::clamp(f, -1.0F, 1.0F);
  return static_cast<uint32t>(static_cast<int32t>((f * static_cast<float>((1U << (bits - 1U)) - 1U))
                                                  + (f < 0.0F ? -kHalf : kHalf)));
}

/// @brief Encodes a color as the block that makes a block-compressed image that color
/// @param format Block-compressed format
/// @param color Color to encode
/// @returns The data of one block in the first words. Other formats return @p color unchanged.
[[nodiscard]] auto encodeClearBlockValue(VkFormat format, const VkClearColorValue& color) noexcept
  -> VkClearColorValue;

} // namespace util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_UTIL_HXX
