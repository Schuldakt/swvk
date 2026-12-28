/// @file context_resolve_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the load operations and draws of resolves, which pixels do not show everywhere
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_image.hxx>
#include <support/fake_vulkan_renderpass.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                = test::fake::renderpass;
namespace cmd                 = test::fake::cmd;

constexpr uint32t    kLayers  = 2U;

constexpr auto       kNone    = VK_RESOLVE_MODE_NONE;
constexpr auto       kZero    = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
constexpr auto       kAverage = VK_RESOLVE_MODE_AVERAGE_BIT;

constexpr VkExtent3D kExtent  = {.width = 64U, .height = 32U, .depth = 1U};

[[nodiscard]] auto   createImage(SwvkDevice& device, VkFormat format, VkSampleCountFlagBits samples)
  -> Rc<SwvkImage> {
  constexpr dakt::array kColorFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
  const bool            bColor        = format == kColorFormats[0U];

  SwvkImageCreateInfo   info;
  info.format      = format;
  info.sampleCount = samples;
  info.extent      = kExtent;
  info.numLayers   = kLayers;
  info.mipLevels   = 1U;
  info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT;
  info.stages      = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access      = VK_ACCESS_SHADER_READ_BIT;

  if (bColor) {
    info.flags       |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    info.viewFormats  = kColorFormats;
    info.usage       |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.stages      |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    info.access      |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    info.layout       = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  } else {
    info.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    info.stages |=
      VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    info.access |=
      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    info.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  }

  return device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

/// @returns Number of draws in the command buffer of a render pass
[[nodiscard]] auto countDraws(const fake::Pass& pass) -> ptrdifft {
  return dakt::ranges::count_if(
    cmd::commandsOf(pass.commands),
    [](const dakt::string& line) -> bool { return line.starts_with("Draw("); });
}

/// @returns What a resolve records
[[nodiscard]] auto record(test::Checker&             checker,
                          const fake::DeviceOptions& options,
                          VkFormat                   format,
                          VkResolveModeFlagBits      mode,
                          VkResolveModeFlagBits      stencilMode,
                          VkFormat resolveFormat = VK_FORMAT_UNDEFINED) -> fake::Pass {
  const Rc<SwvkDevice>  Device  = fake::createDevice(options);
  const Rc<SwvkContext> Context = makeRc<SwvkContext>(Device);
  Context->beginRecording(Device->createCommandList());

  const Rc<SwvkImage> Src          = createImage(*Device, format, VK_SAMPLE_COUNT_4_BIT);
  const Rc<SwvkImage> Dst          = createImage(*Device, format, VK_SAMPLE_COUNT_1_BIT);

  VkImageResolve      region       = {};
  region.srcSubresource.aspectMask = Src->formatInfo()->aspectMask;
  region.srcSubresource.layerCount = kLayers;
  region.dstSubresource            = region.srcSubresource;
  region.extent                    = kExtent;
  const test::context::Access Private(*Context);
  Private.flags().clr(SwvkContextFlag::kGpDirtyPipeline);

  // A mode for an aspect that is not in the region does nothing
  VkImageResolve other             = region;
  other.srcSubresource.aspectMask &= ~VkImageAspectFlags{VK_IMAGE_ASPECT_STENCIL_BIT};
  Context->resolveImage(Dst, Src, other, format, kNone, kZero);
  checker.check(fake::state().passes.empty(), "nothing to resolve");

  Context->resolveImage(Dst,
                        Src,
                        region,
                        resolveFormat == VK_FORMAT_UNDEFINED ? format : resolveFormat,
                        mode,
                        stencilMode);

  checker.check(fake::state().passes.size() == 1U, "one render pass");
  fake::Pass result = fake::state().passes.at(0U);
  checker.check(Private.flags().test(SwvkContextFlag::kGpDirtyPipeline)
                  == (countDraws(result) != 0),
                "a pipeline of the context has to be bound again after a shader");

  Device->submitCommandList(Context->endRecording(nullptr), 0U);
  Device->waitForIdle();
  checker.check(cmd::state().errors == 0, "Vulkan is used correctly");
  return result;
}

[[nodiscard]] auto hasOps(const fake::Attachment& attachment,
                          VkAttachmentLoadOp      loadOp,
                          VkAttachmentStoreOp     storeOp) -> bool {
  return attachment.loadOp == loadOp && attachment.storeOp == storeOp;
}

/// @brief Resolves with a shader, since the fake driver has no resolve modes for depth
void checkShader(test::Checker& checker, bool separateAccess) {
  constexpr VkFormat  kFormat      = VK_FORMAT_D24_UNORM_S8_UINT;
  constexpr auto      kStore       = VK_ATTACHMENT_STORE_OP_STORE;
  constexpr ptrdifft  kStencilBits = 8;

  fake::DeviceOptions options;
  options.maintenance7   = separateAccess;

  const auto KeepLoad    = separateAccess ? VK_ATTACHMENT_LOAD_OP_NONE : VK_ATTACHMENT_LOAD_OP_LOAD;
  const auto KeepStore   = separateAccess ? VK_ATTACHMENT_STORE_OP_NONE : kStore;

  const fake::Pass Depth = record(checker, options, kFormat, kAverage, kNone);
  checker.check(hasOps(Depth.depth, VK_ATTACHMENT_LOAD_OP_DONT_CARE, kStore)
                  && hasOps(Depth.stencil, KeepLoad, KeepStore)
                  && Depth.layers
                  == kLayers,
                "only depth");

  // Without a way to export stencil from a shader, it is written bit by bit and starts at 0
  const fake::Pass Stencil = record(checker, options, kFormat, kNone, kZero);
  checker.check(hasOps(Stencil.depth, KeepLoad, KeepStore)
                  && hasOps(Stencil.stencil, VK_ATTACHMENT_LOAD_OP_CLEAR, kStore)
                  && Stencil.stencil.clearValue
                  == dakt::array<uint32t, 4U>{},
                "only stencil");

  const fake::Pass Both = record(checker, options, kFormat, kAverage, kZero);
  checker.check(hasOps(Both.depth, VK_ATTACHMENT_LOAD_OP_DONT_CARE, kStore)
                  && hasOps(Both.stencil, VK_ATTACHMENT_LOAD_OP_CLEAR, kStore)
                  && countDraws(Both)
                  == ptrdifft{kLayers}
                  * (kStencilBits + 1),
                "both aspects");
}

/// @brief Resolves a color image with a resolve attachment
void checkAttachment(test::Checker& checker) {
  const fake::Pass Color = record(checker, {}, VK_FORMAT_R8G8B8A8_UNORM, kAverage, kNone);

  checker.check(
    Color.colors.size()
      == 1U
      && hasOps(Color.colors[0U], VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_NONE)
      && Color.colors[0U].resolveMode
      == kAverage
      && Color.colors[0U].resolveView
      != VK_NULL_HANDLE
      && !Color.hasDepth
      && Color.layers
      == kLayers
      && countDraws(Color)
      == 0,
    "a color image");
}

/// @returns The format of a view that was created
[[nodiscard]] auto formatOf(VkImageView view) -> VkFormat {
  VkFormat result = VK_FORMAT_UNDEFINED;

  // The driver uses handles again, and the last view with this one is the right one
  for (const auto& created : test::fake::image::state().views) {
    result = created.handle == view ? created.info.format : result;
  }

  return result;
}

/// @brief Averages linear light of images in a linear format, as the Direct3D 9 frontend does
void checkLinearLight(test::Checker& checker) {
  constexpr VkFormat kFormat          = VK_FORMAT_R8G8B8A8_UNORM;
  constexpr VkFormat kSrgb            = VK_FORMAT_R8G8B8A8_SRGB;
  constexpr uint32t  kVersion         = 621U << 22U;
  constexpr uint32t  kOldNvidia       = kVersion | (46U << 14U);
  constexpr uint32t  kNewNvidia       = kVersion | (47U << 14U);

  const auto         IsSrgbAttachment = [](const fake::Pass& pass) -> bool {
    return countDraws(pass)
           == 0
           && pass.colors.size()
           == 1U
           && pass.colors[0U].resolveMode
           == kAverage
           && formatOf(pass.colors[0U].view)
           == kSrgb
           && formatOf(pass.colors[0U].resolveView)
           == kSrgb;
  };

  const fake::Pass Plain = record(checker, {}, kFormat, kAverage, kNone, kSrgb);
  checker.check(IsSrgbAttachment(Plain) && !Plain.colors[0U].flags.has_value(),
                "a resolve attachment with sRGB views");

  // The flag is only there if the result depends on it. See needsTransferFunctionFlag.
  const fake::Pass Default =
    record(checker,
           {.maintenance10 = true, .appliesTransfer = true, .controlsTransfer = true},
           kFormat,
           kAverage,
           kNone,
           kSrgb);
  checker.check(IsSrgbAttachment(Default) && !Default.colors[0U].flags.has_value(),
                "the driver averages linear light by itself");

  const fake::Pass OnRequest = record(
    checker, {.maintenance10 = true, .controlsTransfer = true}, kFormat, kAverage, kNone, kSrgb);
  checker.check(IsSrgbAttachment(OnRequest)
                  && OnRequest.colors[0U].flags
                  == VK_RENDERING_ATTACHMENT_RESOLVE_ENABLE_TRANSFER_FUNCTION_BIT_KHR,
                "the driver has to be asked");

  const fake::Pass Old =
    record(checker,
           {.driver = VK_DRIVER_ID_NVIDIA_PROPRIETARY, .driverVersion = kOldNvidia},
           kFormat,
           kAverage,
           kNone,
           kSrgb);
  checker.check(countDraws(Old) == ptrdifft{kLayers} && formatOf(Old.colors.at(0U).view) == kSrgb,
                "a shader on Nvidia drivers that were not tested");

  const fake::Pass New =
    record(checker,
           {.driver = VK_DRIVER_ID_NVIDIA_PROPRIETARY, .driverVersion = kNewNvidia},
           kFormat,
           kAverage,
           kNone,
           kSrgb);
  checker.check(IsSrgbAttachment(New), "a resolve attachment on newer ones");
}

VKAPI_ATTR auto VKAPI_CALL createPipelines(VkDevice /*device*/,
                                           VkPipelineCache /*cache*/,
                                           uint32t count,
                                           const VkGraphicsPipelineCreateInfo* /*infos*/,
                                           const VkAllocationCallbacks* /*allocator*/,
                                           VkPipeline* pipelines) -> VkResult {
  dakt::ranges::fill(dakt::span(pipelines, count), cmd::makeHandle<VkPipeline>(1U));
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroyPipeline(VkDevice /*device*/,
                                           VkPipeline /*pipeline*/,
                                           const VkAllocationCallbacks* /*allocator*/) {
}

void run(test::Checker& checker) {
  using util::functionCast;

  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {"vkCreateGraphicsPipelines",functionCast<PFN_vkVoidFunction>(&createPipelines)                                },
   {        "vkDestroyPipeline", functionCast<PFN_vkVoidFunction>(&destroyPipeline)},
   {        "vkCreateImageView",
    functionCast<PFN_vkVoidFunction>(&test::fake::image::detail::createImageView)  },
  }));
  fake::install();

  checkShader(checker, false);
  checkShader(checker, true);
  checkAttachment(checker);
  checkLinearLight(checker);

  checker.check(cmd::isClean(), "nothing is left");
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
