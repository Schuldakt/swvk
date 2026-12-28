/// @file meta_blit_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the pipelines that blit images on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/include.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_meta.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/meta_blit.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace meta                        = test::fake::meta;
using Model                           = test::fake::descriptor::Model;

using Key                             = SwvkMetaBlit::Key;
using Mode                            = SwvkMetaBlitResolveMode;

constexpr VkShaderStageFlags kStages  = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

constexpr auto               kViews   = dakt::to_array<VkImageViewType>({
 VK_IMAGE_VIEW_TYPE_1D,
 VK_IMAGE_VIEW_TYPE_1D_ARRAY,
 VK_IMAGE_VIEW_TYPE_2D,
 VK_IMAGE_VIEW_TYPE_2D_ARRAY,
 VK_IMAGE_VIEW_TYPE_3D,
});

constexpr auto               kFormats = dakt::to_array<VkFormat>({
 VK_FORMAT_B8G8R8A8_UNORM,
 VK_FORMAT_R16_SFLOAT,
 VK_FORMAT_D32_SFLOAT,
 VK_FORMAT_D24_UNORM_S8_UINT,
});

constexpr auto               kSampleCounts = dakt::to_array<VkSampleCountFlagBits>({
 VK_SAMPLE_COUNT_1_BIT,
 VK_SAMPLE_COUNT_2_BIT,
 VK_SAMPLE_COUNT_4_BIT,
 VK_SAMPLE_COUNT_8_BIT,
 VK_SAMPLE_COUNT_16_BIT,
});

/// @returns Every key that the context can come up with for these formats
auto makeKeys() -> dakt::vector<Key> {
  dakt::vector<Key> keys;

  for (const VkFormat Format : kFormats) {
    for (const VkSampleCountFlagBits Dst : kSampleCounts) {
      for (const VkImageViewType View : kViews) {
        keys.push_back({.srcViewType = View, .dstFormat = Format, .dstSamples = Dst});
      }

      for (const VkSampleCountFlagBits Src : dakt::span(kSampleCounts).subspan(1U)) {
        for (const Mode Used : {Mode::kFilterNearest, Mode::kFilterLinear, Mode::kResolveAverage}) {
          keys.push_back({.srcViewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                          .dstFormat   = Format,
                          .dstSamples  = Dst,
                          .srcSamples  = Src,
                          .resolveMode = Used});
        }
      }
    }
  }

  return keys;
}

void checkShaders(test::Checker& checker, const Key& key, VkPipeline pipeline) {
  const auto Vs            = meta::codeOf(pipeline, VK_SHADER_STAGE_VERTEX_BIT);
  const auto Ps            = meta::codeOf(pipeline, VK_SHADER_STAGE_FRAGMENT_BIT);

  const bool bMultisampled = key.srcSamples != VK_SAMPLE_COUNT_1_BIT;
  const bool bVolume       = key.srcViewType == VK_IMAGE_VIEW_TYPE_3D;
  const bool bDepth =
    key.dstFormat == VK_FORMAT_D32_SFLOAT || key.dstFormat == VK_FORMAT_D24_UNORM_S8_UINT;

  checker.check(meta::hasBuiltIn(Vs, spv::BuiltInLayer), "the vertex shader selects the layer");
  checker.check(meta::hasBuiltIn(Vs, spv::BuiltInInstanceIndex) == bVolume,
                "layers of 3D images are instances");
  checker.check((meta::countOps(Vs, spv::OpImageQuerySizeLod) != 0U) == !bMultisampled,
                "only the sampler needs normalized coordinates");
  checker.check(meta::hasBuiltIn(Ps, spv::BuiltInFragDepth) == bDepth, "depth output");
  checker.check((meta::countOps(Ps, spv::OpImageSampleExplicitLod) == 1U) == !bMultisampled,
                "images without multisampling are sampled");

  // A resolve is unrolled, and the filters are a loop
  const bool    bResolve = bMultisampled && key.resolveMode == Mode::kResolveAverage;
  const uint32t Samples =
    bResolve
      ? dakt::max(1U, static_cast<uint32t>(key.srcSamples) / static_cast<uint32t>(key.dstSamples))
      : 1U;
  checker.check(meta::countOps(Ps, spv::OpImageFetch) == (bMultisampled ? Samples : 0U),
                "loads of a multisampled image");
  checker.check((meta::countOps(Ps, spv::OpLoopMerge) != 0U) == (bMultisampled && !bResolve),
                "loop of a filter");
  checker.check(meta::hasBuiltIn(Ps, spv::BuiltInSampleId)
                  == (bResolve && key.dstSamples != VK_SAMPLE_COUNT_1_BIT),
                "only a partial resolve runs once per sample");
}

void checkPipelines(test::Checker& checker, Model model) {
  constexpr uint32t    kPushSize = 36U;

  const Rc<SwvkDevice> Device    = meta::makeDevice(model);
  SwvkMetaBlitObjects  objects(Device.ptr());

  for (const Key& key : makeKeys()) {
    const SwvkMetaBlit     Meta = objects.getPipeline(key);

    meta::ExpectedPipeline expected;
    expected.samples = key.dstSamples;

    switch (key.dstFormat) {
      case VK_FORMAT_D24_UNORM_S8_UINT:
        // The default state writes what the attachment has
        expected.stencilFormat = key.dstFormat;
        expected.writesStencil = true;
        expected.compareMask   = ~0U;
        expected.writeMask     = ~0U;
        expected.reference     = 0U;
        [[fallthrough]];
      case VK_FORMAT_D32_SFLOAT:
        expected.depthFormat = key.dstFormat;
        expected.writesDepth = true;
        break;
      default: expected.colorFormats = {key.dstFormat}; break;
    }

    meta::checkGraphics(checker, Meta.pipeline, expected);
    checkShaders(checker, key, Meta.pipeline);

    if (model == Model::kLegacy) {
      meta::checkLayout(
        checker,
        Meta.layout,
        true,
        kPushSize,
        kStages,
        dakt::array{SwvkDescriptorSetLayoutBinding(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, kStages)});
    }
  }
}

void run(test::Checker& checker) {
  meta::install();
  const meta::ShaderDump Dump("swvk_meta_blit_test");

  for (const Model Used : {Model::kLegacy, Model::kBuffer, Model::kHeap}) {
    checkPipelines(checker, Used);
  }

  checker.check(Dump.has("meta_vs_blit_3d_r16_sfloat")
                  && Dump.has("meta_ps_blit_2d_d32_sfloat_msx4")
                  && Dump.has("meta_ps_blit_2d_array_b8g8r8a8_unorm_msx2")
                  && Dump.has("meta_ps_blit_2d_array_b8g8r8a8_unorm_msx2_msx8_resolve")
                  && Dump.has("meta_ps_blit_2d_array_b8g8r8a8_unorm_msx8_nearest")
                  && Dump.has("meta_ps_blit_2d_array_b8g8r8a8_unorm_msx8_linear"),
                "names of the shaders");

  const dakt::vector<Key> Keys = makeKeys();
  meta::checkCache<SwvkMetaBlitObjects, Key>(checker, Keys);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::swvk::run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
