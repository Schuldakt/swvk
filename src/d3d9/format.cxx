/// @file format.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 formats and the Vulkan formats they map to
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <d3d9/format.hxx>
#include <d3d9/options.hxx>
#include <log/log.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/format.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr VkComponentMapping kIdentity = {
 .r = VK_COMPONENT_SWIZZLE_IDENTITY,
 .g = VK_COMPONENT_SWIZZLE_IDENTITY,
 .b = VK_COMPONENT_SWIZZLE_IDENTITY,
 .a = VK_COMPONENT_SWIZZLE_IDENTITY,
};

/// All components, spelled out: the formats that are converted name them
constexpr VkComponentMapping kRgba = {
 .r = VK_COMPONENT_SWIZZLE_R,
 .g = VK_COMPONENT_SWIZZLE_G,
 .b = VK_COMPONENT_SWIZZLE_B,
 .a = VK_COMPONENT_SWIZZLE_A,
};

/// Three components, no alpha
constexpr VkComponentMapping kRgb1 = {
 .r = VK_COMPONENT_SWIZZLE_R,
 .g = VK_COMPONENT_SWIZZLE_G,
 .b = VK_COMPONENT_SWIZZLE_B,
 .a = VK_COMPONENT_SWIZZLE_ONE,
};

/// Two components. The missing ones read as one.
constexpr VkComponentMapping kRg11 = {
 .r = VK_COMPONENT_SWIZZLE_R,
 .g = VK_COMPONENT_SWIZZLE_G,
 .b = VK_COMPONENT_SWIZZLE_ONE,
 .a = VK_COMPONENT_SWIZZLE_ONE,
};

/// One component. The missing ones read as one.
constexpr VkComponentMapping kR111 = {
 .r = VK_COMPONENT_SWIZZLE_R,
 .g = VK_COMPONENT_SWIZZLE_ONE,
 .b = VK_COMPONENT_SWIZZLE_ONE,
 .a = VK_COMPONENT_SWIZZLE_ONE,
};

/// One component. The missing colors read as zero.
constexpr VkComponentMapping kR001 = {
 .r = VK_COMPONENT_SWIZZLE_R,
 .g = VK_COMPONENT_SWIZZLE_ZERO,
 .b = VK_COMPONENT_SWIZZLE_ZERO,
 .a = VK_COMPONENT_SWIZZLE_ONE,
};

/// Luminance
constexpr VkComponentMapping kRrr1 = {
 .r = VK_COMPONENT_SWIZZLE_R,
 .g = VK_COMPONENT_SWIZZLE_R,
 .b = VK_COMPONENT_SWIZZLE_R,
 .a = VK_COMPONENT_SWIZZLE_ONE,
};

/// Luminance and alpha
constexpr VkComponentMapping kRrrg = {
 .r = VK_COMPONENT_SWIZZLE_R,
 .g = VK_COMPONENT_SWIZZLE_R,
 .b = VK_COMPONENT_SWIZZLE_R,
 .a = VK_COMPONENT_SWIZZLE_G,
};

/// Luminance and alpha, the other way round
constexpr VkComponentMapping kGggr = {
 .r = VK_COMPONENT_SWIZZLE_G,
 .g = VK_COMPONENT_SWIZZLE_G,
 .b = VK_COMPONENT_SWIZZLE_G,
 .a = VK_COMPONENT_SWIZZLE_R,
};

/// Alpha only
constexpr VkComponentMapping k000r = {
 .r = VK_COMPONENT_SWIZZLE_ZERO,
 .g = VK_COMPONENT_SWIZZLE_ZERO,
 .b = VK_COMPONENT_SWIZZLE_ZERO,
 .a = VK_COMPONENT_SWIZZLE_R,
};

constexpr VkComponentMapping kRrrr = {
 .r = VK_COMPONENT_SWIZZLE_R,
 .g = VK_COMPONENT_SWIZZLE_R,
 .b = VK_COMPONENT_SWIZZLE_R,
 .a = VK_COMPONENT_SWIZZLE_R,
};

