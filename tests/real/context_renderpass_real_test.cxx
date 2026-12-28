/// @file context_renderpass_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the render passes of the context on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/context_recording.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/renderpass.hxx>
#include <swtor-vk/shaders/dummy_frag.hxx>
#include <swtor-vk/shaders/present_vert.hxx>
#include <swtor-vk/util.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::context::Access;
using test::context::kSysmem;
using test::context::kVidmem;
using test::context::Recording;
using test::context::Sequence;
using test::real::RealDevice;
using Words                                  = dakt::vector<uint32t>;

constexpr uint32t               kSize        = 16U;
constexpr uint32t               kTexels      = kSize * kSize;
constexpr uint32t               kWordSize    = sizeof(uint32t);
constexpr uint32t               kMips        = 2U;
constexpr uint32t               kLayers      = 2U;
constexpr VkSampleCountFlagBits kSamples     = VK_SAMPLE_COUNT_4_BIT;

constexpr VkFormat              kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat              kDepthFormat = VK_FORMAT_D24_UNORM_S8_UINT;

constexpr VkImageAspectFlags    kColor       = VK_IMAGE_ASPECT_COLOR_BIT;
constexpr VkImageAspectFlags    kDepth       = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr VkImageAspectFlags    kStencil     = VK_IMAGE_ASPECT_STENCIL_BIT;

/// Clear values are multiples of 1/255, which both formats can represent
constexpr uint32t kMaxValue                  = 255U;
/// Depth of 1/255
constexpr uint32t  kDepthStep                = 0xFFFFFFU / kMaxValue;

[[nodiscard]] auto isTiler(const SwvkDevice& device) noexcept -> bool {
  return device.perfHints().preferRenderPassOps;
}

[[nodiscard]] auto isUnified(const SwvkDevice& device) noexcept -> bool {
  return device.features().khrUnifiedImageLayouts.unifiedImageLayouts != VK_FALSE;
}

[[nodiscard]] auto aspectsOf(VkFormat format) noexcept -> VkImageAspectFlags {
  return format == kDepthFormat ? kDepth | kStencil : kColor;
}

/// @brief What an image is created with
struct ImageOptions {
    VkFormat              format  = kColorFormat;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    uint32t               mips    = 1U;
    uint32t               layers  = 1U;
    VkImageUsageFlags     usage   = 0U;
    VkImageLayout         layout  = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
};

