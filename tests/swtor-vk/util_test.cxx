/// @file util_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the image, mapping and blending helpers of the backend
///
/// Every function was compared with the DXVK implementation on millions of random inputs when
/// it was ported. This test keeps the documented behavior.
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <span>
#include <string_view>

#include <support/check.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/renderpass.hxx>
#include <swtor-vk/util.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr VkExtent3D kBlock4 = {.width = 4U, .height = 4U, .depth = 1U};

/// @brief Extent, block and data size helpers
void checkExtents(test::Checker& checker) {
  constexpr VkExtent3D kImage      = {.width = 10U, .height = 6U, .depth = 1U};
  constexpr VkExtent3D kCount      = {.width = 3U, .height = 2U, .depth = 1U};
  constexpr VkExtent3D kBlockArea  = {.width = 12U, .height = 8U, .depth = 1U};
  constexpr VkExtent3D kLarge      = {.width = 256U, .height = 64U, .depth = 1U};
  constexpr VkExtent3D kLargeMip3  = {.width = 32U, .height = 8U, .depth = 1U};
  constexpr VkExtent3D kChroma     = {.width = 128U, .height = 32U, .depth = 1U};
  constexpr VkExtent3D kOnePixel   = {.width = 1U, .height = 1U, .depth = 1U};
  constexpr VkOffset3D kAligned    = {.x = 8, .y = 4, .z = 0};
  constexpr VkOffset3D kUnaligned  = {.x = 6, .y = 4, .z = 0};
  constexpr VkExtent3D kEdge       = {.width = 2U, .height = 2U, .depth = 1U};
  constexpr uint32t    kMipCount   = 9U;
  constexpr uint32t    kFarLevel   = 20U;
  constexpr uint32t    kPixels     = 60U;
  // 60 pixels of 4 bytes, 6 blocks of 8 bytes, and 256x64 luma plus half as much chroma
  constexpr VkDeviceSize kRgbaSize = 240U;
  constexpr VkDeviceSize kBc1Size  = 48U;
  constexpr VkDeviceSize kNv12Size = 24'576U;

  checker.check(util::computeMipLevelCount(kLarge) == kMipCount, "computeMipLevelCount");
  checker.check(util::computeMipLevelCount(kOnePixel) == 1U, "one pixel has one mip level");
  checker.check(util::computeMipLevelCount({}) == 0U, "an empty image has no mip level");
  checker.check(util::computeMipLevelExtent(kLarge, 3U) == kLargeMip3, "computeMipLevelExtent");
  checker.check(util::computeMipLevelExtent(kLarge, kFarLevel) == kOnePixel,
                "computeMipLevelExtent never goes below one pixel");

  const VkExtent3D Chroma = util::computeMipLevelExtent(
    kLarge, 0U, VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, VK_IMAGE_ASPECT_PLANE_1_BIT);
  checker.check(Chroma == kChroma, "the chroma plane of a 4:2:0 format is half the size");

  const VkExtent3D Count = util::computeBlockCount(kImage, kBlock4);
  checker.check(Count == kCount, "block count rounds up");
  checker.check(util::computeBlockExtent(Count, kBlock4) == kBlockArea, "computeBlockExtent");
  checker.check(util::flattenImageExtent(kImage) == kPixels, "flattenImageExtent");

  checker.check(util::isBlockAligned(kAligned, kBlock4), "an offset on a block boundary");
  checker.check(!util::isBlockAligned(kUnaligned, kBlock4), "an offset inside a block");
  checker.check(util::isBlockAligned(kAligned, kEdge, kBlock4, kImage),
                "a partial block is aligned at the edge of the image");
  checker.check(!util::isBlockAligned({}, kEdge, kBlock4, kImage),
                "a partial block is not aligned elsewhere");
  checker.check(util::snapExtent3D(kAligned, kBlock4, kImage) == kEdge, "snapExtent3D");
  checker.check(util::minExtent3D(kImage, kBlock4) == kBlock4, "minExtent3D");

  checker.check(util::computeImageDataSize(VK_FORMAT_R8G8B8A8_UNORM, kImage) == kRgbaSize,
                "data size of a plain format");
  checker.check(util::computeImageDataSize(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, kImage) == kBc1Size,
                "data size of a block-compressed format");
  checker.check(util::computeImageDataSize(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, kLarge) == kNv12Size,
                "data size of a multi-plane format");
}