/// Two components in the wrong order
constexpr VkComponentMapping kGr11 = {
 .r = VK_COMPONENT_SWIZZLE_G,
 .g = VK_COMPONENT_SWIZZLE_R,
 .b = VK_COMPONENT_SWIZZLE_ONE,
 .a = VK_COMPONENT_SWIZZLE_ONE,
};

constexpr VkImageAspectFlags kDepthStencil =
  VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

/// @brief A color format without an sRGB counterpart
constexpr auto color(VkFormat format, const VkComponentMapping& swizzle = kIdentity) noexcept
  -> D3D9VkFormatMapping {
  return {
   .formats = {format, VK_FORMAT_UNDEFINED},
   .aspect  = VK_IMAGE_ASPECT_COLOR_BIT,
   .swizzle = swizzle,
  };
}

/// @brief A color format with an sRGB counterpart
constexpr auto colorSrgb(VkFormat                  format,
                         VkFormat                  srgbFormat,
                         const VkComponentMapping& swizzle = kIdentity) noexcept
  -> D3D9VkFormatMapping {
  return {
   .formats = {format, srgbFormat},
   .aspect  = VK_IMAGE_ASPECT_COLOR_BIT,
   .swizzle = swizzle,
  };
}

/// @brief A color format that is converted to @p target when it is uploaded
constexpr auto converted(VkFormat                  format,
                         const VkComponentMapping& swizzle,
                         D3D9ConversionFormat      conversion,
                         VkFormat                  target) noexcept -> D3D9VkFormatMapping {
  return {
   .formats              = {                  format, VK_FORMAT_UNDEFINED},
   .aspect               = VK_IMAGE_ASPECT_COLOR_BIT,
   .swizzle              = swizzle,
   .conversionFormatInfo = {.formatType = conversion,    .format = target},
  };
}

/// @brief A depth or depth-stencil format
constexpr auto depth(VkFormat                  format,
                     VkImageAspectFlags        aspect,
                     const VkComponentMapping& swizzle = kIdentity) noexcept
  -> D3D9VkFormatMapping {
  return {
   .formats = {format, VK_FORMAT_UNDEFINED},
     .aspect = aspect, .swizzle = swizzle
  };
}

/// @brief A format of buffers, not of images
constexpr auto buffer(VkFormat format) noexcept -> D3D9VkFormatMapping {
  return {
   .formats = {format, VK_FORMAT_UNDEFINED},
     .aspect = 0U
  };
}

/// @brief Info for a format that has no Vulkan counterpart
constexpr auto unsupported(VkDeviceSize elementSize, VkImageAspectFlags aspect) noexcept
  -> SwvkFormatInfo {
  return {.elementSize = elementSize, .aspectMask = aspect, .flags = {}};
}

} // namespace

