/// @file meta_mipgen_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the views and pipelines that generate mip maps on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iterator>
#include <string_view>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_meta.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_mipgen.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shaders/mipgen_comp.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace meta             = test::fake::meta;
using Model                = test::fake::descriptor::Model;

constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;

/// @brief A format and its size in the shared memory of the shader
struct FormatCase {
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32t  dwords = 0U;
};

constexpr auto kFormats = dakt::to_array<FormatCase>({
 {                .format = VK_FORMAT_R8_UNORM, .dwords = 1U},
 {              .format = VK_FORMAT_R8G8_SNORM, .dwords = 1U},
 {          .format = VK_FORMAT_B8G8R8A8_UNORM, .dwords = 1U},
 {.format = VK_FORMAT_A2R10G10B10_UNORM_PACK32, .dwords = 1U},
 {     .format = VK_FORMAT_R16G16B16A16_SFLOAT, .dwords = 2U},
 {     .format = VK_FORMAT_R32G32B32A32_SFLOAT, .dwords = 4U},
});

void           checkPipelines(test::Checker& checker, Model model) {
  constexpr uint32t            kPushSize = 16U;
  constexpr VkShaderStageFlags kStage    = VK_SHADER_STAGE_COMPUTE_BIT;

  const Rc<SwvkDevice>         Device    = meta::makeDevice(model);
  SwvkMetaMipGenObjects        objects(Device.ptr());

  for (const FormatCase& format : kFormats) {
    const SwvkMetaMipGenPipeline Meta   = objects.getPipeline(format.format);
    const auto&                  record = test::fake::pipeline::recordOf(Meta.pipeline);

    checker.check(record.bindPoint
                    == VK_PIPELINE_BIND_POINT_COMPUTE
                    && record.layout
                    == Meta.layout->getPipelineLayout()
                    && Meta.mipsPerStep
                    == SwvkMetaMipGenObjects::kMipCount,
                  "a compute pipeline");
    checker.check(dakt::ranges::equal(meta::codeOf(Meta.pipeline, VK_SHADER_STAGE_COMPUTE_BIT),
                                      shaders::kMipgenComp),
                  "the checked-in shader");
    checker.check(record.stages[0U].second
                    == test::fake::pipeline::SpecConstants{
                      {0U, static_cast<uint32t>(format.format)},
                      {1U, format.dwords},
    },
                  "specialization constants of a format");

    if (model == Model::kLegacy) {
      meta::checkLayout(
        checker,
        Meta.layout,
        true,
        kPushSize,
        kStage,
        dakt::array{SwvkDescriptorSetLayoutBinding(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, kStage),
                    SwvkDescriptorSetLayoutBinding(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                                   2U * SwvkMetaMipGenObjects::kMipCount,
                                                   kStage)});
    }
  }
}

/// @returns Whether a new device with the state of the fake driver supports a format
auto isSupported(VkFormat format, VkDriverId driverId = VK_DRIVER_ID_NVIDIA_PROPRIETARY) -> bool {
  const Rc<SwvkDevice>  Device = meta::makeDevice(Model::kLegacy, driverId);
  SwvkMetaMipGenObjects objects(Device.ptr());

  const bool            bResult = objects.checkFormatSupport(format);
  // The second answer comes from the cache
  return bResult && objects.checkFormatSupport(format);
}

void checkSupport(test::Checker& checker) {
  constexpr VkFormat kLarge  = VK_FORMAT_R32G32B32A32_SFLOAT;
  constexpr uint32t  kTexels = 4'096U;

  checker.check(isSupported(kFormat) && isSupported(kLarge), "formats that the shader knows");
  checker.check(!isSupported(VK_FORMAT_R8G8B8A8_SRGB)
                  && !isSupported(VK_FORMAT_R32_UINT)
                  && !isSupported(VK_FORMAT_BC1_RGBA_UNORM_BLOCK)
                  && !isSupported(VK_FORMAT_D32_SFLOAT),
                "formats that the shader does not know");
  checker.check(!isSupported(kFormat, VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS),
                "drivers on which blits are preferred");

  for (const VkFormatFeatureFlagBits2 Missing :
       {VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT,
        VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT}) {
    meta::state().formatFeatures = ~Missing;
    checker.check(!isSupported(kFormat), "a format without a required feature");
  }

  meta::state()               = {};
  meta::state().shaderFloat16 = false;
  checker.check(!isSupported(kFormat), "a device without 16-bit floats");

  meta::state()                = {};
  meta::state().uniformControl = false;
  checker.check(!isSupported(kFormat), "a device without uniform control flow in subgroups");

  meta::state()              = {};
  meta::state().sharedMemory = kTexels;
  checker.check(isSupported(kFormat) && !isSupported(kLarge), "limited by shared memory");

  meta::state().sharedMemory = kTexels - 1U;
  checker.check(!isSupported(kFormat), "too little shared memory");
  meta::state() = {};
}