/// @brief Copying image data between row pitches
void checkPacking(test::Checker& checker) {
  constexpr usize kRowBytes                         = 4U;
  constexpr usize kRowPitch                         = 6U;
  constexpr usize kRows                             = 3U;
  constexpr auto  kFiller                           = dakt::byte{0xEEU};

  // Three rows of four bytes with two bytes of padding each
  dakt::array<dakt::byte, kRowPitch * kRows> source = {};
  const dakt::span                           Source(source);

  for (usize i = 0U; i < Source.size(); i++) {
    Source[i] = (i % kRowPitch) < kRowBytes ? static_cast<dakt::byte>(i) : kFiller;
  }

  const VkExtent3D Extent = {.width = kRowBytes, .height = kRows, .depth = 1U};

  dakt::array<dakt::byte, kRowBytes * kRows> packed = {};
  util::packImageData(packed, source, Extent, 1U, kRowPitch, kRowPitch * kRows);

  checker.check(!dakt::ranges::contains(packed, kFiller), "packImageData drops the row padding");
  checker.check(packed[kRowBytes] == dakt::byte{kRowPitch}, "the second row follows the first");

  dakt::array<dakt::byte, kRowBytes * kRows> repacked = {};
  util::packImageData(repacked,
                      source,
                      kRowPitch,
                      kRowPitch * kRows,
                      0U,
                      0U,
                      VK_IMAGE_TYPE_2D,
                      Extent,
                      1U,
                      lookupFormatInfo(VK_FORMAT_R8_UNORM),
                      VK_IMAGE_ASPECT_COLOR_BIT);

  checker.check(repacked == packed, "a destination pitch of 0 means tightly packed");
}

void checkMappings(test::Checker& checker) {
  constexpr VkComponentMapping kIdentity = {};
  constexpr VkComponentMapping kBgra     = {
   .r = VK_COMPONENT_SWIZZLE_B,
   .g = VK_COMPONENT_SWIZZLE_G,
   .b = VK_COMPONENT_SWIZZLE_R,
   .a = VK_COMPONENT_SWIZZLE_A,
  };
  constexpr VkComponentMapping kAlphaFromRed = {
   .r = VK_COMPONENT_SWIZZLE_ZERO,
   .g = VK_COMPONENT_SWIZZLE_ZERO,
   .b = VK_COMPONENT_SWIZZLE_ZERO,
   .a = VK_COMPONENT_SWIZZLE_R,
  };

  checker.check(util::isIdentityMapping(kIdentity) && !util::isIdentityMapping(kBgra),
                "isIdentityMapping");
  checker.check(util::remapComponentMask(VK_COLOR_COMPONENT_R_BIT, kBgra)
                  == VK_COLOR_COMPONENT_B_BIT
                  && util::remapComponentMask(VK_COLOR_COMPONENT_R_BIT, kAlphaFromRed)
                  == VK_COLOR_COMPONENT_A_BIT,
                "remapComponentMask");

  const VkComponentMapping Inverted = util::invertComponentMapping(kAlphaFromRed);
  checker.check(Inverted.r
                  == VK_COMPONENT_SWIZZLE_A
                  && Inverted.g
                  == VK_COMPONENT_SWIZZLE_ZERO
                  && Inverted.a
                  == VK_COMPONENT_SWIZZLE_ZERO,
                "invertComponentMapping maps the component back");

  const VkComponentMapping Resolved = util::resolveSrcComponentMapping(kBgra, kIdentity);
  checker.check(Resolved.r == VK_COMPONENT_SWIZZLE_IDENTITY, "resolveSrcComponentMapping");

  const auto Color = dakt::bit_cast<VkClearColorValue>(dakt::array<uint32t, 4>{1U, 2U, 3U, 4U});
  checker.check(dakt::bit_cast<dakt::array<uint32t, 4>>(util::swizzleClearColor(Color, kBgra))
                  == dakt::array<uint32t, 4>{3U, 2U, 1U, 4U},
                "swizzleClearColor");
}

void checkBlending(test::Checker& checker) {
  checker.check(util::remapAlphaToColorBlendFactor(VK_BLEND_FACTOR_SRC_ALPHA)
                  == VK_BLEND_FACTOR_SRC_COLOR
                  && util::remapAlphaToColorBlendFactor(VK_BLEND_FACTOR_CONSTANT_COLOR)
                  == VK_BLEND_FACTOR_CONSTANT_ALPHA
                  && util::remapAlphaToColorBlendFactor(VK_BLEND_FACTOR_ZERO)
                  == VK_BLEND_FACTOR_ZERO,
                "remapAlphaToColorBlendFactor");
  checker.check(util::isBlendConstantBlendFactor(VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA)
                  && !util::isBlendConstantBlendFactor(VK_BLEND_FACTOR_SRC_ALPHA)
                  && util::isDualSourceBlendFactor(VK_BLEND_FACTOR_SRC1_COLOR)
                  && !util::isDualSourceBlendFactor(VK_BLEND_FACTOR_SRC_COLOR),
                "blend factor classes");

  checker.check(util::pipelineStages(VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT)
                  == (VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT)
                  && util::pipelineStages(VK_SHADER_STAGE_COMPUTE_BIT)
                  == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                  && util::shaderStages(VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT)
                  == VK_SHADER_STAGE_GEOMETRY_BIT,
                "shader stages map to pipeline stages and back");

  // The first standard location of four-sample MSAA
  constexpr float                kCenter = 0.5F;
  constexpr float                kFirstX = 0.375F;
  constexpr float                kFirstY = 0.125F;

  const VkSampleLocationsInfoEXT Centered =
    util::setupSampleLocations(VK_SAMPLE_COUNT_4_BIT, VK_TRUE);
  const VkSampleLocationsInfoEXT Standard =
    util::setupSampleLocations(VK_SAMPLE_COUNT_4_BIT, VK_FALSE);

  checker.check(Centered.sampleLocationsCount == 4U && Centered.pSampleLocations->x == kCenter,
                "centered sample locations");
  checker.check(Standard.pSampleLocations->x == kFirstX && Standard.pSampleLocations->y == kFirstY,
                "standard sample locations");
  checker.check(Standard.sType == VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT, "structure type");
}