// It is also worth noting that the msb/lsb-ness is flipped between VK and D3D9.
auto convertFormatUnfixed(D3D9Format format) -> D3D9VkFormatMapping {
  switch (format) {
    case D3D9Format::kA8R8G8B8: return colorSrgb(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB);
    case D3D9Format::kX8R8G8B8:
      return colorSrgb(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, kRgb1);
    case D3D9Format::kA8B8G8R8: return colorSrgb(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB);
    case D3D9Format::kX8B8G8R8:
      return colorSrgb(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB, kRgb1);

    case D3D9Format::kR5G6B5  : return color(VK_FORMAT_R5G6B5_UNORM_PACK16);
    case D3D9Format::kX1R5G5B5: return color(VK_FORMAT_A1R5G5B5_UNORM_PACK16, kRgb1);
    case D3D9Format::kA1R5G5B5: return color(VK_FORMAT_A1R5G5B5_UNORM_PACK16);
    case D3D9Format::kA4R4G4B4:
    case D3D9Format::kX4R4G4B4: return color(VK_FORMAT_A4R4G4B4_UNORM_PACK16);
    case D3D9Format::kA2B10G10R10:
      // The A2 is out of place here. This should be investigated.
      return color(VK_FORMAT_A2B10G10R10_UNORM_PACK32);
    case D3D9Format::kA2R10G10B10 : return color(VK_FORMAT_A2R10G10B10_UNORM_PACK32);
    case D3D9Format::kG16R16      : return color(VK_FORMAT_R16G16_UNORM, kRg11);
    case D3D9Format::kA16B16G16R16: return color(VK_FORMAT_R16G16B16A16_UNORM);

    case D3D9Format::kA8          : return color(VK_FORMAT_R8_UNORM, k000r);
    case D3D9Format::kL8          : return color(VK_FORMAT_R8_UNORM, kRrr1);
    case D3D9Format::kA8L8        : return color(VK_FORMAT_R8G8_UNORM, kRrrg);
    case D3D9Format::kA4L4        : return color(VK_FORMAT_R4G4_UNORM_PACK8, kGggr);
    case D3D9Format::kL16         : return color(VK_FORMAT_R16_UNORM, kRrr1);

    case D3D9Format::kV8U8        : return color(VK_FORMAT_R8G8_SNORM, kRg11);
    case D3D9Format::kQ8W8V8U8    : return color(VK_FORMAT_R8G8B8A8_SNORM);
    case D3D9Format::kV16U16      : return color(VK_FORMAT_R16G16_SNORM, kRg11);
    case D3D9Format::kQ16W16V16U16: return color(VK_FORMAT_R16G16B16A16_SNORM);

    // Mixed signed and unsigned formats, converted to float
    case D3D9Format::kL6V5U5:
      // Any PACK16 format will do...
      return converted(VK_FORMAT_B5G6R5_UNORM_PACK16,
                       kRgba,
                       D3D9ConversionFormat::kL6V5U5,
                       VK_FORMAT_R16G16B16A16_SFLOAT);
    case D3D9Format::kX8L8V8U8:
      return converted(VK_FORMAT_B8G8R8A8_UNORM,
                       kRgb1,
                       D3D9ConversionFormat::kX8L8V8U8,
                       VK_FORMAT_R16G16B16A16_SFLOAT);
    case D3D9Format::kA2W10V10U10:
      return converted(VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                       kRgba,
                       D3D9ConversionFormat::kA2W10V10U10,
                       VK_FORMAT_R16G16B16A16_SFLOAT);
    case D3D9Format::kW11V11U10:
      // Can't be converted to B10G11R11 because this is a snorm type
      return converted(VK_FORMAT_B10G11R11_UFLOAT_PACK32,
                       kRgb1,
                       D3D9ConversionFormat::kW11V11U10,
                       VK_FORMAT_R16G16B16A16_SNORM);

    // Video formats
    case D3D9Format::kUYVY:
      return converted(VK_FORMAT_G8B8G8R8_422_UNORM,
                       kIdentity,
                       D3D9ConversionFormat::kUyvy,
                       VK_FORMAT_B8G8R8A8_UNORM);
    case D3D9Format::kYUY2:
      return converted(VK_FORMAT_G8B8G8R8_422_UNORM,
                       kIdentity,
                       D3D9ConversionFormat::kYuy2,
                       VK_FORMAT_B8G8R8A8_UNORM);
    case D3D9Format::kNV12:
      return converted(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
                       kIdentity,
                       D3D9ConversionFormat::kNv12,
                       VK_FORMAT_B8G8R8A8_UNORM);
    case D3D9Format::kYV12:
      return converted(VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM,
                       kIdentity,
                       D3D9ConversionFormat::kYv12,
                       VK_FORMAT_B8G8R8A8_UNORM);

    // These two may have been _SCALED in DX9
    case D3D9Format::kR8G8B8G8: return color(VK_FORMAT_G8B8G8R8_422_UNORM);
    case D3D9Format::kG8R8G8B8: return color(VK_FORMAT_B8G8R8G8_422_UNORM);

    case D3D9Format::kDXT1:
      return colorSrgb(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK);
    case D3D9Format::kDXT2:
    case D3D9Format::kDXT3         : return colorSrgb(VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC2_SRGB_BLOCK);
    case D3D9Format::kDXT4         :
    case D3D9Format::kDXT5         : return colorSrgb(VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK);
    case D3D9Format::kATI1         : return color(VK_FORMAT_BC4_UNORM_BLOCK, kR001);
    case D3D9Format::kATI2         : return color(VK_FORMAT_BC5_UNORM_BLOCK, kGr11);

    case D3D9Format::kR16F         : return color(VK_FORMAT_R16_SFLOAT, kR111);
    case D3D9Format::kG16R16F      : return color(VK_FORMAT_R16G16_SFLOAT, kRg11);
    case D3D9Format::kA16B16G16R16F: return color(VK_FORMAT_R16G16B16A16_SFLOAT);
    case D3D9Format::kR32F         : return color(VK_FORMAT_R32_SFLOAT, kR111);
    case D3D9Format::kG32R32F      : return color(VK_FORMAT_R32G32_SFLOAT, kRg11);
    case D3D9Format::kA32B32G32R32F: return color(VK_FORMAT_R32G32B32A32_SFLOAT);

    case D3D9Format::kD16Lockable  :
    case D3D9Format::kD16          : return depth(VK_FORMAT_D16_UNORM, VK_IMAGE_ASPECT_DEPTH_BIT);
    case D3D9Format::kD24S8        :
    case D3D9Format::kD24FS8       : return depth(VK_FORMAT_D24_UNORM_S8_UINT, kDepthStencil);
    case D3D9Format::kD24X8        : return depth(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_ASPECT_DEPTH_BIT);
    case D3D9Format::kD32FLockable : return depth(VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT);
    case D3D9Format::kDF24:
      return depth(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_ASPECT_DEPTH_BIT, kR001);
    case D3D9Format::kDF16             : return depth(VK_FORMAT_D16_UNORM, VK_IMAGE_ASPECT_DEPTH_BIT, kR001);
    case D3D9Format::kINTZ             : return depth(VK_FORMAT_D24_UNORM_S8_UINT, kDepthStencil, kRrrr);

    case D3D9Format::kVertexData       :
    case D3D9Format::kBinaryBuffer     : return buffer(VK_FORMAT_R8_UINT);
    case D3D9Format::kIndex16          : return buffer(VK_FORMAT_R16_UINT);
    case D3D9Format::kIndex32          : return buffer(VK_FORMAT_R32_UINT);

    case D3D9Format::kUnknown          :
    // Unsupported here
    case D3D9Format::kR8G8B8           :
    case D3D9Format::kR3G3B2           :
    case D3D9Format::kA8R3G3B2         :
    case D3D9Format::kA8P8             :
    case D3D9Format::kP8               :
    case D3D9Format::kMulti2Argb8      :
    case D3D9Format::kCxV8U8           :
    case D3D9Format::kA1               :
    case D3D9Format::kGET4             :
    case D3D9Format::kGET1             :
    case D3D9Format::kRAWZ             :
    // Unsupported everywhere
    case D3D9Format::kD32              :
    case D3D9Format::kD15S1            :
    case D3D9Format::kD24X4S4          :
    case D3D9Format::kD32Lockable      :
    case D3D9Format::kS8Lockable       :
    case D3D9Format::kA2B10G10R10XrBias:
    // Driver hacks, handled elsewhere
    case D3D9Format::kINST             :
    case D3D9Format::kNullFormat       :
    case D3D9Format::kNVDB             :
    case D3D9Format::kA2M1             :
    case D3D9Format::kA2M0             :
    case D3D9Format::kATOC             :
    case D3D9Format::kSSAA             :
    // Unsupported everywhere, but games are known to check for them
    case D3D9Format::kEXT1             :
    case D3D9Format::kFXT1             :
    case D3D9Format::kGXT1             :
    case D3D9Format::kHXT1             :
    case D3D9Format::kAL16             :
    case D3D9Format::kAR16             :
    case D3D9Format::kR16              :
    case D3D9Format::kL16FourCc        : return {};

    default:
      Logger::warn(str::format("ConvertFormat: Unknown format encountered: ", format));
      return {}; // Unsupported
  }
}

