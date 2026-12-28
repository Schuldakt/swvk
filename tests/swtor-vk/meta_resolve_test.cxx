/// @file meta_resolve_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the views and pipelines that resolve images on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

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
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_resolve.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace meta                       = test::fake::meta;
using Model                          = test::fake::descriptor::Model;

using Key                            = SwvkMetaResolve::Key;

constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
constexpr VkImageAspectFlags kDepthStencil =
  VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

constexpr auto kModes = dakt::to_array<VkResolveModeFlagBits>({
 VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
 VK_RESOLVE_MODE_MIN_BIT,
 VK_RESOLVE_MODE_MAX_BIT,
 VK_RESOLVE_MODE_AVERAGE_BIT,
});

constexpr auto kViews =
  dakt::to_array<VkImageViewType>({VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY});

constexpr auto kSampleCounts = dakt::to_array<VkSampleCountFlagBits>(
  {VK_SAMPLE_COUNT_2_BIT, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_8_BIT});

auto makeKeys() -> dakt::vector<Key> {
  dakt::vector<Key> keys;

  for (const VkImageViewType View : kViews) {
    for (const VkSampleCountFlagBits Samples : kSampleCounts) {
      Key key;
      key.viewType = View;
      key.samples  = Samples;

      for (const VkResolveModeFlagBits Mode : kModes) {
        key.mode = Mode;

        for (const VkFormat Format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_D16_UNORM}) {
          key.format = Format;
          keys.push_back(key);
        }

        if (Mode != VK_RESOLVE_MODE_AVERAGE_BIT) {
          key.format = VK_FORMAT_R32_UINT;
          keys.push_back(key);
          key.format = VK_FORMAT_R16_SINT;
          keys.push_back(key);
        }

        // Depth, stencil, both, and only stencil bit by bit
        key.format = VK_FORMAT_D32_SFLOAT_S8_UINT;
        keys.push_back(key);

        if (Mode != VK_RESOLVE_MODE_AVERAGE_BIT) {
          key.modeStencil = Mode;
          keys.push_back(key);
          key.mode = VK_RESOLVE_MODE_NONE;
          keys.push_back(key);
          key.bitwiseStencil = VK_TRUE;
          keys.push_back(key);
        }

        key.modeStencil    = VK_RESOLVE_MODE_NONE;
        key.bitwiseStencil = VK_FALSE;
      }

      // Another sample than the first
      key.format      = VK_FORMAT_D32_SFLOAT_S8_UINT;
      key.mode        = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
      key.modeStencil = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
      key.sample      = static_cast<uint32t>(Samples) - 1U;
      keys.push_back(key);
    }
  }

  return keys;
}

void checkShaders(test::Checker& checker, const Key& key, VkPipeline pipeline) {
  const auto Vs = meta::codeOf(pipeline, VK_SHADER_STAGE_VERTEX_BIT);
  const auto Ps = meta::codeOf(pipeline, VK_SHADER_STAGE_FRAGMENT_BIT);

  const bool bDepth =
    key.format
    == VK_FORMAT_D16_UNORM
    || (key.format == VK_FORMAT_D32_SFLOAT_S8_UINT && key.mode != VK_RESOLVE_MODE_NONE);
  const bool bStencil = key.modeStencil != VK_RESOLVE_MODE_NONE;

  checker.check(meta::hasBuiltIn(Vs, spv::BuiltInLayer)
                  == (key.viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY),
                "only arrays need a layer");
  checker.check(meta::hasBuiltIn(Ps, spv::BuiltInFragDepth) == bDepth, "depth output");
  checker.check(meta::hasBuiltIn(Ps, spv::BuiltInFragStencilRefEXT)
                  == (bStencil && key.bitwiseStencil == VK_FALSE),
                "stencil output");
  checker.check((meta::countOps(Ps, spv::OpDemoteToHelperInvocation) != 0U)
                  == (key.bitwiseStencil != VK_FALSE),
                "stencil bits are written by not discarding");

  // Sample 0 is all that is needed of it
  const usize Aspects  = bDepth && bStencil ? 2U : 1U;
  const auto  Mode     = bStencil && !bDepth ? key.modeStencil : key.mode;
  const usize Loads    = Mode == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT ? 1U : key.samples;
  const usize Expected = Loads * Aspects;
  checker.check(meta::countOps(Ps, spv::OpImageFetch) == Expected, "loaded samples");
  checker.check(meta::hasName(Ps, "resolve_stencil") == bStencil, "function of an aspect");
}

