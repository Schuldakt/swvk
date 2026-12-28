/// @file util.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Helpers for Vulkan flags, subresources, structure chains and comparisons
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_VULKAN_UTIL_HXX
#define SWVK_VULKAN_UTIL_HXX

#include <core/config>

#include <array>
#include <bit>
#include <cstddef>
#include <iterator>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <log/log.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the log message)

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace vk {

inline constexpr VkAccessFlags kAccessReadMask =
  VK_ACCESS_INDIRECT_COMMAND_READ_BIT
  | VK_ACCESS_INDEX_READ_BIT
  | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT
  | VK_ACCESS_UNIFORM_READ_BIT
  | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT
  | VK_ACCESS_SHADER_READ_BIT
  | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
  | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
  | VK_ACCESS_TRANSFER_READ_BIT
  | VK_ACCESS_MEMORY_READ_BIT
  | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT;

inline constexpr VkAccessFlags kAccessWriteMask =
  VK_ACCESS_SHADER_WRITE_BIT
  | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
  | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
  | VK_ACCESS_TRANSFER_WRITE_BIT
  | VK_ACCESS_MEMORY_WRITE_BIT
  | VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT
  | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT;

inline constexpr VkAccessFlags kAccessDeviceMask = kAccessWriteMask | kAccessReadMask;

inline constexpr VkAccessFlags kAccessHostMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT;

inline constexpr VkAccessFlags kAccessGfxSideEffectMask =
  VK_ACCESS_SHADER_WRITE_BIT
  | VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT
  | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT;

inline constexpr VkPipelineStageFlags kStageDeviceMask =
  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
  | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT
  | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT
  | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
  | VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT
  | VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT
  | VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT
  | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
  | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
  | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
  | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
  | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
  | VK_PIPELINE_STAGE_TRANSFER_BIT
  | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT
  | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT
  | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
  | VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT;

/// @returns The range that covers one mip level of @p layers
[[nodiscard]] constexpr auto makeSubresourceRange(const VkImageSubresourceLayers& layers) noexcept
  -> VkImageSubresourceRange {
  return {
   .aspectMask     = layers.aspectMask,
   .baseMipLevel   = layers.mipLevel,
   .levelCount     = 1U,
   .baseArrayLayer = layers.baseArrayLayer,
   .layerCount     = layers.layerCount,
  };
}

/// @returns The range that covers the single subresource @p subres
[[nodiscard]] constexpr auto makeSubresourceRange(const VkImageSubresource& subres) noexcept
  -> VkImageSubresourceRange {
  return {
   .aspectMask     = subres.aspectMask,
   .baseMipLevel   = subres.mipLevel,
   .levelCount     = 1U,
   .baseArrayLayer = subres.arrayLayer,
   .layerCount     = 1U,
  };
}

[[nodiscard]] constexpr auto makeSubresourceLayers(const VkImageSubresource& subres) noexcept
  -> VkImageSubresourceLayers {
  return {
   .aspectMask     = subres.aspectMask,
   .mipLevel       = subres.mipLevel,
   .baseArrayLayer = subres.arrayLayer,
   .layerCount     = 1U,
  };
}

/// @returns All layers of mip level @p level of @p range, counted from its base level
[[nodiscard]] constexpr auto pickSubresourceLayers(const VkImageSubresourceRange& range,
                                                   uint32t                        level) noexcept
  -> VkImageSubresourceLayers {
  return {
   .aspectMask     = range.aspectMask,
   .mipLevel       = range.baseMipLevel + level,
   .baseArrayLayer = range.baseArrayLayer,
   .layerCount     = range.layerCount,
  };
}

/// @returns Layer @p layer of @p range, counted from its base layer
[[nodiscard]] constexpr auto pickSubresource(const VkImageSubresourceLayers& range,
                                             uint32t layer) noexcept -> VkImageSubresource {
  return {
   .aspectMask = range.aspectMask,
   .mipLevel   = range.mipLevel,
   .arrayLayer = range.baseArrayLayer + layer,
  };
}

/// @returns The subresource at @p level and @p layer of @p range, counted from its base
[[nodiscard]] constexpr auto pickSubresource(const VkImageSubresourceRange& range,
                                             uint32t                        level,
                                             uint32t layer) noexcept -> VkImageSubresource {
  return {
   .aspectMask = range.aspectMask,
   .mipLevel   = range.baseMipLevel + level,
   .arrayLayer = range.baseArrayLayer + layer,
  };
}

/// @returns Whether @p a and @p b share at least one mip level and array layer
[[nodiscard]] constexpr auto checkSubresourceRangeOverlap(const VkImageSubresourceRange& a,
                                                          const VkImageSubresourceRange& b) noexcept
  -> bool {
  return a.baseMipLevel
         < b.baseMipLevel
         + b.levelCount
         && a.baseMipLevel
         + a.levelCount
         > b.baseMipLevel
         && a.baseArrayLayer
         < b.baseArrayLayer
         + b.layerCount
         && a.baseArrayLayer
         + a.layerCount
         > b.baseArrayLayer;
}

/// @returns Whether @p a contains every mip level and array layer of @p b
[[nodiscard]] constexpr auto
checkSubresourceRangeSuperset(const VkImageSubresourceRange& a,
                              const VkImageSubresourceRange& b) noexcept -> bool {
  return a.baseMipLevel
         <= b.baseMipLevel
         && a.baseMipLevel
         + a.levelCount
         >= b.baseMipLevel
         + b.levelCount
         && a.baseArrayLayer
         <= b.baseArrayLayer
         && a.baseArrayLayer
         + a.layerCount
         >= b.baseArrayLayer
         + b.layerCount;
}

/// @returns The aspects of an image that can be written while it is in @p layout
[[nodiscard]] inline auto getWritableAspectsForLayout(VkImageLayout layout) -> VkImageAspectFlags {
  switch (layout) {
    case VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT:
    case VK_IMAGE_LAYOUT_GENERAL:
      return VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return VK_IMAGE_ASPECT_COLOR_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
      return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL:
      return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL:
      return VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL       : return 0U;
    default: Logger::error(str::format("Unhandled image layout ", layout)); return 0U;
  }
}

/// @returns The number of planes of a multi-planar aspect mask, 0 if it has no plane aspects
[[nodiscard]] constexpr auto getPlaneCount(VkImageAspectFlags aspects) noexcept -> uint32t {
  // Use a 16-bit integer as a lookup table. This works because plane aspects use consecutive bits
  // in the image aspect enum.
  constexpr uint32t kCounts    = 0xFFA5U;
  constexpr uint32t kCountMask = 0x3U;

  const uint32t     Shift      = (aspects / VK_IMAGE_ASPECT_PLANE_0_BIT) * 2U;
  return (kCounts >> Shift) & kCountMask;
}

/// @returns The index of a single plane aspect
[[nodiscard]] constexpr auto getPlaneIndex(VkImageAspectFlags aspect) noexcept -> uint32t {
  // Works for up to PLANE_2_BIT due to enum properties
  return aspect / VK_IMAGE_ASPECT_PLANE_1_BIT;
}

/// @returns The aspect of plane @p plane
[[nodiscard]] constexpr auto getPlaneAspect(uint32t plane) noexcept -> VkImageAspectFlagBits {
  return static_cast<VkImageAspectFlagBits>(uint32t{VK_IMAGE_ASPECT_PLANE_0_BIT} << plane);
}

/// @brief Takes the next aspect to process out of a mask
/// @param [in,out] mask Remaining aspects
/// @returns Color, depth and stencil together, or else the lowest plane aspect
constexpr auto getNextAspect(VkImageAspectFlags& mask) noexcept -> VkImageAspectFlags {
  constexpr VkImageAspectFlags kSinglePlaneAspects =
    VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

  if ((mask & kSinglePlaneAspects) != 0U) [[likely]] {
    // Depth-stencil isn't considered multi-planar
    return dakt::exchange(mask, 0U);
  }

  // Lowest set bit
  const VkImageAspectFlags Result  = mask & (~mask + 1U);
  mask                            &= ~Result;
  return Result;
}

/// @returns A non-dispatchable handle, which is a 64-bit value on every platform
[[nodiscard]] constexpr auto getObjectHandle(uint64t handle) noexcept -> uint64t {
  return handle;
}

/// @returns A dispatchable handle, which is a pointer, as a 64-bit value
template <typename T> [[nodiscard]] auto getObjectHandle(T* object) noexcept -> uint64t {
  return dakt::bit_cast<uintptrt>(object);
}

/// @returns Whether @p name is a non-empty string
[[nodiscard]] constexpr auto isValidDebugName(const char* name) noexcept -> bool {
  return name != nullptr && !dakt::string_view(name).empty();
}

/// @brief Queries sRGB and non-sRGB format pair
/// @param format Format to look up
/// @returns Pair of the corresponding non-sRGB and sRGB formats. If the format in question has
///          no sRGB equivalent, both are @c VK_FORMAT_UNDEFINED.
[[nodiscard]] constexpr auto getSrgbFormatPair(VkFormat format) noexcept
  -> dakt::pair<VkFormat, VkFormat> {
  constexpr auto kSrgbFormatMap = dakt::to_array<dakt::pair<VkFormat, VkFormat>>({
   {       VK_FORMAT_R8G8B8A8_UNORM,        VK_FORMAT_R8G8B8A8_SRGB},
   {       VK_FORMAT_B8G8R8A8_UNORM,        VK_FORMAT_B8G8R8A8_SRGB},
   {VK_FORMAT_A8B8G8R8_UNORM_PACK32, VK_FORMAT_A8B8G8R8_SRGB_PACK32},
  });

  for (const auto& formats : kSrgbFormatMap) {
    if (formats.first == format || formats.second == format) {
      return formats;
    }
  }

  return {VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
}

/// @brief Makes debug label
/// @param color Color, as RGB in the low 24 bits with implied opaque alpha. 0 gives a
///              transparent label.
/// @param text Label text
[[nodiscard]] constexpr auto makeLabel(uint32t color, const char* text) noexcept
  -> VkDebugUtilsLabelEXT {
  constexpr uint32t kChannelMask = 0xFFU;
  constexpr float   kChannelMax  = 255.0F;
  constexpr uint32t kRedShift    = 16U;
  constexpr uint32t kGreenShift  = 8U;

  const auto        Channel      = [color](uint32t shift) -> float {
    return static_cast<float>((color >> shift) & kChannelMask) / kChannelMax;
  };

  return {
   .sType      = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
   .pNext      = nullptr,
   .pLabelName = text,
   .color      = {Channel(kRedShift), Channel(kGreenShift), Channel(0U), color != 0U ? 1.0F : 0.0F},
  };
}

/// @brief Finds a structure in a @c pNext chain
/// @param pNext Head of the chain, may be @c nullptr
/// @param sType Type of the structure to find
/// @returns The first structure of that type, or @c nullptr
[[nodiscard]] inline auto scanChain(const void* pNext, VkStructureType sType) noexcept -> const
  void* {
  const auto* pChain = static_cast<const VkBaseInStructure*>(pNext);

  while (pChain != nullptr && pChain->sType != sType) {
    pChain = pChain->pNext;
  }

  return pChain;
}

/// @copydoc scanChain(const void*, VkStructureType)
[[nodiscard]] inline auto scanChain(void* pNext, VkStructureType sType) noexcept -> void* {
  auto* pChain = static_cast<VkBaseOutStructure*>(pNext);

  while (pChain != nullptr && pChain->sType != sType) {
    pChain = pChain->pNext;
  }

  return pChain;
}

/// @brief Calls @p fn for every structure of a @c pNext chain
template <typename Fn> void iterChain(const void* pNext, const Fn& fn) {
  const auto* pChain = static_cast<const VkBaseInStructure*>(pNext);

  while (pChain != nullptr) {
    fn(pChain);
    pChain = pChain->pNext;
  }
}

/// @brief Creates a Vulkan structure with every byte zero and its type set
/// @tparam T Structure type that starts with @c sType and @c pNext
template <typename T> [[nodiscard]] auto makeStruct(VkStructureType type) noexcept -> T {
  // Value-initialization would give enums without a zero enumerator an invalid value on paper;
  // zeroed storage is what Vulkan specifies for unused fields.
  auto result  = dakt::bit_cast<T>(dakt::array<dakt::byte, sizeof(T)>{});
  result.sType = type;
  return result;
}

/// @returns The text in a fixed-size character array, up to its first null character
template <dakt::ranges::contiguous_range Chars>
[[nodiscard]] constexpr auto fixedString(const Chars& chars) noexcept -> dakt::string_view {
  dakt::string_view text(dakt::ranges::data(chars), dakt::ranges::size(chars));

  if (const usize End = text.find('\0'); End != dakt::string_view::npos) {
    text.remove_suffix(text.size() - End);
  }

  return text;
}

/// @returns The name stored in @p properties
[[nodiscard]] constexpr auto extensionName(const VkExtensionProperties& properties) noexcept
  -> dakt::string_view {
  return fixedString(properties.extensionName);
}

/// @returns Extension properties with the given name and a version of 0
[[nodiscard]] inline auto makeExtension(dakt::string_view name) -> VkExtensionProperties {
  VkExtensionProperties result = {};
  str::strlcpy(dakt::span(result.extensionName), name);
  return result;
}

/// @brief Orders extension properties by name
struct SortExtension {
    [[nodiscard]] constexpr auto operator()(const VkExtensionProperties& a,
                                            const VkExtensionProperties& b) const -> bool {
      return extensionName(a) < extensionName(b);
    }
};

} // namespace vk

DAKTLIB_END_NAMESPACE_SWVK

// Comparisons for the Vulkan structures that are compared by value. They are declared in the
// global namespace, where the Vulkan types live, so that they are found from any namespace; the
// != forms are synthesized.

[[nodiscard]] constexpr auto operator==(const VkImageSubresourceRange& a,
                                        const VkImageSubresourceRange& b) noexcept -> bool {
  return a.aspectMask
         == b.aspectMask
         && a.baseMipLevel
         == b.baseMipLevel
         && a.levelCount
         == b.levelCount
         && a.baseArrayLayer
         == b.baseArrayLayer
         && a.layerCount
         == b.layerCount;
}

[[nodiscard]] constexpr auto operator==(const VkImageSubresourceLayers& a,
                                        const VkImageSubresourceLayers& b) noexcept -> bool {
  return a.aspectMask
         == b.aspectMask
         && a.mipLevel
         == b.mipLevel
         && a.baseArrayLayer
         == b.baseArrayLayer
         && a.layerCount
         == b.layerCount;
}

[[nodiscard]] constexpr auto operator==(VkExtent3D a, VkExtent3D b) noexcept -> bool {
  return a.width == b.width && a.height == b.height && a.depth == b.depth;
}

[[nodiscard]] constexpr auto operator==(VkExtent2D a, VkExtent2D b) noexcept -> bool {
  return a.width == b.width && a.height == b.height;
}

[[nodiscard]] constexpr auto operator==(VkOffset3D a, VkOffset3D b) noexcept -> bool {
  return a.x == b.x && a.y == b.y && a.z == b.z;
}

[[nodiscard]] constexpr auto operator==(VkOffset2D a, VkOffset2D b) noexcept -> bool {
  return a.x == b.x && a.y == b.y;
}

#endif // SWVK_VULKAN_UTIL_HXX