auto getFormatAlignedBlockSize(D3D9Format format) noexcept -> D3D9FormatBlockSize {
  switch (format) {
    case D3D9Format::kDXT1:
    case D3D9Format::kDXT2:
    case D3D9Format::kDXT3:
    case D3D9Format::kDXT4:
    case D3D9Format::kDXT5:
    case D3D9Format::kATI1:
    case D3D9Format::kATI2: return {.width = 4U, .height = 4U, .depth = 1U};

    case D3D9Format::kYUY2:
    case D3D9Format::kUYVY: return {.width = 2U, .height = 1U, .depth = 1U};

    default               : return {}; // Irrelevant or unknown block size
  }
}

namespace {

/// @returns Whether images of a format can be sampled and used as depth-stencil attachments
auto supportsDepthStencil(const SwvkAdapter& adapter, VkFormat format) -> bool {
  constexpr VkFormatFeatureFlags2 kFeatures =
    VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;

  const SwvkFormatFeatures Supported = adapter.getFormatFeatures(format);

  return (Supported.linear & kFeatures)
         == kFeatures
         || (Supported.optimal & kFeatures)
         == kFeatures;
}

constexpr auto isVendor(uint32t vendorId, SwvkGpuVendor vendor) noexcept -> bool {
  return vendorId == static_cast<uint32t>(vendor);
}

} // namespace