/// @returns A render target that shaders can read, which is its regular layout
auto createImage(SwvkDevice& device, const ImageOptions& options) -> Rc<SwvkImage> {
  const bool          bDepth = options.format == kDepthFormat;

  SwvkImageCreateInfo info;
  info.format      = options.format;
  info.sampleCount = options.samples;
  info.extent      = {.width = kSize, .height = kSize, .depth = 1U};
  info.numLayers   = options.layers;
  info.mipLevels   = options.mips;
  info.usage =
    options.usage
    | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
    | VK_IMAGE_USAGE_SAMPLED_BIT
    | (bDepth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT
                | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  info.access =
    VK_ACCESS_TRANSFER_READ_BIT
    | VK_ACCESS_SHADER_READ_BIT
    | (bDepth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                  | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
              : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
  info.layout = options.layout;
  return device.createImage(info, kVidmem);
}

/// @returns A view of some layers for rendering
auto createView(SwvkImage&    image,
                uint32t       mip    = 0U,
                uint32t       layer  = 0U,
                uint32t       layers = 1U,
                VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED) -> Rc<SwvkImageView> {
  const bool       bDepth = image.info().format == kDepthFormat;

  SwvkImageViewKey key;
  key.viewType = layers > 1U ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
  key.usage =
    bDepth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  key.format     = image.info().format;
  key.layout     = bDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                          : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  key.aspects    = aspectsOf(key.format);
  key.mipIndex   = static_cast<uint8t>(mip);
  key.mipCount   = 1U;
  key.layerIndex = static_cast<uint16t>(layer);
  key.layerCount = static_cast<uint16t>(layers);

  if (layout != VK_IMAGE_LAYOUT_UNDEFINED) {
    key.layout = layout;
  }

  return image.createView(key);
}

[[nodiscard]] auto toUnorm(uint32t value) noexcept -> float {
  return static_cast<float>(value) / static_cast<float>(kMaxValue);
}

/// @returns A color with the value in all components
[[nodiscard]] auto clearColor(uint32t value) noexcept -> VkClearColorValue {
  const float fValue = toUnorm(value);
  return dakt::bit_cast<VkClearColorValue>(dakt::array{fValue, fValue, fValue, fValue});
}

[[nodiscard]] auto clearValue(VkImageAspectFlags aspects, uint32t value) noexcept -> VkClearValue {
  if (aspects == kColor) {
    return dakt::bit_cast<VkClearValue>(clearColor(value));
  }

  const VkClearDepthStencilValue DepthStencil = {.depth = toUnorm(value), .stencil = value};
  return dakt::bit_cast<VkClearValue>(dakt::array{DepthStencil, DepthStencil});
}

/// @brief Makes the next render pass begin with a clear, as the methods that defer clears do
void setClear(const Access& access, int32t color, VkImageAspectFlags aspects, uint32t value) {
  SwvkRenderPassOps& ops = access.om().renderPassOps;

  if (color >= 0) {
    ops.colorOps[static_cast<usize>(color)] = {.loadOp     = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                               .clearValue = clearColor(value)};
    return;
  }

  if ((aspects & kDepth) != 0U) {
    ops.depthOps.loadOpD          = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ops.depthOps.clearValue.depth = toUnorm(value);
  }

  if ((aspects & kStencil) != 0U) {
    ops.depthOps.loadOpS            = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ops.depthOps.clearValue.stencil = value;
  }
}

/// @brief Clears a part of an attachment inside of the active render pass
void clearInline(const Access&      access,
                 int32t             color,
                 VkImageAspectFlags aspects,
                 const VkRect2D&    rect,
                 uint32t            value) {
  SwvkOutputMergerState&  om         = access.om();

  const VkClearAttachment Attachment = {
   .aspectMask      = aspects,
   .colorAttachment = color < 0 ? 0U : static_cast<uint32t>(color),
   .clearValue      = clearValue(aspects, value),
  };
  const VkClearRect Rect = {
   .rect = rect, .baseArrayLayer = 0U, .layerCount = om.framebufferInfo.size().layers};

  om.adjustRenderArea(rect, true);

  if ((aspects & kColor) != 0U) {
    om.attachmentMask.trackColorWrite(static_cast<uint32t>(color));
  }

  if ((aspects & kDepth) != 0U) {
    om.attachmentMask.trackDepthWrite();
  }

  if ((aspects & kStencil) != 0U) {
    om.attachmentMask.trackStencilWrite();
  }

  access.list().cmdClearAttachments(
    SwvkCmdBuffer::kExecBuffer, dakt::span(&Attachment, 1U), dakt::span(&Rect, 1U));
}

/// @brief Clears an attachment that was not used yet, by changing the render pass that has begun
void clearHoisted(const Access& access, int32t color, VkImageAspectFlags aspects, uint32t value) {
  SwvkRenderingInfo& info  = access.om().renderingInfo;
  const auto         Hoist = [aspects, value](VkRenderingAttachmentInfo& attachment) -> void {
    attachment.loadOp     = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.clearValue = clearValue(aspects, value);
  };

  if (color >= 0) {
    Hoist(info.color[static_cast<usize>(color)]);
  }

  if ((aspects & kDepth) != 0U) {
    Hoist(info.depth);
  }

  if ((aspects & kStencil) != 0U) {
    Hoist(info.stencil);
  }
}

/// @brief Binds render targets and applies them, as a draw does
void bind(const Recording& recording, SwvkRenderTargets targets, VkImageAspectFlags loop = 0U) {
  recording->bindRenderTargets(dakt::move(targets), loop);
  Access(*recording).updateRenderTargets();
}

auto createReadBack(SwvkDevice& device) -> Rc<SwvkBuffer> {
  return device.createBuffer(
    {
     .size   = VkDeviceSize{kTexels} * kWordSize * 2U,
     .usage  = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
     .stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
     .access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT,
    },
    kSysmem);
}

/// @brief The value of every texel of one subresource. Stencil has its own, others are color or
///        depth.
struct Contents {
    dakt::array<uint32t, kTexels> values                                        = {};
    dakt::array<uint32t, kTexels> stencil                                       = {};

    [[nodiscard]] auto operator==(const Contents& other) const noexcept -> bool = default;

    /// @param aspects Aspects to change
    /// @param rect Texels to change
    /// @param width Width of the subresource
    /// @param value The new value
    void fill(VkImageAspectFlags aspects, const VkRect2D& rect, uint32t width, uint32t value) {
      for (uint32t y = 0U; y < rect.extent.height; y++) {
        for (uint32t x = 0U; x < rect.extent.width; x++) {
          const uint32t Index = ((static_cast<uint32t>(rect.offset.y) + y) * width)
                                + static_cast<uint32t>(rect.offset.x)
                                + x;

          if ((aspects & (kColor | kDepth)) != 0U) {
            values[Index] = value;
          }

          if ((aspects & kStencil) != 0U) {
            stencil[Index] = value;
          }
        }
      }
    }
};

/// A value that no clear has
constexpr uint32t kInvalid = ~0U;

/// @returns The copies that write a subresource to a buffer for @ref unpack
auto makeRegions(const SwvkBuffer& buffer, const SwvkImage& image, uint32t mip, uint32t layer)
  -> dakt::vector<VkBufferImageCopy2> {
  dakt::vector<VkBufferImageCopy2> regions;
  VkDeviceSize                     offset = 0U;

  for (const VkImageAspectFlags Aspect : {kColor, kDepth, kStencil}) {
    if ((aspectsOf(image.info().format) & Aspect) != 0U) {
      auto& region = regions.emplace_back(
        vk::makeStruct<VkBufferImageCopy2>(VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2));
      region.bufferOffset     = buffer.getSliceInfo().offset + offset;
      region.imageSubresource = {
       .aspectMask = Aspect, .mipLevel = mip, .baseArrayLayer = layer, .layerCount = 1U};
      region.imageExtent  = image.mipLevelExtent(mip);

      offset             += VkDeviceSize{kTexels} * kWordSize;
    }
  }

  return regions;
}

auto makeCopy(const SwvkBuffer&                       buffer,
              VkImage                                 image,
              VkImageLayout                           layout,
              const dakt::vector<VkBufferImageCopy2>& regions) -> VkCopyImageToBufferInfo2 {
  auto info =
    vk::makeStruct<VkCopyImageToBufferInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2);
  info.srcImage       = image;
  info.srcImageLayout = layout;
  info.dstBuffer      = buffer.getSliceInfo().buffer;
  info.regionCount    = static_cast<uint32t>(regions.size());
  info.pRegions       = regions.data();
  return info;
}

/// @returns What a buffer has after the copies
auto unpack(const SwvkBuffer& buffer, VkFormat format, VkExtent3D extent) -> Contents {
  constexpr uint32t kDepthMask  = 0xFFFFFFU;
  constexpr uint32t kReplicated = 0x01010101U;

  Words             words(usize{2U} * kTexels);
  dakt::memcpy(words.data(), buffer.mapPtr(0U), words.size() * kWordSize);

  // Copies of stencil have one byte per texel
  dakt::vector<uint8t> stencil(kTexels);
  dakt::memcpy(stencil.data(), buffer.mapPtr(VkDeviceSize{kTexels} * kWordSize), stencil.size());

  Contents contents;

  for (uint32t i = 0U; i < extent.width * extent.height; i++) {
    if (format == kDepthFormat) {
      // Rounding of the clear value may be off by one
      const uint32t Depth = words[i] & kDepthMask;
      const uint32t Value = (Depth + (kDepthStep / 2U)) / kDepthStep;
      const uint32t Exact = Value * kDepthStep;
      const bool    bNear = Depth <= Exact + 1U && Exact <= Depth + 1U;

      contents.values[i]  = bNear ? Value : kInvalid;
      contents.stencil[i] = stencil[i];
    } else {
      const uint32t Value = words[i] & kMaxValue;
      contents.values[i]  = words[i] == Value * kReplicated ? Value : kInvalid;
    }
  }

  return contents;
}

/// @brief Copies a subresource with commands in the list of the context
///
/// Synchronization of the image comes from the context alone.
/// @returns The buffer with the copy
auto copyInList(const Recording& recording, const Rc<SwvkImage>& image, uint32t mip, uint32t layer)
  -> Rc<SwvkBuffer> {
  const Rc<SwvkBuffer> Result  = createReadBack(recording.device());
  const auto           Default = image->info().layout;
  const auto           All     = image->getAvailableSubresources();
  const auto           Read    = image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

  recording->transformImage(image, All, Default, Read);

  SwvkCommandList& list = Access(*recording).list();
  list.track(image, SwvkAccess::kRead);
  list.track(Result, SwvkAccess::kWrite);

  const auto Regions = makeRegions(*Result, *image, mip, layer);
  list.cmdCopyImageToBuffer(SwvkCmdBuffer::kExecBuffer,
                            makeCopy(*Result, image->handle(), Read, Regions));

  // The context does not know about this command
  recording->emitGraphicsBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_ACCESS_TRANSFER_WRITE_BIT,
                                 image->info().stages | VK_PIPELINE_STAGE_HOST_BIT,
                                 VK_ACCESS_HOST_READ_BIT);
  recording->transformImage(image, All, Read, Default);
  return Result;
}