void checkEncoding(test::Checker& checker) {
  constexpr uint32t kBits5    = 5U;
  constexpr uint32t kBits8    = 8U;
  constexpr uint32t kMax5     = 31U;
  constexpr uint32t kHalf8    = 128U;
  constexpr uint32t kMinus127 = 0xFFFF'FF81U;
  constexpr uint32t kWhite565 = 0xFFFFU;
  constexpr uint32t kOpaque4  = 0xFFFF'FFFFU;
  constexpr float   kTooLarge = 7.0F;
  constexpr float   kMidpoint = 0.5F;

  checker.check(util::computeUnorm(1.0F, kBits5)
                  == kMax5
                  && util::computeUnorm(kTooLarge, kBits5)
                  == kMax5
                  && util::computeUnorm(-1.0F, kBits5)
                  == 0U
                  && util::computeUnorm(kMidpoint, kBits8)
                  == kHalf8,
                "computeUnorm clamps and rounds");
  checker.check(
    util::computeSnorm(-1.0F, kBits8) == kMinus127 && util::computeSnorm(0.0F, kBits8) == 0U,
    "computeSnorm is sign-extended");

  using Words = dakt::array<uint32t, 4>;
  const auto White =
    dakt::bit_cast<VkClearColorValue>(dakt::array<float, 4>{1.0F, 1.0F, 1.0F, 1.0F});

  checker.check(
    dakt::bit_cast<Words>(util::encodeClearBlockValue(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, White))
      == Words{kWhite565, 0U, 0U, 0U},
    "BC1 block of one color");
  checker.check(dakt::bit_cast<Words>(util::encodeClearBlockValue(VK_FORMAT_BC2_UNORM_BLOCK, White))
                  == Words{kOpaque4, kOpaque4, kWhite565, 0U},
                "BC2 block: explicit alpha, then the color");
  checker.check(dakt::bit_cast<Words>(util::encodeClearBlockValue(VK_FORMAT_R8G8B8A8_UNORM, White))
                  == dakt::bit_cast<Words>(White),
                "other formats keep the color");
}

void checkTypes(test::Checker& checker) {
  constexpr dakt::array<uint32t, 2> kCode = {1U, 2U};

  auto label       = vk::makeStruct<VkDebugUtilsLabelEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT);
  label.pLabelName = "pass";
  dakt::ranges::fill(label.color, 1.0F);

  const util::SwvkDebugLabel Label(label, util::SwvkDebugLabelType::kInternalRenderPass);
  const VkDebugUtilsLabelEXT Copy = Label.get();

  checker.check(dakt::string_view(Copy.pLabelName)
                  == "pass"
                  && Copy.pLabelName
                  != label.pLabelName
                  && dakt::ranges::all_of(Copy.color, [](float c) -> bool { return c == 1.0F; })
                  && Label.type()
                  == util::SwvkDebugLabelType::kInternalRenderPass,
                "a debug label owns its text");

  const util::SwvkBuiltInShaderStage Stage(kCode);
  checker.check(Stage.size()
                  == sizeof(kCode)
                  && Stage.spec
                  == nullptr
                  && util::SwvkBuiltInShaderStage().size()
                  == 0U,
                "built-in shader stage");

  const SwvkRenderPassOps Ops;
  checker.check(Ops.depthOps.loadOpD
                  == VK_ATTACHMENT_LOAD_OP_DONT_CARE
                  && dakt::ranges::all_of(Ops.colorOps,
                                          [](const SwvkColorAttachmentOps& ops) -> bool {
                                            return ops.loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                                          }),
                "render pass ops default to not loading anything");
}

auto run() -> int {
  test::Checker checker;

  checkExtents(checker);
  checkPacking(checker);
  checkMappings(checker);
  checkBlending(checker);
  checkEncoding(checker);
  checkTypes(checker);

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
