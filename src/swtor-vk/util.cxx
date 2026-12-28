/// @file util.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Helpers for image sizes, block-compressed data, component mappings and blending
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <span>

#include <swtor-vk/format.hxx>
#include <swtor-vk/util.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace util {

namespace {

/// @brief Copies @p size bytes between two buffers
void copyBytes(dakt::span<dakt::byte>       dst,
               VkDeviceSize                 dstOffset,
               dakt::span<const dakt::byte> src,
               VkDeviceSize                 srcOffset,
               VkDeviceSize                 size) {
  dakt::memcpy(dst.subspan(dstOffset, size).data(), src.subspan(srcOffset, size).data(), size);
}

/// @brief Copies rows that are stored at different distances in the two buffers
void copyRows(dakt::span<dakt::byte>       dst,
              VkDeviceSize                 dstRowPitch,
              dakt::span<const dakt::byte> src,
              VkDeviceSize                 srcRowPitch,
              VkDeviceSize                 rowCount,
              VkDeviceSize                 bytesPerRow) {
  for (VkDeviceSize row = 0U; row < rowCount; row++) {
    copyBytes(dst, row * dstRowPitch, src, row * srcRowPitch, bytesPerRow);
  }
}

/// @brief Size and layout of one aspect of an image
struct PlaneLayout {
    VkExtent3D   blockCount    = {};
    VkDeviceSize bytesPerRow   = 0U;
    VkDeviceSize bytesPerSlice = 0U;
    VkDeviceSize bytesTotal    = 0U;
};

auto computePlaneLayout(const SwvkFormatInfo& formatInfo,
                        VkExtent3D            extent,
                        VkImageAspectFlags    aspect) noexcept -> PlaneLayout {
  VkDeviceSize elementSize = formatInfo.elementSize;

  if (formatInfo.flags.test(SwvkFormatFlag::kMultiPlane)) {
    const SwvkPlaneFormatInfo& plane  = dakt::span(formatInfo.planes)[vk::getPlaneIndex(aspect)];
    extent.width                     /= plane.blockSize.width;
    extent.height                    /= plane.blockSize.height;
    elementSize                       = plane.elementSize;
  }

  PlaneLayout result;
  result.blockCount    = computeBlockCount(extent, formatInfo.blockSize);
  result.bytesPerRow   = result.blockCount.width * elementSize;
  result.bytesPerSlice = result.blockCount.height * result.bytesPerRow;
  result.bytesTotal    = result.blockCount.depth * result.bytesPerSlice;
  return result;
}

/// @brief How far one slice of an image advances the source and destination data
struct SliceSteps {
    VkDeviceSize src = 0U;
    VkDeviceSize dst = 0U;
};

auto computeSliceSteps(VkImageType  imageType,
                       VkExtent3D   blockCount,
                       VkDeviceSize srcRowPitch,
                       VkDeviceSize srcSlicePitch,
                       VkDeviceSize dstRowPitch,
                       VkDeviceSize dstSlicePitch) noexcept -> SliceSteps {
  switch (imageType) {
    case VK_IMAGE_TYPE_1D: return {.src = srcRowPitch, .dst = dstRowPitch};

    case VK_IMAGE_TYPE_2D:
      return {.src = blockCount.height * srcRowPitch, .dst = blockCount.height * dstRowPitch};

    case VK_IMAGE_TYPE_3D: return {.src = srcSlicePitch, .dst = dstSlicePitch};

    default              : return {};
  }
}

auto remapComponentFlag(VkColorComponentFlags    mask,
                        VkComponentSwizzle       swizzle,
                        VkColorComponentFlagBits identity) noexcept -> VkColorComponentFlags {
  VkColorComponentFlags bit = 0U;

  switch (swizzle) {
    case VK_COMPONENT_SWIZZLE_IDENTITY: bit = identity; break;
    case VK_COMPONENT_SWIZZLE_R       : bit = VK_COLOR_COMPONENT_R_BIT; break;
    case VK_COMPONENT_SWIZZLE_G       : bit = VK_COLOR_COMPONENT_G_BIT; break;
    case VK_COMPONENT_SWIZZLE_B       : bit = VK_COLOR_COMPONENT_B_BIT; break;
    case VK_COMPONENT_SWIZZLE_A       : bit = VK_COLOR_COMPONENT_A_BIT; break;
    default                           : break; // SWIZZLE_ZERO, SWIZZLE_ONE
  }

  return (mask & bit) != 0U ? static_cast<VkColorComponentFlags>(identity) : 0U;
}

auto findComponentSwizzle(VkComponentSwizzle swizzle,
                          VkComponentSwizzle identity,
                          VkComponentMapping mapping) noexcept -> VkComponentSwizzle {
  if (identity == VK_COMPONENT_SWIZZLE_IDENTITY) {
    return VK_COMPONENT_SWIZZLE_IDENTITY;
  }

  if (mapping.r == swizzle) {
    return VK_COMPONENT_SWIZZLE_R;
  }

  if (mapping.g == swizzle) {
    return VK_COMPONENT_SWIZZLE_G;
  }

  if (mapping.b == swizzle) {
    return VK_COMPONENT_SWIZZLE_B;
  }

  if (mapping.a == swizzle) {
    return VK_COMPONENT_SWIZZLE_A;
  }

  return VK_COMPONENT_SWIZZLE_ZERO;
}

constexpr auto normalizeComponentMapping(VkComponentMapping mapping) noexcept
  -> VkComponentMapping {
  constexpr auto kNormalize = [](VkComponentSwizzle swizzle,
                                 VkComponentSwizzle component) noexcept -> VkComponentSwizzle {
    return swizzle == VK_COMPONENT_SWIZZLE_IDENTITY ? component : swizzle;
  };

  return {
   .r = kNormalize(mapping.r, VK_COMPONENT_SWIZZLE_R),
   .g = kNormalize(mapping.g, VK_COMPONENT_SWIZZLE_G),
   .b = kNormalize(mapping.b, VK_COMPONENT_SWIZZLE_B),
   .a = kNormalize(mapping.a, VK_COMPONENT_SWIZZLE_A),
  };
}

auto resolveComponentSwizzle(VkComponentSwizzle swizzle,
                             VkComponentMapping dstMapping,
                             VkComponentMapping srcMapping) noexcept -> VkComponentSwizzle {
  // The last destination component that reads the swizzle wins
  if (dstMapping.a == swizzle) {
    return srcMapping.a;
  }

  if (dstMapping.b == swizzle) {
    return srcMapping.b;
  }

  if (dstMapping.g == swizzle) {
    return srcMapping.g;
  }

  if (dstMapping.r == swizzle) {
    return srcMapping.r;
  }

  return VK_COMPONENT_SWIZZLE_IDENTITY;
}

/// @returns The 5:6:5 color that BC1 to BC3 store as the first endpoint of a block
auto encodeColor565(const dakt::array<float, 4>& color) noexcept -> uint32t {
  constexpr uint32t kRedBlueBits = 5U;
  constexpr uint32t kGreenBits   = 6U;
  constexpr uint32t kGreenShift  = 5U;
  constexpr uint32t kRedShift    = 11U;

  return computeUnorm(color[2], kRedBlueBits)
         | (computeUnorm(color[1], kGreenBits) << kGreenShift)
         | (computeUnorm(color[0], kRedBlueBits) << kRedShift);
}

} // namespace

