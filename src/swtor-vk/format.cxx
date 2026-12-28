/// @file format.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Properties of the Vulkan formats the backend works with
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <span>
#include <utility>

#include <swtor-vk/format.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr VkColorComponentFlags kRgba = VK_COLOR_COMPONENT_R_BIT
                                        | VK_COLOR_COMPONENT_G_BIT
                                        | VK_COLOR_COMPONENT_B_BIT
                                        | VK_COLOR_COMPONENT_A_BIT;
constexpr VkColorComponentFlags kRgb =
  VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
constexpr VkColorComponentFlags kRg = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
constexpr VkColorComponentFlags kR  = VK_COLOR_COMPONENT_R_BIT;
constexpr VkColorComponentFlags kA  = VK_COLOR_COMPONENT_A_BIT;

/// @brief A run of consecutive format values
struct FormatGroup {
    VkFormat first = VK_FORMAT_UNDEFINED;
    VkFormat last  = VK_FORMAT_UNDEFINED;
};

// The lookup table holds these runs one after the other
constexpr auto kFormatGroups = dakt::to_array<FormatGroup>({
 {.first = VK_FORMAT_UNDEFINED, .last = VK_FORMAT_BC7_SRGB_BLOCK},
 {.first = VK_FORMAT_G8B8G8R8_422_UNORM, .last = VK_FORMAT_B8G8R8G8_422_UNORM},
 {.first = VK_FORMAT_A4R4G4B4_UNORM_PACK16, .last = VK_FORMAT_A4B4G4R4_UNORM_PACK16},
 {.first = VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM, .last = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM},
 {
  .first = VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
  .last  = VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
  },
 {.first = VK_FORMAT_G16_B16R16_2PLANE_420_UNORM, .last = VK_FORMAT_G16_B16R16_2PLANE_420_UNORM},
 {.first = VK_FORMAT_A1B5G5R5_UNORM_PACK16, .last = VK_FORMAT_A8_UNORM},
});

} // namespace