void checkPipelines(test::Checker& checker, Model model) {
  constexpr uint32t      kPushSize = 24U;

  const Rc<SwvkDevice>   Device    = meta::makeDevice(model);
  SwvkMetaResolveObjects objects(Device.ptr());

  for (const Key& key : makeKeys()) {
    const SwvkMetaResolve  Meta = objects.getPipeline(key);

    meta::ExpectedPipeline expected;

    switch (key.format) {
      case VK_FORMAT_D32_SFLOAT_S8_UINT:
        expected.stencilFormat  = key.format;
        expected.writesStencil  = key.modeStencil != VK_RESOLVE_MODE_NONE;
        expected.dynamicStencil = key.bitwiseStencil != VK_FALSE;
        [[fallthrough]];
      case VK_FORMAT_D16_UNORM:
        expected.depthFormat = key.format;
        expected.writesDepth = key.mode != VK_RESOLVE_MODE_NONE;
        break;
      default: expected.colorFormats = {key.format}; break;
    }

    meta::checkGraphics(checker, Meta.pipeline, expected);
    checkShaders(checker, key, Meta.pipeline);

    if (model == Model::kLegacy) {
      const SwvkDescriptorSetLayoutBinding Binding(
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT);
      meta::checkLayout(
        checker, Meta.layout, false, kPushSize, kStages, dakt::array{Binding, Binding});
    }
  }
}