void packImageData(dakt::span<dakt::byte>       dst,
                   dakt::span<const dakt::byte> src,
                   VkExtent3D                   blockCount,
                   VkDeviceSize                 blockSize,
                   VkDeviceSize                 pitchPerRow,
                   VkDeviceSize                 pitchPerLayer) {
  const VkDeviceSize BytesPerRow   = blockCount.width * blockSize;
  const VkDeviceSize BytesPerLayer = blockCount.height * BytesPerRow;
  const VkDeviceSize BytesTotal    = blockCount.depth * BytesPerLayer;

  const bool bDirectCopy = ((BytesPerRow == pitchPerRow) || (blockCount.height == 1U))
                           && ((BytesPerLayer == pitchPerLayer) || (blockCount.depth == 1U));

  if (bDirectCopy) {
    copyBytes(dst, 0U, src, 0U, BytesTotal);
    return;
  }

  for (VkDeviceSize i = 0U; i < blockCount.depth; i++) {
    copyRows(dst.subspan(i * BytesPerLayer),
             BytesPerRow,
             src.subspan(i * pitchPerLayer),
             pitchPerRow,
             blockCount.height,
             BytesPerRow);
  }
}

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
                   VkImageAspectFlags           aspectMask) {
  VkDeviceSize srcOffset = 0U;
  VkDeviceSize dstOffset = 0U;

  for (uint32t k = 0U; k < imageLayers; k++) {
    for (VkImageAspectFlags aspects = aspectMask; aspects != 0U;) {
      const VkImageAspectFlags Aspect = vk::getNextAspect(aspects);
      const PlaneLayout        Layout = computePlaneLayout(*formatInfo, imageExtent, Aspect);
      const VkExtent3D&        blocks = Layout.blockCount;

      const VkDeviceSize DstRowPitch  = dstRowPitchIn != 0U ? dstRowPitchIn : Layout.bytesPerRow;
      const VkDeviceSize DstSlicePitch =
        dstSlicePitchIn != 0U ? dstSlicePitchIn : Layout.bytesPerSlice;

      const SliceSteps Steps = computeSliceSteps(
        imageType, blocks, srcRowPitch, srcSlicePitch, DstRowPitch, DstSlicePitch);

      const bool bDirectCopy =
        ((Layout.bytesPerRow == srcRowPitch && Layout.bytesPerRow == DstRowPitch)
         || (blocks.height == 1U))
        && ((Layout.bytesPerSlice == srcSlicePitch && Layout.bytesPerSlice == DstSlicePitch)
            || (blocks.depth == 1U));

      if (bDirectCopy) {
        copyBytes(dst, dstOffset, src, srcOffset, Layout.bytesTotal);

        // One slice for 1D and 2D images, all slices of a 3D image
        const VkDeviceSize Slices  = imageType == VK_IMAGE_TYPE_3D ? blocks.depth : 1U;
        srcOffset                 += Slices * Steps.src;
        dstOffset                 += Slices * Steps.dst;
        continue;
      }

      for (uint32t i = 0U; i < blocks.depth; i++) {
        copyRows(dst.subspan(dstOffset),
                 DstRowPitch,
                 src.subspan(srcOffset),
                 srcRowPitch,
                 blocks.height,
                 Layout.bytesPerRow);

        srcOffset += Steps.src;
        dstOffset += Steps.dst;
      }
    }
  }
}

