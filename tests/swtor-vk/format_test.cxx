/// @file format_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Spot-checks the format table
///
/// The whole table was compared entry for entry with the DXVK table when it was generated. This
/// test keeps representative entries of each kind and the lookup of formats outside the core
/// range.
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>

#include <support/check.hxx>
#include <swtor-vk/format.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr VkColorComponentFlags kRgba        = VK_COLOR_COMPONENT_R_BIT
                                               | VK_COLOR_COMPONENT_G_BIT
                                               | VK_COLOR_COMPONENT_B_BIT
                                               | VK_COLOR_COMPONENT_A_BIT;

constexpr VkDeviceSize          kBlockBytes  = 16U;
constexpr VkDeviceSize          kDepthBytes  = 4U;
constexpr VkDeviceSize          kNv12Bytes   = 6U;
constexpr VkExtent3D            kBlockExtent = {.width = 4U, .height = 4U, .depth = 1U};
constexpr VkExtent3D            kPixelExtent = {.width = 1U, .height = 1U, .depth = 1U};

void                            checkEntries(test::Checker& checker) {
  const SwvkFormatInfo* pUndefined = lookupFormatInfo(VK_FORMAT_UNDEFINED);
  checker.check(
    pUndefined != nullptr && pUndefined->elementSize == 0U && pUndefined->aspectMask == 0U,
    "the undefined format has an empty entry");

  const SwvkFormatInfo* pRgba = lookupFormatInfo(VK_FORMAT_R8G8B8A8_UNORM);
  checker.check(pRgba
                  != nullptr
                  && pRgba->elementSize
                  == 4U
                  && pRgba->componentMask
                  == kRgba
                  && pRgba->aspectMask
                  == VK_IMAGE_ASPECT_COLOR_BIT
                  && pRgba->flags.isClear()
                  && pRgba->blockSize
                  == kPixelExtent,
                "plain color format");

  const SwvkFormatInfo* pSrgb = lookupFormatInfo(VK_FORMAT_B8G8R8A8_SRGB);
  checker.check(
    pSrgb != nullptr && pSrgb->flags == SwvkFormatFlags(SwvkFormatFlag::kColorSpaceSrgb),
    "sRGB format");

  const SwvkFormatInfo* pUint = lookupFormatInfo(VK_FORMAT_R32_UINT);
  checker.check(
    pUint != nullptr && pUint->flags.test(SwvkFormatFlag::kSampledUInt) && pUint->elementSize == 4U,
    "integer format");

  const SwvkFormatInfo* pDepth = lookupFormatInfo(VK_FORMAT_D24_UNORM_S8_UINT);
  checker.check(pDepth
                  != nullptr
                  && pDepth->elementSize
                  == kDepthBytes
                  && pDepth->componentMask
                  == 0U
                  && pDepth->aspectMask
                  == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT),
                "depth-stencil format");

  const SwvkFormatInfo* pBc3 = lookupFormatInfo(VK_FORMAT_BC3_SRGB_BLOCK);
  checker.check(pBc3
                  != nullptr
                  && pBc3->elementSize
                  == kBlockBytes
                  && pBc3->blockSize
                  == kBlockExtent
                  && pBc3->flags
                  == (SwvkFormatFlag::kBlockCompressed | SwvkFormatFlag::kColorSpaceSrgb),
                "block-compressed sRGB format");
  checker.check(lookupFormatInfo(VK_FORMAT_BC7_SRGB_BLOCK) != nullptr,
                "the last format of the core range");
}

void checkExtendedFormats(test::Checker& checker) {
  const SwvkFormatInfo* pNv12 = lookupFormatInfo(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM);
  checker.check(pNv12
                  != nullptr
                  && pNv12->elementSize
                  == kNv12Bytes
                  && pNv12->flags.test(SwvkFormatFlag::kMultiPlane)
                  && pNv12->aspectMask
                  == (VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT)
                  && pNv12->planes[0].elementSize
                  == 1U
                  && pNv12->planes[1].elementSize
                  == 2U
                  && pNv12->planes[1].blockSize
                  == VkExtent2D{.width = 2U, .height = 2U},
                "two-plane format outside the core range");

  checker.check(lookupFormatInfo(VK_FORMAT_A4R4G4B4_UNORM_PACK16)
                  != nullptr
                  && lookupFormatInfo(VK_FORMAT_A8_UNORM)
                  != nullptr
                  && lookupFormatInfo(VK_FORMAT_A8_UNORM)->componentMask
                  == VK_COLOR_COMPONENT_A_BIT,
                "packed and alpha-only extension formats");

  checker.check(lookupFormatInfo(VK_FORMAT_ASTC_4x4_UNORM_BLOCK)
                  == nullptr
                  && lookupFormatInfo(VK_FORMAT_G8_B8_R8_3PLANE_444_UNORM)
                  == nullptr,
                "formats that are not in the table");
}

void checkHelpers(test::Checker& checker) {
  checker.check(getDefaultResolveMode(VK_FORMAT_R8G8B8A8_UNORM)
                  == VK_RESOLVE_MODE_AVERAGE_BIT
                  && getDefaultResolveMode(VK_FORMAT_R16G16B16A16_SFLOAT)
                  == VK_RESOLVE_MODE_AVERAGE_BIT,
                "color formats resolve by averaging");
  checker.check(getDefaultResolveMode(VK_FORMAT_D32_SFLOAT)
                  == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT
                  && getDefaultResolveMode(VK_FORMAT_R8_SINT)
                  == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT
                  && getDefaultResolveMode(VK_FORMAT_R8_UINT)
                  == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
                "depth and integer formats resolve to the first sample");

  checker.check(getLinearFormat(VK_FORMAT_R8G8B8A8_SRGB)
                  == VK_FORMAT_R8G8B8A8_UNORM
                  && getLinearFormat(VK_FORMAT_B8G8R8A8_SRGB)
                  == VK_FORMAT_B8G8R8A8_UNORM
                  && getLinearFormat(VK_FORMAT_A8B8G8R8_SRGB_PACK32)
                  == VK_FORMAT_A8B8G8R8_UNORM_PACK32,
                "sRGB formats map to their linear formats");
  checker.check(getLinearFormat(VK_FORMAT_BC1_RGBA_SRGB_BLOCK)
                  == VK_FORMAT_BC1_RGBA_SRGB_BLOCK
                  && getLinearFormat(VK_FORMAT_R8G8B8A8_UNORM)
                  == VK_FORMAT_R8G8B8A8_UNORM,
                "other formats map to themselves");
}

auto run() -> int {
  test::Checker checker;

  checkEntries(checker);
  checkExtendedFormats(checker);
  checkHelpers(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