// clang-format off
constexpr dakt::array<SwvkFormatInfo, kFormatCount> kFormatInfos = dakt::to_array<SwvkFormatInfo>({
  // VK_FORMAT_UNDEFINED
  {},

  // VK_FORMAT_R4G4_UNORM_PACK8
  {
    .elementSize = 1U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R4G4B4A4_UNORM_PACK16
  {
    .elementSize = 2U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B4G4R4A4_UNORM_PACK16
  {
    .elementSize = 2U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R5G6B5_UNORM_PACK16
  {
    .elementSize = 2U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B5G6R5_UNORM_PACK16
  {
    .elementSize = 2U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R5G5B5A1_UNORM_PACK16
  {
    .elementSize = 2U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B5G5R5A1_UNORM_PACK16
  {
    .elementSize = 2U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A1R5G5B5_UNORM_PACK16
  {
    .elementSize = 2U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8_UNORM
  {
    .elementSize = 1U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8_SNORM
  {
    .elementSize = 1U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8_USCALED
  {
    .elementSize = 1U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8_SSCALED
  {
    .elementSize = 1U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8_UINT
  {
    .elementSize = 1U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R8_SINT
  {
    .elementSize = 1U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R8_SRGB
  {
    .elementSize = 1U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kColorSpaceSrgb,
  },

  // VK_FORMAT_R8G8_UNORM
  {
    .elementSize = 2U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8_SNORM
  {
    .elementSize = 2U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8_USCALED
  {
    .elementSize = 2U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8_SSCALED
  {
    .elementSize = 2U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8_UINT
  {
    .elementSize = 2U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R8G8_SINT
  {
    .elementSize = 2U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R8G8_SRGB
  {
    .elementSize = 2U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kColorSpaceSrgb,
  },

  // VK_FORMAT_R8G8B8_UNORM
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8B8_SNORM
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8B8_USCALED
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8B8_SSCALED
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8B8_UINT
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R8G8B8_SINT
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R8G8B8_SRGB
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kColorSpaceSrgb,
  },

  // VK_FORMAT_B8G8R8_UNORM
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B8G8R8_SNORM
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B8G8R8_USCALED
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B8G8R8_SSCALED
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B8G8R8_UINT
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_B8G8R8_SINT
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_B8G8R8_SRGB
  {
    .elementSize = 3U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kColorSpaceSrgb,
  },

  // VK_FORMAT_R8G8B8A8_UNORM
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8B8A8_SNORM
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8B8A8_USCALED
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8B8A8_SSCALED
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R8G8B8A8_UINT
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R8G8B8A8_SINT
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R8G8B8A8_SRGB
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kColorSpaceSrgb,
  },

  // VK_FORMAT_B8G8R8A8_UNORM
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B8G8R8A8_SNORM
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B8G8R8A8_USCALED
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B8G8R8A8_SSCALED
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B8G8R8A8_UINT
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_B8G8R8A8_SINT
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_B8G8R8A8_SRGB
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kColorSpaceSrgb,
  },

  // VK_FORMAT_A8B8G8R8_UNORM_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A8B8G8R8_SNORM_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A8B8G8R8_USCALED_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A8B8G8R8_SSCALED_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A8B8G8R8_UINT_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_A8B8G8R8_SINT_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_A8B8G8R8_SRGB_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kColorSpaceSrgb,
  },

  // VK_FORMAT_A2R10G10B10_UNORM_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A2R10G10B10_SNORM_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A2R10G10B10_USCALED_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A2R10G10B10_SSCALED_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A2R10G10B10_UINT_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_A2R10G10B10_SINT_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_A2B10G10R10_UNORM_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A2B10G10R10_SNORM_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A2B10G10R10_USCALED_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A2B10G10R10_SSCALED_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A2B10G10R10_UINT_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_A2B10G10R10_SINT_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R16_UNORM
  {
    .elementSize = 2U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16_SNORM
  {
    .elementSize = 2U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16_USCALED
  {
    .elementSize = 2U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16_SSCALED
  {
    .elementSize = 2U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16_UINT
  {
    .elementSize = 2U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R16_SINT
  {
    .elementSize = 2U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R16_SFLOAT
  {
    .elementSize = 2U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16_UNORM
  {
    .elementSize = 4U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16_SNORM
  {
    .elementSize = 4U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16_USCALED
  {
    .elementSize = 4U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16_SSCALED
  {
    .elementSize = 4U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16_UINT
  {
    .elementSize = 4U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R16G16_SINT
  {
    .elementSize = 4U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R16G16_SFLOAT
  {
    .elementSize = 4U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16B16_UNORM
  {
    .elementSize = 6U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16B16_SNORM
  {
    .elementSize = 6U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16B16_USCALED
  {
    .elementSize = 6U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16B16_SSCALED
  {
    .elementSize = 6U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16B16_UINT
  {
    .elementSize = 6U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R16G16B16_SINT
  {
    .elementSize = 6U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R16G16B16_SFLOAT
  {
    .elementSize = 6U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16B16A16_UNORM
  {
    .elementSize = 8U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16B16A16_SNORM
  {
    .elementSize = 8U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16B16A16_USCALED
  {
    .elementSize = 8U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16B16A16_SSCALED
  {
    .elementSize = 8U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R16G16B16A16_UINT
  {
    .elementSize = 8U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R16G16B16A16_SINT
  {
    .elementSize = 8U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R16G16B16A16_SFLOAT
  {
    .elementSize = 8U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R32_UINT
  {
    .elementSize = 4U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R32_SINT
  {
    .elementSize = 4U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R32_SFLOAT
  {
    .elementSize = 4U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R32G32_UINT
  {
    .elementSize = 8U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R32G32_SINT
  {
    .elementSize = 8U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R32G32_SFLOAT
  {
    .elementSize = 8U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R32G32B32_UINT
  {
    .elementSize = 12U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R32G32B32_SINT
  {
    .elementSize = 12U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R32G32B32_SFLOAT
  {
    .elementSize = 12U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R32G32B32A32_UINT
  {
    .elementSize = 16U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R32G32B32A32_SINT
  {
    .elementSize = 16U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R32G32B32A32_SFLOAT
  {
    .elementSize = 16U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R64_UINT
  {
    .elementSize = 8U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R64_SINT
  {
    .elementSize = 8U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R64_SFLOAT
  {
    .elementSize = 8U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R64G64_UINT
  {
    .elementSize = 16U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R64G64_SINT
  {
    .elementSize = 16U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R64G64_SFLOAT
  {
    .elementSize = 16U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R64G64B64_UINT
  {
    .elementSize = 24U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R64G64B64_SINT
  {
    .elementSize = 24U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R64G64B64_SFLOAT
  {
    .elementSize = 24U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_R64G64B64A64_UINT
  {
    .elementSize = 32U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledUInt,
  },

  // VK_FORMAT_R64G64B64A64_SINT
  {
    .elementSize = 32U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kSampledSInt,
  },

  // VK_FORMAT_R64G64B64A64_SFLOAT
  {
    .elementSize = 32U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_B10G11R11_UFLOAT_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_E5B9G9R9_UFLOAT_PACK32
  {
    .elementSize = 4U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_D16_UNORM
  {
    .elementSize = 2U,
    .componentMask = 0U,
    .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
    .flags = {},
  },

  // VK_FORMAT_X8_D24_UNORM_PACK32
  {
    .elementSize = 4U,
    .componentMask = 0U,
    .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
    .flags = {},
  },

  // VK_FORMAT_D32_SFLOAT
  {
    .elementSize = 4U,
    .componentMask = 0U,
    .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
    .flags = {},
  },

  // VK_FORMAT_S8_UINT
  {
    .elementSize = 1U,
    .componentMask = 0U,
    .aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT,
    .flags = {},
  },

  // VK_FORMAT_D16_UNORM_S8_UINT
  {
    .elementSize = 4U,
    .componentMask = 0U,
    .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
    .flags = {},
  },

  // VK_FORMAT_D24_UNORM_S8_UINT
  {
    .elementSize = 4U,
    .componentMask = 0U,
    .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
    .flags = {},
  },

  // VK_FORMAT_D32_SFLOAT_S8_UINT
  {
    .elementSize = 8U,
    .componentMask = 0U,
    .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
    .flags = {},
  },

  // VK_FORMAT_BC1_RGB_UNORM_BLOCK
  {
    .elementSize = 8U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC1_RGB_SRGB_BLOCK
  {
    .elementSize = 8U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed | SwvkFormatFlag::kColorSpaceSrgb,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC1_RGBA_UNORM_BLOCK
  {
    .elementSize = 8U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC1_RGBA_SRGB_BLOCK
  {
    .elementSize = 8U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed | SwvkFormatFlag::kColorSpaceSrgb,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC2_UNORM_BLOCK
  {
    .elementSize = 16U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC2_SRGB_BLOCK
  {
    .elementSize = 16U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed | SwvkFormatFlag::kColorSpaceSrgb,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC3_UNORM_BLOCK
  {
    .elementSize = 16U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC3_SRGB_BLOCK
  {
    .elementSize = 16U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed | SwvkFormatFlag::kColorSpaceSrgb,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC4_UNORM_BLOCK
  {
    .elementSize = 8U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC4_SNORM_BLOCK
  {
    .elementSize = 8U,
    .componentMask = kR,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC5_UNORM_BLOCK
  {
    .elementSize = 16U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC5_SNORM_BLOCK
  {
    .elementSize = 16U,
    .componentMask = kRg,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC6H_UFLOAT_BLOCK
  {
    .elementSize = 16U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC6H_SFLOAT_BLOCK
  {
    .elementSize = 16U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC7_UNORM_BLOCK
  {
    .elementSize = 16U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_BC7_SRGB_BLOCK
  {
    .elementSize = 16U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed | SwvkFormatFlag::kColorSpaceSrgb,
    .blockSize = {.width = 4U, .height = 4U, .depth = 1U},
  },

  // VK_FORMAT_G8B8G8R8_422_UNORM_KHR
  {
    .elementSize = 4U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 2U, .height = 1U, .depth = 1U},
  },

  // VK_FORMAT_B8G8R8G8_422_UNORM_KHR
  {
    .elementSize = 4U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = SwvkFormatFlag::kBlockCompressed,
    .blockSize = {.width = 2U, .height = 1U, .depth = 1U},
  },

  // VK_FORMAT_A4R4G4B4_UNORM_PACK16
  {
    .elementSize = 2U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A4B4G4R4_UNORM_PACK16
  {
    .elementSize = 2U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM
  {
    .elementSize = 8U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT | VK_IMAGE_ASPECT_PLANE_2_BIT,
    .flags = SwvkFormatFlag::kMultiPlane,
    .blockSize = {.width = 1U, .height = 1U, .depth = 1U},
    .planes = {
      SwvkPlaneFormatInfo{.elementSize = 1U, .blockSize = {.width = 1U, .height = 1U}},
      SwvkPlaneFormatInfo{.elementSize = 1U, .blockSize = {.width = 2U, .height = 2U}},
      SwvkPlaneFormatInfo{.elementSize = 1U, .blockSize = {.width = 2U, .height = 2U}},
    },
  },

  // VK_FORMAT_G8_B8R8_2PLANE_420_UNORM
  {
    .elementSize = 6U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT,
    .flags = SwvkFormatFlag::kMultiPlane,
    .blockSize = {.width = 1U, .height = 1U, .depth = 1U},
    .planes = {
      SwvkPlaneFormatInfo{.elementSize = 1U, .blockSize = {.width = 1U, .height = 1U}},
      SwvkPlaneFormatInfo{.elementSize = 2U, .blockSize = {.width = 2U, .height = 2U}},
    },
  },

  // VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16
  {
    .elementSize = 12U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT,
    .flags = SwvkFormatFlag::kMultiPlane,
    .blockSize = {.width = 1U, .height = 1U, .depth = 1U},
    .planes = {
      SwvkPlaneFormatInfo{.elementSize = 2U, .blockSize = {.width = 1U, .height = 1U}},
      SwvkPlaneFormatInfo{.elementSize = 4U, .blockSize = {.width = 2U, .height = 2U}},
    },
  },

  // VK_FORMAT_G16_B16R16_2PLANE_420_UNORM
  {
    .elementSize = 12U,
    .componentMask = kRgb,
    .aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT,
    .flags = SwvkFormatFlag::kMultiPlane,
    .blockSize = {.width = 1U, .height = 1U, .depth = 1U},
    .planes = {
      SwvkPlaneFormatInfo{.elementSize = 2U, .blockSize = {.width = 1U, .height = 1U}},
      SwvkPlaneFormatInfo{.elementSize = 4U, .blockSize = {.width = 2U, .height = 2U}},
    },
  },

  // VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR
  {
    .elementSize = 2U,
    .componentMask = kRgba,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },

  // VK_FORMAT_A8_UNORM_KHR
  {
    .elementSize = 1U,
    .componentMask = kA,
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .flags = {},
  },
});
// clang-format on

auto lookupFormatInfoSlow(VkFormat format) noexcept -> const SwvkFormatInfo* {
  uint32t indexOffset = 0U;

  for (const FormatGroup& group : kFormatGroups) {
    if (format >= group.first && format <= group.last) {
      const uint32t Index = static_cast<uint32t>(format) - static_cast<uint32t>(group.first);
      return &dakt::span(kFormatInfos)[indexOffset + Index];
    }

    indexOffset += static_cast<uint32t>(group.last) - static_cast<uint32t>(group.first) + 1U;
  }

  return nullptr;
}

auto getLinearFormat(VkFormat format) noexcept -> VkFormat {
  static constexpr auto kLinearFormats = dakt::to_array<dakt::pair<VkFormat, VkFormat>>({
   {       VK_FORMAT_R8G8B8A8_SRGB,        VK_FORMAT_R8G8B8A8_UNORM},
   {       VK_FORMAT_B8G8R8A8_SRGB,        VK_FORMAT_B8G8R8A8_UNORM},
   {VK_FORMAT_A8B8G8R8_SRGB_PACK32, VK_FORMAT_A8B8G8R8_UNORM_PACK32},
  });

  for (const auto& [Srgb, Linear] : kLinearFormats) {
    if (format == Srgb) {
      return Linear;
    }
  }

  return format;
}

DAKTLIB_END_NAMESPACE_SWVK