auto computeImageDataSize(VkFormat format, VkExtent3D extent) noexcept -> VkDeviceSize {
  return computeImageDataSize(format, extent, lookupFormatInfo(format)->aspectMask);
}

auto computeImageDataSize(VkFormat format, VkExtent3D extent, VkImageAspectFlags aspects) noexcept
  -> VkDeviceSize {
  const SwvkFormatInfo* pFormatInfo = lookupFormatInfo(format);

  VkDeviceSize          size        = 0U;

  while (aspects != 0U) {
    size += computePlaneLayout(*pFormatInfo, extent, vk::getNextAspect(aspects)).bytesTotal;
  }

  return size;
}

auto remapComponentMask(VkColorComponentFlags mask, VkComponentMapping mapping) noexcept
  -> VkColorComponentFlags {
  return remapComponentFlag(mask, mapping.r, VK_COLOR_COMPONENT_R_BIT)
         | remapComponentFlag(mask, mapping.g, VK_COLOR_COMPONENT_G_BIT)
         | remapComponentFlag(mask, mapping.b, VK_COLOR_COMPONENT_B_BIT)
         | remapComponentFlag(mask, mapping.a, VK_COLOR_COMPONENT_A_BIT);
}

auto invertComponentMapping(VkComponentMapping mapping) noexcept -> VkComponentMapping {
  return {
   .r = findComponentSwizzle(VK_COMPONENT_SWIZZLE_R, mapping.r, mapping),
   .g = findComponentSwizzle(VK_COMPONENT_SWIZZLE_G, mapping.g, mapping),
   .b = findComponentSwizzle(VK_COMPONENT_SWIZZLE_B, mapping.b, mapping),
   .a = findComponentSwizzle(VK_COMPONENT_SWIZZLE_A, mapping.a, mapping),
  };
}

auto resolveSrcComponentMapping(VkComponentMapping dstMapping,
                                VkComponentMapping srcMapping) noexcept -> VkComponentMapping {
  dstMapping = normalizeComponentMapping(dstMapping);

  return {
   .r = resolveComponentSwizzle(VK_COMPONENT_SWIZZLE_R, dstMapping, srcMapping),
   .g = resolveComponentSwizzle(VK_COMPONENT_SWIZZLE_G, dstMapping, srcMapping),
   .b = resolveComponentSwizzle(VK_COMPONENT_SWIZZLE_B, dstMapping, srcMapping),
   .a = resolveComponentSwizzle(VK_COMPONENT_SWIZZLE_A, dstMapping, srcMapping),
  };
}