/// @brief The part of an image that gets mip maps
struct ViewCase {
    VkImageType type       = VK_IMAGE_TYPE_2D;
    VkExtent3D  extent     = {};
    uint32t     layerIndex = 0U;
    uint32t     layerCount = 1U;
    uint32t     mipIndex   = 0U;
    uint32t     mipCount   = 1U;
};

void checkViews(test::Checker&      checker,
                SwvkDevice&         device,
                const ViewCase&     view,
                VkPipelineBindPoint bindPoint) {
  const bool          bVolume  = view.type == VK_IMAGE_TYPE_3D;
  const bool          bCompute = bindPoint == VK_PIPELINE_BIND_POINT_COMPUTE;

  SwvkImageCreateInfo info;
  info.type        = view.type;
  info.format      = kFormat;
  info.flags       = bVolume ? VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT : VkImageCreateFlags{0U};
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = view.extent;
  info.numLayers   = bVolume ? 1U : view.layerIndex + view.layerCount;
  info.mipLevels   = view.mipIndex + view.mipCount;
  info.usage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
  info.stages               = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  info.access               = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  info.layout               = VK_IMAGE_LAYOUT_GENERAL;

  const Rc<SwvkImage> Image = device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  SwvkImageViewKey    key;
  key.viewType   = bVolume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  key.format     = kFormat;
  key.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
  key.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
  key.mipIndex   = static_cast<uint8t>(view.mipIndex);
  key.mipCount   = static_cast<uint8t>(view.mipCount);
  key.layerIndex = static_cast<uint16t>(view.layerIndex);
  key.layerCount = static_cast<uint16t>(view.layerCount);

  const SwvkMetaMipGenViews Views(Image->createView(key), bindPoint);

  checker.check(
    Views.getPassCount() == view.mipCount - 1U && Views.getSrcViewType() == key.viewType,
    "one pass per level below the first");

  for (uint32t pass = 0U; pass < Views.getPassCount(); pass++) {
    const SwvkImageViewKey& src    = Views.getSrcView(pass)->info();
    const SwvkImageViewKey& dst    = Views.getDstView(pass)->info();
    VkExtent3D              extent = Image->mipLevelExtent(view.mipIndex + pass + 1U);
    extent.depth                   = bVolume ? extent.depth : view.layerCount;

    checker.check(Views.computePassExtent(pass) == extent, "size of a pass");
    checker.check(src.viewType
                    == key.viewType
                    && src.usage
                    == VK_IMAGE_USAGE_SAMPLED_BIT
                    && src.mipIndex
                    == view.mipIndex
                    + pass
                    && src.mipCount
                    == 1U
                    && src.layerIndex
                    == view.layerIndex
                    && src.layerCount
                    == view.layerCount,
                  "the source is the level above");
    checker.check(
      dst.viewType
        == VK_IMAGE_VIEW_TYPE_2D_ARRAY
        && dst.usage
        == (bCompute ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
        && dst.layout
        == (bCompute ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
        && dst.mipIndex
        == view.mipIndex
        + pass
        + 1U
        && dst.mipCount
        == 1U
        && dst.layerIndex
        == (bVolume ? 0U : view.layerIndex)
        && dst.layerCount
        == extent.depth,
      "the destination has a layer per slice");
  }
}

void run(test::Checker& checker) {
  meta::install();

  for (const Model Used : {Model::kLegacy, Model::kBuffer, Model::kHeap}) {
    checkPipelines(checker, Used);
  }

  checkSupport(checker);

  constexpr auto       kViews = dakt::to_array<ViewCase>({
   {.extent     = {.width = 100U, .height = 30U, .depth = 1U},
    .layerIndex = 2U,
    .layerCount = 3U,
    .mipIndex   = 1U,
    .mipCount   = 6U},
   {.extent = {.width = 16U, .height = 16U, .depth = 1U}, .mipCount = 1U},
   {.type = VK_IMAGE_TYPE_3D, .extent = {.width = 16U, .height = 8U, .depth = 32U}, .mipCount = 6U},
  });

  const Rc<SwvkDevice> Device = meta::makeDevice();

  for (const ViewCase& view : kViews) {
    checkViews(checker, *Device, view, VK_PIPELINE_BIND_POINT_GRAPHICS);
    checkViews(checker, *Device, view, VK_PIPELINE_BIND_POINT_COMPUTE);
  }

  dakt::vector<VkFormat> formats;
  dakt::ranges::transform(kFormats, dakt::back_inserter(formats), &FormatCase::format);
  meta::checkCache<SwvkMetaMipGenObjects, VkFormat>(checker, formats);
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