/// @brief Resolves a multisampled attachment, all of whose samples have to be equal in a texel
void resolveRaw(const vk::DeviceFn& vkd,
                VkCommandBuffer     commands,
                SwvkImageView&      src,
                VkImageLayout       srcLayout,
                SwvkImageView&      dst) {
  const bool bDepth = src.info().format == kDepthFormat;

  auto       attachment =
    vk::makeStruct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
  attachment.imageView   = src.handle();
  attachment.imageLayout = srcLayout;
  attachment.resolveMode = bDepth ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_AVERAGE_BIT;
  attachment.resolveImageView   = dst.handle();
  attachment.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
  attachment.loadOp             = VK_ATTACHMENT_LOAD_OP_LOAD;
  attachment.storeOp            = VK_ATTACHMENT_STORE_OP_STORE;

  auto info                     = vk::makeStruct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
  info.renderArea.extent        = {.width = kSize, .height = kSize};
  info.layerCount               = 1U;

  if (bDepth) {
    info.pDepthAttachment   = &attachment;
    info.pStencilAttachment = &attachment;
  } else {
    info.colorAttachmentCount = 1U;
    info.pColorAttachments    = &attachment;
  }

  vkd.vkCmdBeginRendering(commands, &info);
  vkd.vkCmdEndRendering(commands);
}

/// @brief Moves an image from one layout to another
void transitionRaw(const vk::DeviceFn& vkd,
                   VkCommandBuffer     commands,
                   const SwvkImage&    image,
                   VkImageLayout       from,
                   VkImageLayout       to) {
  auto barrier = vk::makeStruct<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
  barrier.srcStageMask        = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.srcAccessMask       = VK_ACCESS_2_MEMORY_WRITE_BIT;
  barrier.dstStageMask        = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.dstAccessMask       = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  barrier.oldLayout           = from;
  barrier.newLayout           = to;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image               = image.handle();
  barrier.subresourceRange    = image.getAvailableSubresources();

  auto depInfo                = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  depInfo.imageMemoryBarrierCount = 1U;
  depInfo.pImageMemoryBarriers    = &barrier;
  vkd.vkCmdPipelineBarrier2(commands, &depInfo);
}