auto remapAlphaToColorBlendFactor(VkBlendFactor factor) noexcept -> VkBlendFactor {
  switch (factor) {
    // Make sure we use the red component from the fragment shader since alpha may be undefined
    case VK_BLEND_FACTOR_SRC_ALPHA               : return VK_BLEND_FACTOR_SRC_COLOR;
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA     : return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case VK_BLEND_FACTOR_SRC1_ALPHA              : return VK_BLEND_FACTOR_SRC1_COLOR;
    case VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA    : return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;

    // This is defined to always be 1 for alpha
    case VK_BLEND_FACTOR_SRC_ALPHA_SATURATE      : return VK_BLEND_FACTOR_ONE;

    // Make sure we use the red component from the attachment since there is no alpha component
    case VK_BLEND_FACTOR_DST_ALPHA               : return VK_BLEND_FACTOR_DST_COLOR;
    case VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA     : return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;

    // For blend constants we actually need to do the opposite and make sure we always use alpha
    case VK_BLEND_FACTOR_CONSTANT_COLOR          : return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;

    default                                      : return factor;
  }
}

auto isIdentityMapping(VkComponentMapping mapping) noexcept -> bool {
  return (mapping.r == VK_COMPONENT_SWIZZLE_R || mapping.r == VK_COMPONENT_SWIZZLE_IDENTITY)
         && (mapping.g == VK_COMPONENT_SWIZZLE_G || mapping.g == VK_COMPONENT_SWIZZLE_IDENTITY)
         && (mapping.b == VK_COMPONENT_SWIZZLE_B || mapping.b == VK_COMPONENT_SWIZZLE_IDENTITY)
         && (mapping.a == VK_COMPONENT_SWIZZLE_A || mapping.a == VK_COMPONENT_SWIZZLE_IDENTITY);
}

auto getComponentIndex(VkComponentSwizzle component, uint32t identity) noexcept -> uint32t {
  switch (component) {
    case VK_COMPONENT_SWIZZLE_R: return 0U;
    case VK_COMPONENT_SWIZZLE_G: return 1U;
    case VK_COMPONENT_SWIZZLE_B: return 2U;
    case VK_COMPONENT_SWIZZLE_A: return 3U;
    default                    : return identity; // identity, zero, one
  }
}

auto swizzleClearColor(VkClearColorValue color, VkComponentMapping mapping) noexcept
  -> VkClearColorValue {
  using Words                                       = dakt::array<uint32t, 4>;

  const auto                               Source   = dakt::bit_cast<Words>(color);
  const dakt::array<VkComponentSwizzle, 4> Swizzles = {mapping.r, mapping.g, mapping.b, mapping.a};

  Words                                    result   = {};
  const dakt::span                         Target(result);

  for (uint32t i = 0U; i < Target.size(); i++) {
    Target[i] = dakt::span(Source)[getComponentIndex(dakt::span(Swizzles)[i], i)];
  }

  return dakt::bit_cast<VkClearColorValue>(result);
}

auto isBlendConstantBlendFactor(VkBlendFactor factor) noexcept -> bool {
  return factor
         == VK_BLEND_FACTOR_CONSTANT_COLOR
         || factor
         == VK_BLEND_FACTOR_CONSTANT_ALPHA
         || factor
         == VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR
         || factor
         == VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
}

auto isDualSourceBlendFactor(VkBlendFactor factor) noexcept -> bool {
  return factor
         == VK_BLEND_FACTOR_SRC1_COLOR
         || factor
         == VK_BLEND_FACTOR_SRC1_ALPHA
         || factor
         == VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR
         || factor
         == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
}