D3D9VkFormatTable::D3D9VkFormatTable(const SwvkAdapter& adapter,
                                     uint32t            vendorId,
                                     bool               isExtended,
                                     const D3D9Options& options)
    : m_is_extended(isExtended)
    // AMD do not support 24-bit depth buffers on Vulkan, so we have to fall back to a 32-bit
    // depth format
    , m_d24s8_support(!options.useD32forD24
                      && supportsDepthStencil(adapter, VK_FORMAT_D24_UNORM_S8_UINT))
    // NVIDIA do not support 16-bit depth buffers with stencil on Vulkan, so we have to fall back
    // to a 32-bit depth format
    , m_d16s8_support(supportsDepthStencil(adapter, VK_FORMAT_D16_UNORM_S8_UINT))
    // NVIDIA does not natively support any DF formats
    , m_df_support(!isVendor(vendorId, SwvkGpuVendor::kNvidia) && options.supportDfFormats)
    , m_x4r4g4b4_support(options.supportX4R4G4B4)
    // Only AMD supports D16_LOCKABLE natively
    , m_d16_lockable_support(isVendor(vendorId, SwvkGpuVendor::kAmd))
    // AMD and Nvidia support D32F_LOCKABLE natively (Intel does not)
    , m_d32f_lockable_support(!isVendor(vendorId, SwvkGpuVendor::kIntel))
    // Only Intel supports D24FS8 natively
    , m_d24fs8_support(isVendor(vendorId, SwvkGpuVendor::kIntel)) {
  if (!m_d24s8_support) {
    Logger::info("D3D9: VK_FORMAT_D24_UNORM_S8_UINT -> VK_FORMAT_D32_SFLOAT_S8_UINT");
  }

  if (!m_d16s8_support) {
    if (m_d24s8_support) {
      Logger::info("D3D9: VK_FORMAT_D16_UNORM_S8_UINT -> VK_FORMAT_D24_UNORM_S8_UINT");
    } else {
      Logger::info("D3D9: VK_FORMAT_D16_UNORM_S8_UINT -> VK_FORMAT_D32_SFLOAT_S8_UINT");
    }
  }
}