auto createImage(SwvkDevice& device, VkImageType type, VkFormat format, VkImageUsageFlags usage)
  -> Rc<SwvkImage> {
  constexpr uint32t   kSize = 16U;

  SwvkImageCreateInfo info;
  info.type        = type;
  info.format      = format;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = {.width = kSize, .height = kSize, .depth = 1U};
  info.numLayers   = type == VK_IMAGE_TYPE_3D ? 1U : 4U;
  info.mipLevels   = 3U;
  info.usage       = usage;
  info.stages      = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  info.access      = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  info.layout      = VK_IMAGE_LAYOUT_GENERAL;

  if (type == VK_IMAGE_TYPE_3D) {
    info.flags        = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    info.extent.depth = kSize;
  }

  return device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

/// @returns Whether a view has this type, usage and these aspects of the given subresources
auto isView(const Rc<SwvkImageView>&        view,
            VkImageViewType                 type,
            VkImageUsageFlags               usage,
            VkImageAspectFlags              aspects,
            const VkImageSubresourceLayers& layers) -> bool {
  const SwvkImageViewKey& info = view->info();
  return info.viewType
         == type
         && info.usage
         == usage
         && info.aspects
         == aspects
         && info.mipIndex
         == layers.mipLevel
         && info.mipCount
         == 1U
         && info.layerIndex
         == layers.baseArrayLayer
         && info.layerCount
         == layers.layerCount;
}

void checkViews(test::Checker& checker) {
  constexpr VkImageUsageFlags kColorUsage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
  constexpr VkImageUsageFlags kDepthUsage =
    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  constexpr VkFormat   kColor = VK_FORMAT_R8G8B8A8_UNORM;
  constexpr VkFormat   kDepth = VK_FORMAT_D32_SFLOAT_S8_UINT;

  const Rc<SwvkDevice> Device = meta::makeDevice();
  const Rc<SwvkImage>  Color  = createImage(*Device, VK_IMAGE_TYPE_2D, kColor, kColorUsage);
  const Rc<SwvkImage>  Volume = createImage(*Device, VK_IMAGE_TYPE_3D, kColor, kColorUsage);
  const Rc<SwvkImage>  Depth  = createImage(*Device, VK_IMAGE_TYPE_2D, kDepth, kDepthUsage);

  constexpr VkImageSubresourceLayers kFirst = {
   .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = 1U, .baseArrayLayer = 2U, .layerCount = 1U};
  constexpr VkImageSubresourceLayers kSecond = {
   .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = 2U, .baseArrayLayer = 1U, .layerCount = 3U};

  {
    const SwvkMetaResolveViews Views(
      *Color, kFirst, kColor, *Color, kSecond, kColor, VK_SHADER_STAGE_FRAGMENT_BIT);
    checker.check(isView(Views.dstView,
                         VK_IMAGE_VIEW_TYPE_2D,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT,
                         kFirst),
                  "a render target");
    checker.check(isView(Views.srcView,
                         VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                         VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT,
                         kSecond),
                  "a sampled image with layers");
    checker.check(Views.srcStencilView == nullptr, "color has no stencil");
  }

  {
    const SwvkMetaResolveViews Views(
      *Color, kFirst, kColor, *Color, kSecond, kColor, VK_SHADER_STAGE_COMPUTE_BIT);
    checker.check(Views.dstView->info().usage == VK_IMAGE_USAGE_STORAGE_BIT, "a storage image");
  }

  VkImageSubresourceLayers depthLayers = kSecond;
  depthLayers.aspectMask               = kDepthStencil;

  {
    const SwvkMetaResolveViews Views(
      *Depth, depthLayers, kDepth, *Depth, depthLayers, kDepth, VK_SHADER_STAGE_FRAGMENT_BIT);
    constexpr VkImageUsageFlags kSampled = VK_IMAGE_USAGE_SAMPLED_BIT;
    checker.check(isView(Views.dstView,
                         VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                         kDepthStencil,
                         depthLayers),
                  "a depth-stencil attachment");
    checker.check(isView(Views.srcView,
                         VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                         kSampled,
                         VK_IMAGE_ASPECT_DEPTH_BIT,
                         depthLayers)
                    && isView(Views.srcStencilView,
                              VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                              kSampled,
                              VK_IMAGE_ASPECT_STENCIL_BIT,
                              depthLayers),
                  "a shader reads depth and stencil through two views");
  }

  {
    const SwvkMetaResolveViews Views(*Depth, depthLayers, kDepth, *Depth, depthLayers, kDepth, 0U);
    checker.check(isView(Views.srcView,
                         VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                         kDepthStencil,
                         depthLayers)
                    && Views.srcStencilView
                    == nullptr,
                  "without a shader, the source is an attachment");
  }

  {
    depthLayers.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    const SwvkMetaResolveViews Views(
      *Depth, depthLayers, kDepth, *Depth, depthLayers, kDepth, VK_SHADER_STAGE_FRAGMENT_BIT);
    checker.check(Views.srcView
                    == Views.srcStencilView
                    && Views.srcView->info().aspects
                    == VK_IMAGE_ASPECT_STENCIL_BIT,
                  "no view is without aspects");
  }

  checker.check(
    SwvkMetaResolveViews::viewType(*Volume, kFirst, VK_IMAGE_USAGE_SAMPLED_BIT)
      == VK_IMAGE_VIEW_TYPE_3D
      && SwvkMetaResolveViews::viewType(*Volume, kFirst, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
      == VK_IMAGE_VIEW_TYPE_2D_ARRAY
      && SwvkMetaResolveViews::viewType(*Volume, kFirst, 0U)
      == VK_IMAGE_VIEW_TYPE_3D,
    "render targets of 3D images are arrays");
}

void run(test::Checker& checker) {
  meta::install();
  const meta::ShaderDump Dump("swvk_meta_resolve_test");

  for (const Model Used : {Model::kLegacy, Model::kBuffer, Model::kHeap}) {
    checkPipelines(checker, Used);
  }

  checker.check(Dump.has("meta_vs_resolve_2d_r8g8b8a8_unorm_x4_color_avg")
                  && Dump.has("meta_ps_resolve_2d_array_d16_unorm_x2_depth_min")
                  && Dump.has("meta_ps_resolve_2d_d32_sfloat_s8_uint_x8_depth_none_stencil_max")
                  && Dump.has("meta_ps_resolve_2d_d32_sfloat_s8_uint_x8_depth_sz_stencil_sz"),
                "names of the shaders");

  checkViews(checker);

  const dakt::vector<Key> Keys = makeKeys();
  meta::checkCache<SwvkMetaResolveObjects, Key>(checker, Keys);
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