auto setupSampleLocations(VkSampleCountFlagBits sampleCount, VkBool32 center) noexcept
  -> VkSampleLocationsInfoEXT {
  constexpr usize kMaxSamples = 16U;

  // clang-format off
  static constexpr VkSampleLocationEXT kCenter = {.x = 0.5F, .y = 0.5F};

  static constexpr auto kCenterLocations = [] -> dakt::array<VkSampleLocationEXT, kMaxSamples> {
    dakt::array<VkSampleLocationEXT, kMaxSamples> locations = {};
    locations.fill(kCenter);
    return locations;
  }();

  // The locations of a sample count start at the index that is the sample count
  static constexpr auto kDefaultLocations = dakt::to_array<VkSampleLocationEXT>({
    // Invalid resource
    {.x = 0.5F, .y = 0.5F},
    // 1 sample
    {.x = 0.5F, .y = 0.5F},
    // 2 samples
    {.x = 0.75F, .y = 0.75F},
    {.x = 0.25F, .y = 0.25F},
    // 4 samples
    {.x = 0.375F, .y = 0.125F},
    {.x = 0.875F, .y = 0.375F},
    {.x = 0.125F, .y = 0.625F},
    {.x = 0.625F, .y = 0.875F},
    // 8 samples
    {.x = 0.5625F, .y = 0.3125F},
    {.x = 0.4375F, .y = 0.6875F},
    {.x = 0.8125F, .y = 0.5625F},
    {.x = 0.3125F, .y = 0.1875F},
    {.x = 0.1875F, .y = 0.8125F},
    {.x = 0.0625F, .y = 0.4375F},
    {.x = 0.6875F, .y = 0.9375F},
    {.x = 0.9375F, .y = 0.0625F},
    // 16 samples
    {.x = 0.5625F, .y = 0.5625F},
    {.x = 0.4375F, .y = 0.3125F},
    {.x = 0.3125F, .y = 0.6250F},
    {.x = 0.7500F, .y = 0.4375F},
    {.x = 0.1875F, .y = 0.3750F},
    {.x = 0.6250F, .y = 0.8125F},
    {.x = 0.8125F, .y = 0.6875F},
    {.x = 0.6875F, .y = 0.1875F},
    {.x = 0.3750F, .y = 0.8750F},
    {.x = 0.5000F, .y = 0.0625F},
    {.x = 0.2500F, .y = 0.1250F},
    {.x = 0.1250F, .y = 0.7500F},
    {.x = 0.0000F, .y = 0.5000F},
    {.x = 0.9375F, .y = 0.2500F},
    {.x = 0.8750F, .y = 0.9375F},
    {.x = 0.0625F, .y = 0.0000F},
  });
  // clang-format on

  const auto Count            = static_cast<uint32t>(sampleCount);

  auto       locations =
    vk::makeStruct<VkSampleLocationsInfoEXT>(VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT);
  locations.sampleLocationsPerPixel = sampleCount;
  locations.sampleLocationGridSize  = {.width = 1U, .height = 1U};
  locations.sampleLocationsCount    = Count;
  locations.pSampleLocations        = center != VK_FALSE
                                        ? kCenterLocations.data()
                                        : dakt::span(kDefaultLocations).subspan(Count).data();
  return locations;
}

auto encodeClearBlockValue(VkFormat format, const VkClearColorValue& color) noexcept
  -> VkClearColorValue {
  using Words                    = dakt::array<uint32t, 4>;

  constexpr uint32t kAlphaBits4  = 4U;
  constexpr uint32t kChannelBits = 8U;
  // Repeats a four-bit value in every nibble
  constexpr uint32t kNibbles     = 0x1111'1111U;

  const auto        Floats       = dakt::bit_cast<dakt::array<float, 4>>(color);

  Words             result       = {};

  switch (format) {
    case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
      // Encode clear color as color0, table will be all zeroes
      result[0] = encodeColor565(Floats);
      break;

    case VK_FORMAT_BC2_SRGB_BLOCK:
    case VK_FORMAT_BC2_UNORM_BLOCK:
      // Alpha is encoded in the first four bytes as four-bit values. The color portion is
      // identical to BC1.
      result[0] = kNibbles * computeUnorm(Floats[3], kAlphaBits4);
      result[1] = result[0];
      result[2] = encodeColor565(Floats);
      break;

    case VK_FORMAT_BC3_UNORM_BLOCK:
    case VK_FORMAT_BC3_SRGB_BLOCK:
      // Encode alpha as alpha0, color portion identical to BC1
      result[0] = computeUnorm(Floats[3], kChannelBits);
      result[2] = encodeColor565(Floats);
      break;

    case VK_FORMAT_BC4_SNORM_BLOCK: result[0] = computeSnorm(Floats[0], kChannelBits); break;
    case VK_FORMAT_BC4_UNORM_BLOCK: result[0] = computeUnorm(Floats[0], kChannelBits); break;

    case VK_FORMAT_BC5_SNORM_BLOCK:
      result[0] = computeSnorm(Floats[0], kChannelBits);
      result[2] = computeSnorm(Floats[1], kChannelBits);
      break;

    case VK_FORMAT_BC5_UNORM_BLOCK:
      result[0] = computeUnorm(Floats[0], kChannelBits);
      result[2] = computeUnorm(Floats[1], kChannelBits);
      break;

    default: return color;
  }

  return dakt::bit_cast<VkClearColorValue>(result);
}

} // namespace util

DAKTLIB_END_NAMESPACE_SWVK