auto D3D9VkFormatTable::isDisabled(D3D9Format format) const noexcept -> bool {
  switch (format) {
    case D3D9Format::kX4R4G4B4    : return !m_x4r4g4b4_support;
    // Only Direct3D 8 supports it
    case D3D9Format::kW11V11U10   : return true;
    case D3D9Format::kD16Lockable : return !m_d16_lockable_support;
    case D3D9Format::kDF16        :
    case D3D9Format::kDF24        : return !m_df_support;
    case D3D9Format::kD32FLockable: return !m_d32f_lockable_support;
    case D3D9Format::kD24FS8      : return !m_d24fs8_support;
    default                       : return false;
  }
}

auto D3D9VkFormatTable::getFormatMapping(D3D9Format format) const -> D3D9VkFormatMapping {
  if (isDisabled(format)) {
    return {};
  }

  D3D9VkFormatMapping mapping    = convertFormatUnfixed(format);
  VkFormat&           mainFormat = mapping.formats[0];

  if (!m_d24s8_support && mainFormat == VK_FORMAT_D24_UNORM_S8_UINT) {
    mainFormat = (mapping.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U ? VK_FORMAT_D32_SFLOAT_S8_UINT
                                                                      : VK_FORMAT_D32_SFLOAT;
  }

  if (!m_d16s8_support && mainFormat == VK_FORMAT_D16_UNORM_S8_UINT) {
    mainFormat = m_d24s8_support ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
  }

  return mapping;
}

auto D3D9VkFormatTable::getUnsupportedFormatInfo(D3D9Format format) const noexcept
  -> const SwvkFormatInfo* {
  static constexpr SwvkFormatInfo kColor1   = unsupported(1U, VK_IMAGE_ASPECT_COLOR_BIT);
  static constexpr SwvkFormatInfo kColor2   = unsupported(2U, VK_IMAGE_ASPECT_COLOR_BIT);
  static constexpr SwvkFormatInfo kColor3   = unsupported(3U, VK_IMAGE_ASPECT_COLOR_BIT);
  static constexpr SwvkFormatInfo kColor4   = unsupported(4U, VK_IMAGE_ASPECT_COLOR_BIT);
  static constexpr SwvkFormatInfo kDepth2   = unsupported(2U, VK_IMAGE_ASPECT_DEPTH_BIT);
  static constexpr SwvkFormatInfo kDepth4   = unsupported(4U, VK_IMAGE_ASPECT_DEPTH_BIT);
  static constexpr SwvkFormatInfo kStencil1 = unsupported(1U, VK_IMAGE_ASPECT_STENCIL_BIT);
  static constexpr SwvkFormatInfo kUnknown  = unsupported(0U, 0U);

  switch (format) {
    case D3D9Format::kR8G8B8      : return &kColor3;

    case D3D9Format::kR3G3B2      :
    case D3D9Format::kP8          : return &kColor1;

    // X4R4G4B4 is potentially unsupported through a config option
    case D3D9Format::kX4R4G4B4    :
    case D3D9Format::kA8R3G3B2    :
    case D3D9Format::kA8P8        :
    case D3D9Format::kCxV8U8      : return &kColor2;

    // Only supported by D3D8
    case D3D9Format::kW11V11U10   : return &kColor4;

    // MULTI2_ARGB8 -> Don't have a clue what this is.
    // A1 -> Doesn't map nicely here cause it's not byte aligned. Gonna just pretend that doesn't
    // exist until something depends on that.

    // Unsupported and potentially unsupported lockable depth formats need to be listed here in
    // order to allow for the creation of offscreen plain surfaces.
    // D16_LOCKABLE is only supported on AMD, D32F_LOCKABLE is unsupported on Intel.
    case D3D9Format::kD16Lockable : return &kDepth2;
    case D3D9Format::kD32FLockable: return &kDepth4;

    // Only considered on D3D9Ex interfaces
    case D3D9Format::kD32Lockable : return m_is_extended ? &kDepth4 : &kUnknown;
    case D3D9Format::kS8Lockable  : return m_is_extended ? &kStencil1 : &kUnknown;

    default                       : return &kUnknown;
  }
}

DAKTLIB_END_NAMESPACE_SWVK