/// @brief Reads a subresource after everything was submitted, without the context
auto readBack(SwvkDevice& device, SwvkImage& image, uint32t mip = 0U, uint32t layer = 0U)
  -> Contents {
  const Rc<SwvkBuffer>    Result       = createReadBack(device);
  const bool              bMultisample = image.info().sampleCount != VK_SAMPLE_COUNT_1_BIT;

  const Rc<SwvkImage>     Resolved     = createImage(device, {.format = image.info().format});
  const Rc<SwvkImageView> SrcView      = createView(image, mip, layer);
  const Rc<SwvkImageView> DstView      = createView(*Resolved);

  test::real::execute(device, [&](const vk::DeviceFn& vkd, VkCommandBuffer commands) -> void {
    VkImage       Source = image.handle();
    VkImageLayout layout = image.queryLayout(VkImageSubresource{
     .aspectMask = aspectsOf(image.info().format), .mipLevel = mip, .arrayLayer = layer});

    test::real::fullBarrier(vkd, commands);

    if (bMultisample) {
      transitionRaw(vkd, commands, *Resolved, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
      transitionRaw(vkd, commands, image, layout, VK_IMAGE_LAYOUT_GENERAL);
      resolveRaw(vkd, commands, *SrcView, VK_IMAGE_LAYOUT_GENERAL, *DstView);
      test::real::fullBarrier(vkd, commands);
      transitionRaw(vkd, commands, image, VK_IMAGE_LAYOUT_GENERAL, layout);

      Source = Resolved->handle();
    } else {
      // Subresources may differ, but not in the tests that read this way
      transitionRaw(vkd, commands, image, layout, VK_IMAGE_LAYOUT_GENERAL);
    }

    const auto Regions = makeRegions(*Result, image, mip, layer);
    const auto Copy    = makeCopy(*Result, Source, VK_IMAGE_LAYOUT_GENERAL, Regions);
    vkd.vkCmdCopyImageToBuffer2(commands, &Copy);
    test::real::fullBarrier(vkd, commands);

    if (!bMultisample) {
      transitionRaw(vkd, commands, image, VK_IMAGE_LAYOUT_GENERAL, layout);
    }
  });

  return unpack(*Result, image.info().format, image.mipLevelExtent(mip));
}

[[nodiscard]] constexpr auto fullRect(uint32t size = kSize) noexcept -> VkRect2D {
  return {
   .offset = {       .x = 0,         .y = 0},
     .extent = {.width = size, .height = size}
  };
}

/// The left half, as the game clears its shadow map
constexpr VkRect2D kLeftHalf = {
 .offset = {             .x = 0,          .y = 0},
 .extent = {.width = kSize / 2U, .height = kSize},
};

/// @returns A subresource that is cleared and then cleared again in part
auto contentsOf(uint32t first, uint32t second, VkImageAspectFlags aspects, const VkRect2D& rect)
  -> Contents {
  Contents contents;
  contents.fill(kColor | kStencil, fullRect(), kSize, first);
  contents.fill(aspects, rect, kSize, second);
  return contents;
}

/// @brief Clears at the beginning of a pass and in the middle of one, and passes that keep the
///        contents
/// @param checker Counts the checks
/// @param real The device
/// @param usage Further usage of a color target. Input attachments change the flags of the pass.
void checkClears(test::Checker& checker, const RealDevice& real, VkImageUsageFlags usage) {
  constexpr uint32t   kFirst  = 51U;
  constexpr uint32t   kSecond = 102U;
  constexpr uint32t   kThird  = 204U;

  Recording           context(real.device());
  SwvkDevice&         device = context.device();
  const Access        Pass   = Access(*context);

  const Rc<SwvkImage> Color  = createImage(device, {.usage = usage});
  const Rc<SwvkImage> Other  = createImage(device, {});
  const Rc<SwvkImage> Depth  = createImage(device, {.format = kDepthFormat});

  // With a gap between the color attachments
  SwvkRenderTargets targets;
  targets.color[0U].view = createView(*Color);
  targets.color[2U].view = createView(*Other);
  targets.depth.view     = createView(*Depth);
  bind(context, targets);

  setClear(Pass, 0, kColor, kFirst);
  setClear(Pass, 2, kColor, kFirst);
  setClear(Pass, -1, kDepth | kStencil, kFirst);
  Pass.beginRenderPass();
  checker.check(Pass.isActive(), "a render pass is active");

  // Binding the same targets again does not end it, since nothing has changed
  bind(context, SwvkRenderTargets(targets));
  checker.check(Pass.isActive(), "the same targets");
  Pass.endRenderPass(true);
  checker.check(!Pass.isActive() && Pass.flags().test(SwvkContextFlag::kGpRenderPassSuspended),
                "a suspended render pass");

  // Keeps the rest, also of an attachment that is not touched. What the last pass cleared is not
  // cleared again.
  Pass.beginRenderPass();
  clearInline(Pass, 0, kColor, kLeftHalf, kSecond);
  clearInline(Pass, -1, kDepth, kLeftHalf, kSecond);
  Pass.endRenderPass(false);
  checker.check(!Pass.flags().test(SwvkContextFlag::kGpRenderPassSuspended), "a finished pass");

  // Only stencil at the beginning
  setClear(Pass, -1, kStencil, kThird);
  Pass.beginRenderPass();
  Pass.endRenderPass(true);

  // Nothing at all
  Pass.beginRenderPass();
  Pass.endRenderPass(true);

  context.finish();

  Contents depth = contentsOf(kFirst, kSecond, kDepth, kLeftHalf);
  depth.fill(kStencil, fullRect(), kSize, kThird);

  Contents color = contentsOf(kFirst, kSecond, kColor, kLeftHalf);
  color.stencil.fill(0U);
  checker.check(readBack(device, *Color) == color, "a color target that is cleared in part");

  color.fill(kColor, fullRect(), kSize, kFirst);
  checker.check(readBack(device, *Other) == color, "a color target that is kept");
  checker.check(readBack(device, *Depth) == depth, "a depth target that is cleared in part");
}

/// @brief Layouts of attachments during, between and after render passes
void checkLayouts(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t   kValue = 153U;

  Recording           context(real.device());
  SwvkDevice&         device = context.device();
  const Access        Pass   = Access(*context);

  const Rc<SwvkImage> First  = createImage(device, {.mips = kMips, .layers = kLayers});
  const Rc<SwvkImage> Second = createImage(device, {.format = kDepthFormat});
  const auto          All    = First->getAvailableSubresources();
  const auto One    = VkImageSubresource{.aspectMask = kColor, .mipLevel = 1U, .arrayLayer = 1U};
  const auto Shadow = Second->getAvailableSubresources();

  const auto Rendered =
    isUnified(device) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  const auto Default =
    isUnified(device) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

  // So that all of it has a layout
  for (uint32t mip = 0U; mip < kMips; mip++) {
    SwvkRenderTargets targets;
    targets.color[0U].view = createView(*First, mip, 0U, kLayers);
    bind(context, dakt::move(targets));
    setClear(Pass, 0, kColor, kValue);
    Pass.beginRenderPass();
    clearInline(Pass, 0, kColor, fullRect(kSize >> mip), kValue);
  }

  Pass.endRenderPass(false);
  checker.check(First->queryLayout(All) == Default, "the regular layout after a pass");

  SwvkRenderTargets targets;
  targets.color[0U].view = createView(*First, 1U, 1U);
  bind(context, dakt::move(targets));
  Pass.beginRenderPass();
  checker.check(First->queryLayout(One) == Rendered, "the layout of an attachment");
  checker.check(
    First->queryLayout(VkImageSubresource{.aspectMask = kColor, .mipLevel = 1U, .arrayLayer = 0U})
      == Default,
    "other subresources can still be read");

  Pass.endRenderPass(true);
  checker.check(First->queryLayout(One) == Rendered, "a suspended pass changes nothing");

  // Another pass in between, after which shaders may read the first image
  targets            = SwvkRenderTargets();
  targets.depth.view = createView(*Second);
  bind(context, dakt::move(targets));
  setClear(Pass, -1, kDepth | kStencil, kValue);
  Pass.beginRenderPass();
  checker.check(First->queryLayout(All) == Default, "readable in the next pass");
  checker.check(Second->queryLayout(Shadow)
                  == (isUnified(device) ? VK_IMAGE_LAYOUT_GENERAL
                                        : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL),
                "the layout of a depth attachment");
  Pass.endRenderPass(true);

  // Read-only depth is the layout for shaders at the same time
  targets = SwvkRenderTargets();
  targets.depth.view =
    createView(*Second, 0U, 0U, 1U, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
  bind(context, dakt::move(targets));
  Pass.beginRenderPass();
  checker.check(Second->queryLayout(Shadow)
                  == (isUnified(device) ? VK_IMAGE_LAYOUT_GENERAL
                                        : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL),
                "the layout of a read-only depth attachment");
  Pass.endRenderPass(true);

  const Rc<SwvkBuffer> ColorCopy = copyInList(context, First, 1U, 1U);
  const Rc<SwvkBuffer> DepthCopy = copyInList(context, Second, 0U, 0U);
  checker.check(Second->queryLayout(Shadow) == Default, "the regular layout of a depth target");
  context.finish();

  Contents expected;
  expected.fill(kColor, fullRect(kSize / 2U), kSize / 2U, kValue);
  checker.check(unpack(*ColorCopy, kColorFormat, First->mipLevelExtent(1U)) == expected,
                "contents of a mip level and a layer");
  expected.fill(kDepth | kStencil, fullRect(), kSize, kValue);
  checker.check(unpack(*DepthCopy, kDepthFormat, Second->info().extent) == expected,
                "contents of a depth target that was read-only");
}

/// @brief Render targets that shaders read at the same time
void checkFeedbackLoop(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kFirst  = 17U;
  constexpr uint32t kSecond = 34U;

  SwvkDevice&       device  = *real.device();

  if (device.features().extAttachmentFeedbackLoopLayout.attachmentFeedbackLoopLayout == VK_FALSE) {
    return;
  }

  constexpr VkImageLayout kLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;

  Recording               context(real.device());
  const Access            Pass   = Access(*context);
  dakt::array             images = {
   createImage(device,
               {.usage = VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT, .layout = kLayout}),
   createImage(device,
               {.format = kDepthFormat,
                .usage  = VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT,
                .layout = kLayout}),
  };

  SwvkRenderTargets targets;
  targets.color[0U].view = createView(*images[0U]);
  targets.depth.view     = createView(*images[1U]);
  bind(context, targets, kColor | kDepth | kStencil);

  setClear(Pass, 0, kColor, kFirst);
  setClear(Pass, -1, kDepth | kStencil, kFirst);
  Pass.beginRenderPass();

  for (const Rc<SwvkImage>& image : images) {
    checker.check(image->queryLayout(image->getAvailableSubresources())
                    == (isUnified(device) ? VK_IMAGE_LAYOUT_GENERAL : kLayout),
                  "the layout of a feedback loop");
  }

  clearInline(Pass, 0, kColor, kLeftHalf, kSecond);

  // What the frontend does before a draw that reads what earlier ones have written
  context->emitGraphicsBarrier(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                               VK_ACCESS_SHADER_READ_BIT);
  checker.check(!Pass.isActive(), "the barrier ends the render pass");

  Pass.beginRenderPass();
  clearInline(Pass, -1, kStencil, kLeftHalf, kSecond);
  Pass.endRenderPass(false);
  context.finish();

  Contents color = contentsOf(kFirst, kSecond, kColor, kLeftHalf);
  color.stencil.fill(0U);
  checker.check(readBack(device, *images[0U]) == color, "color of a feedback loop");
  checker.check(readBack(device, *images[1U]) == contentsOf(kFirst, kSecond, kStencil, kLeftHalf),
                "depth of a feedback loop");
}

/// @brief A set of modes for the depth and the stencil aspect
struct ResolveModes {
    VkResolveModeFlagBits depth   = VK_RESOLVE_MODE_NONE;
    VkResolveModeFlagBits stencil = VK_RESOLVE_MODE_NONE;
};

/// @returns The combinations that the driver can resolve in a render pass
auto resolveModes(const SwvkDevice& device) -> dakt::vector<ResolveModes> {
  const auto&                properties = device.properties().vk12;
  dakt::vector<ResolveModes> modes      = {
   {.depth = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, .stencil = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT},
  };

  if (properties.independentResolveNone != VK_FALSE) {
    modes.push_back({.depth = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT});
    modes.push_back({.stencil = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT});
  }

  // This is the resolve of the game
  if (properties.independentResolve
      != VK_FALSE
      && (properties.supportedDepthResolveModes & VK_RESOLVE_MODE_AVERAGE_BIT)
      != 0U) {
    modes.push_back(
      {.depth = VK_RESOLVE_MODE_AVERAGE_BIT, .stencil = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT});
  }

  return modes;
}

/// @brief Leaves a resolve to the end of the render pass, as @c resolveImageInline does
void deferResolve(const Access&            access,
                  uint32t                  attachment,
                  const Rc<SwvkImageView>& view,
                  const ResolveModes&      modes) {
  access.resolve(attachment) = {
   .imageView   = view,
   .layerMask   = 1U,
   .depthMode   = modes.depth,
   .stencilMode = modes.stencil,
   .flags       = 0U,
  };
  access.flags().set(SwvkContextFlag::kGpRenderPassNeedsFlush);
}

/// @brief Multisampled targets, with resolves as a part of the render pass on tilers
void checkResolves(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kFirst  = 68U;
  constexpr uint32t kSecond = 136U;
  constexpr uint32t kOld    = 238U;

  SwvkDevice&       device  = *real.device();

  for (const ResolveModes& modes : resolveModes(device)) {
    // Whether a shader has read the destination before in the same list
    for (const bool bRead : {false, true}) {
      Recording           context(real.device());
      const Access        Pass  = Access(*context);

      const Rc<SwvkImage> Color = createImage(device, {.samples = kSamples});
      const Rc<SwvkImage> Depth =
        createImage(device, {.format = kDepthFormat, .samples = kSamples});
      const Rc<SwvkImage> ColorDst = createImage(device, {});
      const Rc<SwvkImage> DepthDst = createImage(device, {.format = kDepthFormat});

      // Old contents of the destinations, some of which stay
      SwvkRenderTargets targets;
      targets.color[0U].view = createView(*ColorDst);
      targets.depth.view     = createView(*DepthDst);
      bind(context, targets);
      setClear(Pass, 0, kColor, kOld);
      setClear(Pass, -1, kDepth | kStencil, kOld);
      Pass.beginRenderPass();
      // Back in the regular layout. A transition in the list of the resolve counts as a use.
      Pass.endRenderPass(false);

      const bool bPartial =
        modes.depth == VK_RESOLVE_MODE_NONE || modes.stencil == VK_RESOLVE_MODE_NONE;

      if (!bRead || bPartial) {
        context->flushCommandList(nullptr, 0U);
      }

      const auto Storage     = DepthDst->storage();

      targets.color[0U].view = createView(*Color);
      targets.depth.view     = createView(*Depth);
      bind(context, targets);
      setClear(Pass, 0, kColor, kFirst);
      setClear(Pass, -1, kDepth | kStencil, kFirst);
      Pass.beginRenderPass();
      clearInline(Pass, 0, kColor, kLeftHalf, kSecond);
      clearInline(Pass, -1, kDepth | kStencil, kLeftHalf, kSecond);

      if (isTiler(device)) {
        const auto& framebuffer = Pass.om().framebufferInfo;
        deferResolve(Pass,
                     static_cast<uint32t>(framebuffer.findAttachment(targets.color[0U].view)),
                     createView(*ColorDst),
                     {});
        deferResolve(Pass,
                     static_cast<uint32t>(framebuffer.findAttachment(targets.depth.view)),
                     createView(*DepthDst),
                     modes);

        // The next draw has to come after the resolve
        Pass.updateRenderTargets();
        checker.check(!Pass.isActive() && Pass.resolve(0U).imageView == nullptr,
                      "the resolve ends the render pass");
        checker.check((DepthDst->storage() != Storage) == (bRead && !bPartial),
                      "new storage if the old contents may still be read");
      }

      const Rc<SwvkBuffer> ColorCopy = copyInList(context, ColorDst, 0U, 0U);
      const Rc<SwvkBuffer> DepthCopy = copyInList(context, DepthDst, 0U, 0U);
      context.finish();

      Contents color = contentsOf(kFirst, kSecond, kColor, kLeftHalf);
      color.stencil.fill(0U);
      const Contents Both = contentsOf(kFirst, kSecond, kDepth | kStencil, kLeftHalf);

      checker.check(readBack(device, *Color) == color, "a multisampled color target");
      checker.check(readBack(device, *Depth) == Both, "a multisampled depth target");

      Contents depth;
      depth.fill(kDepth | kStencil, fullRect(), kSize, kOld);

      if (isTiler(device)) {
        depth.values  = modes.depth != VK_RESOLVE_MODE_NONE ? Both.values : depth.values;
        depth.stencil = modes.stencil != VK_RESOLVE_MODE_NONE ? Both.stencil : depth.stencil;
      } else {
        color.fill(kColor, fullRect(), kSize, kOld);
      }

      checker.check(unpack(*ColorCopy, kColorFormat, Color->info().extent) == color,
                    "the resolved color");
      checker.check(unpack(*DepthCopy, kDepthFormat, Depth->info().extent) == depth,
                    "the resolved depth");
    }
  }
}

/// @brief Resolves that cannot be a part of the render pass follow it
///
/// They are the business of another group of context methods, which may not be there yet.
void checkLateResolves(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kValue = 85U;
  constexpr uint32t kCount = 3U;
  // The first and the last layer, which are two resolves
  constexpr uint32t kMask  = 5U;

  SwvkDevice&       device = *real.device();

  if (!isTiler(device)) {
    return;
  }

  Recording           context(real.device());
  const Access        Pass   = Access(*context);

  const Rc<SwvkImage> Color  = createImage(device, {.samples = kSamples, .layers = kCount});
  const Rc<SwvkImage> Result = createImage(device, {.layers = kCount});

  SwvkRenderTargets   targets;
  targets.color[0U].view = createView(*Result, 0U, 0U, kCount);
  bind(context, targets);
  setClear(Pass, 0, kColor, 0U);
  Pass.beginRenderPass();
  Pass.endRenderPass(true);
  context->flushCommandList(nullptr, 0U);

  // Every layer has a value of its own
  for (uint32t i = 0U; i < kCount; i++) {
    targets.color[0U].view = createView(*Color, 0U, i);
    bind(context, targets);
    setClear(Pass, 0, kColor, kValue + i);
    Pass.beginRenderPass();
  }

  targets.color[0U].view = createView(*Color, 0U, 0U, kCount);
  bind(context, targets);
  Pass.beginRenderPass();

  deferResolve(
    Pass, 0U, createView(*Result, 0U, 0U, kCount), {.depth = VK_RESOLVE_MODE_AVERAGE_BIT});
  Pass.resolve(0U).layerMask = kMask;

  try {
    Pass.endRenderPass(true);
  } catch (const SwvkError& error) {
    checker.check(dakt::string_view(error.what()).starts_with("Not ported"), "no other error");
    Pass.resolve(0U) = SwvkDeferredResolve();
    return;
  }

  checker.check(Pass.resolve(0U).imageView == nullptr, "nothing is left to resolve");

  // The next command of the context would do this, but the copies are not known to it
  Pass.flushBarriers();

  dakt::array<Rc<SwvkBuffer>, kCount> copies;

  for (uint32t i = 0U; i < kCount; i++) {
    copies[i] = copyInList(context, Result, 0U, i);
  }

  context.finish();

  for (uint32t i = 0U; i < kCount; i++) {
    Contents expected;
    expected.fill(kColor, fullRect(), kSize, (kMask & (1U << i)) != 0U ? kValue + i : 0U);
    checker.check(unpack(*copies[i], kColorFormat, Result->info().extent) == expected,
                  "layers of a resolve after the pass");
  }
}

/// @brief Attachments that are cleared or discarded right after the render pass
void checkDiscards(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t   kValue = 119U;

  Recording           context(real.device());
  SwvkDevice&         device = context.device();
  const Access        Pass   = Access(*context);

  const Rc<SwvkImage> Color  = createImage(device, {});
  const Rc<SwvkImage> Depth  = createImage(device, {.format = kDepthFormat});

  SwvkRenderTargets   targets;
  targets.color[0U].view = createView(*Color);
  targets.depth.view     = createView(*Depth);
  bind(context, targets);

  setClear(Pass, 0, kColor, kValue);
  setClear(Pass, -1, kDepth | kStencil, kValue);
  Pass.beginRenderPass();
  clearInline(Pass, 0, kColor, fullRect(), kValue);

  Pass.clears().push_back({.imageView      = targets.depth.view,
                           .discardAspects = kDepth | kStencil,
                           .clearAspects   = 0U,
                           .clearValue     = {}});
  Pass.endRenderPass(true);
  Pass.clears().clear();

  // The contents of depth are lost on tilers, so clear them
  setClear(Pass, -1, kDepth | kStencil, kValue);
  Pass.beginRenderPass();
  Pass.endRenderPass(false);
  context.finish();

  Contents expected;
  expected.fill(kColor, fullRect(), kSize, kValue);
  checker.check(readBack(device, *Color) == expected, "a target that is not discarded");
  expected.fill(kStencil, fullRect(), kSize, kValue);
  checker.check(readBack(device, *Depth) == expected, "a target that is cleared after a discard");
}

/// @brief A pipeline that draws a triangle over everything and writes nothing
class CountingPipeline {

  public:
    explicit CountingPipeline(SwvkDevice& device)
        : m_vkd(device.vkd()) {
      const VkPipelineColorBlendAttachmentState Blend = {};

      util::SwvkBuiltInGraphicsState            state;
      state.vs               = util::SwvkBuiltInShaderStage(shaders::kPresentVert);
      state.fs               = util::SwvkBuiltInShaderStage(shaders::kDummyFrag);
      state.colorFormats[0U] = kColorFormat;
      state.cbAttachment     = &Blend;

      m_handle               = device.createBuiltInGraphicsPipeline(
        device.createBuiltInPipelineLayout(SwvkPipelineLayoutFlags(), 0U, 0U, {}), state);
    }

    ~CountingPipeline() { m_vkd->vkDestroyPipeline(m_vkd->device(), m_handle, nullptr); }

    CountingPipeline(const CountingPipeline&)                    = delete;
    CountingPipeline(CountingPipeline&&)                         = delete;
    auto operator=(const CountingPipeline&) -> CountingPipeline& = delete;
    auto operator=(CountingPipeline&&) -> CountingPipeline&      = delete;

    /// @brief Draws in the active render pass
    void draw(const Access& access, const VkRect2D& rect) const {
      constexpr VkViewport kViewport = {
       .x = 0.0F, .y = 0.0F, .width = kSize, .height = kSize, .minDepth = 0.0F, .maxDepth = 1.0F};

      SwvkCommandList& list = access.list();
      access.om().adjustRenderArea(rect, false);
      list.cmdBindPipeline(SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_handle);
      list.cmdSetViewport(dakt::array{kViewport});
      list.cmdSetScissor(dakt::array{rect});
      list.cmdDraw(3U, 1U, 0U, 0U);
    }

  private:
    Rc<vk::DeviceFn> m_vkd;
    VkPipeline       m_handle = VK_NULL_HANDLE;
};

/// @brief Counts samples over several render passes and command lists
///
/// The draws write nothing, so the render passes have to keep the contents as well.
void checkQueries(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t  kValue = 187U;
  constexpr VkRect2D kSmall = {
   .offset = {     .x = 3,       .y = 2},
   .extent = {.width = 4U, .height = 3U},
  };

  Recording              context(real.device());
  SwvkDevice&            device = context.device();
  const Access           Pass   = Access(*context);
  const CountingPipeline Pipeline(device);

  const Rc<SwvkImage>    Color = createImage(device, {});
  const Rc<SwvkQuery>    Query =
    device.createGpuQuery(VK_QUERY_TYPE_OCCLUSION, VK_QUERY_CONTROL_PRECISE_BIT);

  SwvkRenderTargets targets;
  targets.color[0U].view = createView(*Color);
  bind(context, targets);
  setClear(Pass, 0, kColor, kValue);
  Pass.beginRenderPass();
  Pipeline.draw(Pass, fullRect());

  // Begins inside of a render pass
  Query->begin();
  context->beginQuery(Query);
  Pipeline.draw(Pass, kLeftHalf);
  Pass.endRenderPass(true);

  Pass.beginRenderPass();
  Pipeline.draw(Pass, kSmall);
  Pass.endRenderPass(false);
  context->flushCommandList(nullptr, 0U);

  bind(context, targets);
  Pass.beginRenderPass();
  Pipeline.draw(Pass, kSmall);
  context->endQuery(Query);
  Query->end();
  Pipeline.draw(Pass, fullRect());
  Pass.endRenderPass(true);
  context.finish();

  SwvkQueryData data;
  checker.check(Query->getData(data)
                  == SwvkGpuQueryStatus::kAvailable
                  && data.value
                  == (kTexels / 2U)
                  + (2U * kSmall.extent.width * kSmall.extent.height),
                "samples of all render passes");

  Contents expected;
  expected.fill(kColor, fullRect(), kSize, kValue);
  checker.check(readBack(device, *Color) == expected, "contents after draws that write nothing");
}

/// @brief Repeats random render passes on the host
class RandomPasses {

  public:
    RandomPasses(test::Checker& checker, const RealDevice& real)
        : m_checker(&checker)
        , m_context(real.device())
        , m_access(Access(*m_context))
        , m_modes(resolveModes(m_context.device())) {
      const ImageOptions Regular = {.mips = kMips, .layers = kLayers};

      for (uint32t i = 0U; i < kTargets; i++) {
        addImage(Regular);
      }

      m_depth    = addImage({.format = kDepthFormat, .mips = kMips, .layers = kLayers});
      m_msaa     = addImage({.samples = kSamples});
      m_msaads   = addImage({.format = kDepthFormat, .samples = kSamples});
      m_result   = addImage({});
      m_resultds = addImage({.format = kDepthFormat});

      initialize();
    }

    void run(uint32t steps) {
      for (uint32t i = 0U; i < steps; i++) {
        step();
      }

      finish();
    }

  private:
    static constexpr uint32t kTargets = 2U;

    struct Entry {
        Rc<SwvkImage> image;
        /// By mip level and layer
        dakt::vector<Contents> contents;
    };

    /// @brief An attachment of the current framebuffer
    struct Bound {
        usize  entry            = 0U;
        int32t color            = -1;
        /// Aspects that the current pass has used
        VkImageAspectFlags used = 0U;
        Rc<SwvkImageView>  view;
    };

    /// @brief A copy whose contents are checked after the submission
    struct Copy {
        Rc<SwvkBuffer> buffer;
        VkFormat       format = VK_FORMAT_UNDEFINED;
        VkExtent3D     extent = {};
        Contents       expected;
    };

    test::Checker*             m_checker = nullptr;
    Recording                  m_context;
    Access                     m_access;
    Sequence                   m_random;
    dakt::vector<ResolveModes> m_modes;

    dakt::vector<Entry>        m_entries;
    dakt::vector<Bound>        m_bound;
    dakt::vector<Copy>         m_copies;

    usize                      m_depth    = 0U;
    usize                      m_msaa     = 0U;
    usize                      m_msaads   = 0U;
    usize                      m_result   = 0U;
    usize                      m_resultds = 0U;

    uint32t                    m_mip      = 0U;
    uint32t                    m_layer    = 0U;
    uint32t                    m_layers   = 1U;

    auto                       addImage(const ImageOptions& options) -> usize {
      m_entries.push_back(
        {.image    = createImage(m_context.device(), options),
         .contents = dakt::vector<Contents>(usize{options.mips} * options.layers)});
      return m_entries.size() - 1U;
    }

    [[nodiscard]] auto contentsAt(usize entry, uint32t mip, uint32t layer) -> Contents& {
      return m_entries[entry]
        .contents[(usize{mip} * m_entries[entry].image->info().numLayers) + layer];
    }

    [[nodiscard]] auto size() const noexcept -> uint32t { return kSize >> m_mip; }

    /// @brief Changes the model of an attachment
    void fill(const Bound& bound, VkImageAspectFlags aspects, const VkRect2D& rect, uint32t value) {
      for (uint32t i = 0U; i < m_layers; i++) {
        contentsAt(bound.entry, m_mip, m_layer + i).fill(aspects, rect, size(), value);
      }
    }

    [[nodiscard]] auto aspectsAt(const Bound& bound) const -> VkImageAspectFlags {
      return aspectsOf(m_entries[bound.entry].image->info().format);
    }

    /// @returns Some aspects of an attachment, at least one
    [[nodiscard]] auto pickAspects(const Bound& bound) -> VkImageAspectFlags {
      const VkImageAspectFlags All = aspectsAt(bound);

      if (All == kColor || m_random.next(3U) == 0U) {
        return All;
      }

      return m_random.once(2U) ? kDepth : kStencil;
    }

    void addTarget(SwvkRenderTargets& targets, usize entry, int32t color) {
      const Rc<SwvkImageView> View = createView(*m_entries[entry].image, m_mip, m_layer, m_layers);

      if (color < 0) {
        targets.depth.view = View;
      } else {
        targets.color[static_cast<usize>(color)].view = View;
      }

      m_bound.push_back({.entry = entry, .color = color, .view = View});
    }

    void bindTargets(const SwvkRenderTargets& targets) {
      bind(m_context, targets);

      for (Bound& bound : m_bound) {
        bound.used = 0U;
      }
    }

    /// @brief Gives every subresource defined contents
    void initialize() {
      for (usize entry = 0U; entry < m_entries.size(); entry++) {
        const SwvkImageCreateInfo& info = m_entries[entry].image->info();

        for (uint32t mip = 0U; mip < info.mipLevels; mip++) {
          SwvkRenderTargets targets;
          m_mip    = mip;
          m_layer  = 0U;
          m_layers = info.numLayers;
          m_bound.clear();
          addTarget(targets, entry, info.format == kDepthFormat ? -1 : 0);
          bindTargets(targets);

          const Bound&  bound = m_bound.front();
          const uint32t Value = m_random.next(kMaxValue + 1U);
          setClear(m_access, bound.color, aspectsAt(bound), Value);
          m_access.beginRenderPass();
          fill(bound, aspectsAt(bound), fullRect(size()), Value);
        }
      }

      // In the regular layout, for the first resolve
      m_access.endRenderPass(false);
      m_context->flushCommandList(nullptr, 0U);
    }

    /// @brief Binds other render targets
    void changeTargets() {
      SwvkRenderTargets targets;
      m_bound.clear();

      if (m_random.once(2U)) {
        m_mip    = 0U;
        m_layer  = 0U;
        m_layers = 1U;
        addTarget(targets, m_msaa, 0);

        if (m_random.once(2U)) {
          addTarget(targets, m_msaads, -1);
        }
      } else {
        m_mip              = m_random.next(kMips);
        m_layers           = 1U + m_random.next(kLayers);
        m_layer            = m_layers == kLayers ? 0U : m_random.next(kLayers);

        const uint32t Mask = 1U + m_random.next((2U << kTargets) - 1U);

        for (uint32t i = 0U; i < kTargets; i++) {
          if ((Mask & (1U << i)) != 0U) {
            // Not always the first slots
            addTarget(targets, i, static_cast<int32t>(i * 2U));
          }
        }

        if ((Mask & (1U << kTargets)) != 0U) {
          addTarget(targets, m_depth, -1);
        }
      }

      bindTargets(targets);
    }

    void beginPass() {
      for (Bound& bound : m_bound) {
        bound.used = 0U;

        if (m_random.next(3U) == 0U) {
          const VkImageAspectFlags Aspects = pickAspects(bound);
          const uint32t            Value   = m_random.next(kMaxValue + 1U);
          setClear(m_access, bound.color, Aspects, Value);
          fill(bound, Aspects, fullRect(size()), Value);
        }
      }

      m_access.beginRenderPass();
    }

    void clearPart() {
      Bound&                   bound = m_bound[m_random.next(static_cast<uint32t>(m_bound.size()))];
      const VkImageAspectFlags Aspects = pickAspects(bound);
      const uint32t            Value   = m_random.next(kMaxValue + 1U);

      if (isTiler(m_context.device()) && (bound.used & Aspects) == 0U && m_random.once(2U)) {
        clearHoisted(m_access, bound.color, Aspects, Value);
        fill(bound, Aspects, fullRect(size()), Value);
        return;
      }

      const uint32t  Width  = 1U + m_random.next(size());
      const uint32t  Height = 1U + m_random.next(size());
      const VkRect2D Rect   = {
       .offset = {.x = static_cast<int32t>(m_random.next(size() - Width + 1U)),
                  .y = static_cast<int32t>(m_random.next(size() - Height + 1U))                 },
       .extent = {                                              .width = Width, .height = Height},
      };

      clearInline(m_access, bound.color, Aspects, Rect, Value);
      fill(bound, Aspects, Rect, Value);
      bound.used |= Aspects;
    }

    /// @brief Resolves the multisampled targets at the end of the pass
    void resolve() {
      if (!isTiler(m_context.device()) || m_bound.front().entry != m_msaa) {
        return;
      }

      for (const Bound& bound : m_bound) {
        const bool         bColor = bound.color >= 0;
        const usize        Dst    = bColor ? m_result : m_resultds;
        const ResolveModes Modes =
          bColor ? ResolveModes() : m_modes[m_random.next(static_cast<uint32t>(m_modes.size()))];

        deferResolve(m_access,
                     static_cast<uint32t>(m_access.om().framebufferInfo.findAttachment(bound.view)),
                     createView(*m_entries[Dst].image),
                     Modes);

        const Contents& src = contentsAt(bound.entry, 0U, 0U);
        Contents&       dst = contentsAt(Dst, 0U, 0U);

        if (bColor || Modes.depth != VK_RESOLVE_MODE_NONE) {
          dst.values = src.values;
        }

        if (Modes.stencil != VK_RESOLVE_MODE_NONE) {
          dst.stencil = src.stencil;
        }
      }
    }

    void copyOut() {
      constexpr usize kFirstMultisampled = kTargets + 1U;

      // The regular images, or one of the results of resolves
      const uint32t Pick                 = m_random.next(kFirstMultisampled + 2U);
      const usize Index = Pick < kFirstMultisampled ? Pick : m_result + (Pick - kFirstMultisampled);

      const Rc<SwvkImage>& image = m_entries[Index].image;
      const uint32t        Mip   = m_random.next(image->info().mipLevels);
      const uint32t        Layer = m_random.next(image->info().numLayers);

      m_copies.push_back({.buffer   = copyInList(m_context, image, Mip, Layer),
                          .format   = image->info().format,
                          .extent   = image->mipLevelExtent(Mip),
                          .expected = contentsAt(Index, Mip, Layer)});
    }

    void step() {
      constexpr uint32t kActions = 16U;
      constexpr uint32t kCopy    = 1U;
      constexpr uint32t kResolve = 4U;

      if (m_bound.empty() || m_random.next(3U) == 0U) {
        changeTargets();
      }

      if (!m_access.isActive()) {
        beginPass();
      }

      for (uint32t i = m_random.next(4U); i != 0U; i--) {
        clearPart();
      }

      const uint32t Action = m_random.next(kActions);

      if (Action == 0U) {
        m_context->flushCommandList(nullptr, 0U);
        m_bound.clear();
      } else if (Action <= kCopy) {
        copyOut();
      } else if (Action <= kResolve) {
        resolve();
        m_access.endRenderPass(m_random.once(2U));
      } else if (Action <= 2U * kResolve) {
        m_access.endRenderPass(m_random.once(2U));
      }
    }

    void finish() {
      m_context.finish();

      for (const Copy& copy : m_copies) {
        m_checker->check(unpack(*copy.buffer, copy.format, copy.extent) == copy.expected,
                         "contents in between");
      }

      // Everything has one layout after this
      m_access.endRenderPass(false);
      m_context.finish();

      for (usize entry = 0U; entry < m_entries.size(); entry++) {
        const Rc<SwvkImage>& image = m_entries[entry].image;

        for (uint32t mip = 0U; mip < image->info().mipLevels; mip++) {
          for (uint32t layer = 0U; layer < image->info().numLayers; layer++) {
            m_checker->check(readBack(m_context.device(), *image, mip, layer)
                               == contentsAt(entry, mip, layer),
                             "contents after random render passes");
          }
        }
      }
    }
};

void checkAll(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kSteps = 400U;

  checkClears(checker, real, 0U);

  // The context only adds this usage with unified layouts
  if (isUnified(*real.device())) {
    checkClears(checker, real, VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT);
  }

  checkLayouts(checker, real);
  checkFeedbackLoop(checker, real);
  checkResolves(checker, real);
  checkLateResolves(checker, real);
  checkDiscards(checker, real);
  checkQueries(checker, real);
  RandomPasses(checker, real).run(kSteps);
}

/// @brief Runs everything with labels, also inside of those of the client API
void checkDebugging(test::Checker& checker, const char* config) {
  RealDevice real(checker, {.config = config, .debug = "capture"});
  checkAll(checker, real);

  {
    Recording           context(real.device());
    const Access        Pass  = Access(*context);
    const Rc<SwvkImage> Color = createImage(context.device(), {});

    SwvkRenderTargets   targets;
    targets.color[0U].view = createView(*Color);

    context->beginDebugLabel(vk::makeLabel(0U, "Outer"));
    bind(context, targets);
    setClear(Pass, 0, kColor, 0U);
    Pass.beginRenderPass();
    Pass.endRenderPass(true);
    context->endDebugLabel();
    Pass.beginRenderPass();
    context->endFrame();
  }

  real.finish();
}

void run(test::Checker& checker) {
  constexpr dakt::array<const char*, 4> kConfigs = {
   "",
   "swvk.enableUnifiedImageLayouts = False",
   "swvk.tilerMode = True",
   "swvk.tilerMode = True;swvk.enableUnifiedImageLayouts = False",
  };

  const auto CheckAll = [&checker](const RealDevice& real) -> void { checkAll(checker, real); };

  // Every access is checked against the barriers of the context
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  for (const char* szConfig : kConfigs) {
    test::real::forEachModel(checker, CheckAll, {.config = szConfig});
    checkDebugging(checker, szConfig);
  }

  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", nullptr);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
