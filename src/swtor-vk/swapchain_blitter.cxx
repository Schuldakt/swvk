/// @file swapchain_blitter.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws a rendered image, the HUD and the cursor to a swap chain image
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <span>
#include <utility>

#include <hud/hud.hxx>
#include <hud/hud_renderer.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shaders/cursor_frag.hxx>
#include <swtor-vk/shaders/cursor_vert.hxx>
#include <swtor-vk/shaders/present_blit_frag.hxx>
#include <swtor-vk/shaders/present_frag.hxx>
#include <swtor-vk/shaders/present_ms_blit_frag.hxx>
#include <swtor-vk/shaders/present_ms_frag.hxx>
#include <swtor-vk/shaders/present_vert.hxx>
#include <swtor-vk/swapchain_blitter.hxx>
#include <swtor-vk/util.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr uint32t kLabelColor = 0xDCC0F0U;

/// @brief Specialization constants of the blit shaders
struct BlitSpecConstants {
    VkSampleCountFlagBits sampleCount     = VK_SAMPLE_COUNT_1_BIT;
    VkBool32              gammaBound      = VK_FALSE;
    VkColorSpaceKHR       srcSpace        = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkBool32              srcIsSrgb       = VK_FALSE;
    VkColorSpaceKHR       dstSpace        = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkBool32              dstIsSrgb       = VK_FALSE;
    VkBool32              compositeHud    = VK_FALSE;
    VkBool32              compositeCursor = VK_FALSE;
};

/// @brief Arguments of the blit shaders
struct BlitPushConstants {
    VkOffset2D srcOffset     = {};
    VkExtent2D srcExtent     = {};
    VkOffset2D dstOffset     = {};
    VkOffset2D cursorOffset  = {};
    VkExtent2D cursorExtent  = {};
    uint32t    samplerGamma  = 0U;
    uint32t    samplerCursor = 0U;
};

/// @brief Specialization constants of the cursor shader
struct CursorSpecConstants {
    VkColorSpaceKHR dstSpace  = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkBool32        dstIsSrgb = VK_FALSE;
};

/// @brief Arguments of the cursor shaders
struct CursorPushConstants {
    VkExtent2D dstExtent    = {};
    VkOffset2D cursorOffset = {};
    VkExtent2D cursorExtent = {};
    uint32t    sampler      = 0U;
};

[[nodiscard]] constexpr auto toBool32(bool value) noexcept -> VkBool32 {
  return value ? VK_TRUE : VK_FALSE;
}

[[nodiscard]] constexpr auto makeSpecEntry(uint32t id, usize offset, usize size) noexcept
  -> VkSpecializationMapEntry {
  return {.constantID = id, .offset = static_cast<uint32t>(offset), .size = size};
}

[[nodiscard]] constexpr auto toExtent2D(VkExtent3D extent) noexcept -> VkExtent2D {
  return {.width = extent.width, .height = extent.height};
}

[[nodiscard]] auto isSrgbFormat(VkFormat format) noexcept -> bool {
  return lookupFormatInfo(format)->flags.test(SwvkFormatFlag::kColorSpaceSrgb);
}

/// @returns The rectangle, or all of the image if it has no area
[[nodiscard]] auto getPresentRect(VkRect2D rect, const SwvkImageView& view) noexcept -> VkRect2D {
  if (rect.extent.width != 0U && rect.extent.height != 0U) {
    return rect;
  }

  return {.offset = {}, .extent = toExtent2D(view.image()->info().extent)};
}

/// @returns The part of a rectangle that is inside of an image. May have no area.
[[nodiscard]] auto clipRect(VkRect2D rect, VkExtent3D extent) noexcept -> VkRect2D {
  const VkOffset2D Begin = {
   .x = dakt::max(rect.offset.x, 0),
   .y = dakt::max(rect.offset.y, 0),
  };
  const VkOffset2D End = {
   .x = dakt::min(rect.offset.x + static_cast<int32t>(rect.extent.width),
                  static_cast<int32t>(extent.width)),
   .y = dakt::min(rect.offset.y + static_cast<int32t>(rect.extent.height),
                  static_cast<int32t>(extent.height)),
  };

  return {
   .offset = Begin,
   .extent = {.width  = static_cast<uint32t>(dakt::max(End.x - Begin.x, 0)),
              .height = static_cast<uint32t>(dakt::max(End.y - Begin.y, 0))},
  };
}

/// @brief Checks whether HUD and cursor have to be blended by the shader
/// @returns @c false if the blend unit works with linear colors
[[nodiscard]] auto needsComposition(const SwvkImageView& dstView) noexcept -> bool {
  switch (dstView.image()->info().colorSpace) {
    case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR      : return !isSrgbFormat(dstView.info().format);
    case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT: return false;
    default                                     : return true;
  }
}

/// @returns A barrier for some subresources of an image, without stages and layouts
[[nodiscard]] auto makeBarrier(const SwvkImage&               image,
                               const VkImageSubresourceRange& subresources) noexcept
  -> VkImageMemoryBarrier2 {
  auto barrier = vk::makeStruct<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image               = image.handle();
  barrier.subresourceRange    = subresources;
  return barrier;
}

void recordBarrier(const Rc<SwvkCommandList>& cmd, const VkImageMemoryBarrier2& barrier) {
  auto depInfo = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  depInfo.imageMemoryBarrierCount = 1U;
  depInfo.pImageMemoryBarriers    = &barrier;

  cmd->cmdPipelineBarrier(SwvkCmdBuffer::kExecBuffer, depInfo);
}

/// @brief Begins rendering to all of a view
void beginRendering(const Rc<SwvkCommandList>& cmd,
                    SwvkImageView&             view,
                    VkAttachmentLoadOp         loadOp,
                    const VkClearColorValue&   clearColor) {
  auto attachment =
    vk::makeStruct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
  attachment.imageView      = view.handle();
  attachment.imageLayout    = view.getLayout();
  attachment.loadOp         = loadOp;
  attachment.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
  attachment.clearValue     = dakt::bit_cast<VkClearValue>(clearColor);

  auto info                 = vk::makeStruct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
  info.renderArea.extent    = toExtent2D(view.mipLevelExtent(0U));
  info.layerCount           = 1U;
  info.colorAttachmentCount = 1U;
  info.pColorAttachments    = &attachment;

  cmd->cmdBeginRendering(SwvkCmdBuffer::kExecBuffer, info);
}

[[nodiscard]] auto makeSampledImage(const SwvkDescriptor* descriptor) noexcept
  -> SwvkDescriptorWrite {
  SwvkDescriptorWrite result;
  result.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  result.descriptor     = descriptor;
  return result;
}

/// @returns The descriptor of a view, or null for a null descriptor if there is no view
[[nodiscard]] auto getDescriptor(const Rc<SwvkImageView>& view) -> const SwvkDescriptor* {
  return view != nullptr ? view->getDescriptor() : nullptr;
}

/// @brief Copies tightly packed data to the only subresource of an image
void uploadTexture(const Rc<SwvkCommandList>& cmd,
                   const Rc<SwvkImage>&       image,
                   const Rc<SwvkBuffer>&      buffer) {
  const VkImageLayout CopyLayout = image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

  // Also waits for earlier frames that use the image
  VkImageMemoryBarrier2 barrier  = makeBarrier(*image, image->getAvailableSubresources());
  barrier.srcStageMask           = image->info().stages;
  barrier.srcAccessMask          = image->info().access;
  barrier.dstStageMask           = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  barrier.dstAccessMask          = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  barrier.oldLayout              = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout              = CopyLayout;
  recordBarrier(cmd, barrier);

  const SwvkResourceBufferInfo Slice = buffer->getSliceInfo();

  auto region         = vk::makeStruct<VkBufferImageCopy2>(VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2);
  region.bufferOffset = Slice.offset;
  region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.imageSubresource.layerCount = 1U;
  region.imageExtent                 = image->info().extent;

  auto copy =
    vk::makeStruct<VkCopyBufferToImageInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2);
  copy.srcBuffer      = Slice.buffer;
  copy.dstImage       = image->handle();
  copy.dstImageLayout = CopyLayout;
  copy.regionCount    = 1U;
  copy.pRegions       = &region;
  cmd->cmdCopyBufferToImage(SwvkCmdBuffer::kExecBuffer, copy);

  barrier.srcStageMask  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  barrier.dstStageMask  = image->info().stages;
  barrier.dstAccessMask = image->info().access;
  barrier.oldLayout     = CopyLayout;
  barrier.newLayout     = image->info().layout;
  recordBarrier(cmd, barrier);

  image->trackLayout(image->getAvailableSubresources(), image->info().layout);

  cmd->track(buffer, SwvkAccess::kRead);
  cmd->track(image, SwvkAccess::kWrite);
}

/// @returns View info for the only subresource of an image
[[nodiscard]] auto makeViewInfo(VkImageViewType   type,
                                VkFormat          format,
                                VkImageUsageFlags usage) noexcept -> SwvkImageViewKey {
  SwvkImageViewKey result;
  result.viewType   = type;
  result.usage      = usage;
  result.format     = format;
  result.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
  result.mipCount   = 1U;
  result.layerCount = 1U;
  return result;
}

} // namespace

SwvkSwapchainBlitter::SwvkSwapchainBlitter(Rc<SwvkDevice> device)
    : m_device(dakt::move(device))
    , m_blit_layout(createBlitPipelineLayout())
    , m_cursor_layout(createCursorPipelineLayout()) {
  createSamplers();
}

SwvkSwapchainBlitter::~SwvkSwapchainBlitter() {
  const auto& vkd = m_device->vkd();

  for (const auto& [key, pipeline] : m_pipelines) {
    vkd->vkDestroyPipeline(vkd->device(), pipeline, nullptr);
  }

  for (const auto& [key, pipeline] : m_cursor_pipelines) {
    vkd->vkDestroyPipeline(vkd->device(), pipeline, nullptr);
  }
}

void SwvkSwapchainBlitter::present(const Rc<SwvkCommandList>& cmd,
                                   const Rc<hud::Hud>&        hud,
                                   const VkClearColorValue&   clearColor,
                                   const Rc<SwvkImageView>&   dstView,
                                   VkRect2D                   dstRect,
                                   const Rc<SwvkImageView>&   srcView,
                                   VkRect2D                   srcRect) {
  const dakt::scoped_lock Lock(m_mutex);

  dstRect = getPresentRect(dstRect, *dstView);
  srcRect = getPresentRect(srcRect, *srcView);

  if (m_gamma_buffer != nullptr) {
    uploadGammaImage(cmd);
  }

  if (m_cursor_buffer != nullptr) {
    uploadCursorImage(cmd);
  }

  // If we can't do proper blending, render the HUD into a separate image
  const bool       bComposite = needsComposition(*dstView);
  const VkExtent3D DstExtent  = dstView->mipLevelExtent(0U);

  if (hud != nullptr && bComposite) {
    renderHudImage(cmd, hud, DstExtent);
  } else {
    destroyHudImage();
  }

  VkImageMemoryBarrier2 barrier = makeBarrier(*dstView->image(), dstView->imageSubresources());
  barrier.dstStageMask          = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  barrier.dstAccessMask         = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  barrier.oldLayout             = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout             = dstView->getLayout();
  recordBarrier(cmd, barrier);

  const bool bCovered = dstRect.extent == toExtent2D(DstExtent);
  beginRendering(cmd,
                 *dstView,
                 bCovered ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_CLEAR,
                 clearColor);

  performDraw(cmd, dstView, dstRect, srcView, srcRect, bComposite);

  if (!bComposite) {
    if (hud != nullptr) {
      hud->render(cmd, dstView);
    }

    if (m_cursor_view != nullptr) {
      renderCursor(cmd, dstView);
    }
  }

  cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

  barrier.srcStageMask  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  barrier.dstStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
  barrier.oldLayout     = barrier.newLayout;
  barrier.newLayout     = dstView->image()->info().layout;
  recordBarrier(cmd, barrier);
}

void SwvkSwapchainBlitter::setGammaRamp(dakt::span<const SwvkGammaCp> controlPoints) {
  const dakt::scoped_lock Lock(m_mutex);

  if (controlPoints.empty()) {
    m_gamma_buffer = nullptr;
    m_gamma_image  = nullptr;
    m_gamma_view   = nullptr;
  } else {
    m_gamma_buffer = createUploadBuffer(dakt::as_bytes(controlPoints));
  }

  m_gamma_cp_count = static_cast<uint32t>(controlPoints.size());
}

void SwvkSwapchainBlitter::setCursorTexture(VkExtent2D                   extent,
                                            VkFormat                     format,
                                            dakt::span<const dakt::byte> data) {
  const dakt::scoped_lock Lock(m_mutex);

  m_cursor_buffer = nullptr;
  m_cursor_image  = nullptr;
  m_cursor_view   = nullptr;

  if (extent.width == 0U || extent.height == 0U || format == VK_FORMAT_UNDEFINED) {
    return;
  }

  const usize Size = usize{extent.width} * extent.height * lookupFormatInfo(format)->elementSize;

  if (data.size() < Size) {
    return;
  }

  SwvkImageCreateInfo info;
  info.type        = VK_IMAGE_TYPE_2D;
  info.format      = format;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = {.width = extent.width, .height = extent.height, .depth = 1U};
  info.numLayers   = 1U;
  info.mipLevels   = 1U;
  info.usage =
    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access =
    VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
  info.layout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  info.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  info.debugName  = "Swapchain cursor";

  m_cursor_image  = m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  m_cursor_view   = m_cursor_image->createView(
    makeViewInfo(VK_IMAGE_VIEW_TYPE_2D, format, VK_IMAGE_USAGE_SAMPLED_BIT));
  m_cursor_buffer = createUploadBuffer(data.first(Size));
}

void SwvkSwapchainBlitter::setCursorPos(VkRect2D rect) {
  const dakt::scoped_lock Lock(m_mutex);
  m_cursor_rect = rect;
}

void SwvkSwapchainBlitter::performDraw(const Rc<SwvkCommandList>& cmd,
                                       const Rc<SwvkImageView>&   dstView,
                                       VkRect2D                   dstRect,
                                       const Rc<SwvkImageView>&   srcView,
                                       VkRect2D                   srcRect,
                                       bool                       composite) {
  const VkRect2D Scissor = clipRect(dstRect, dstView->mipLevelExtent(0U));

  if (Scissor.extent.width == 0U || Scissor.extent.height == 0U) {
    return;
  }

  const bool bLabel = m_device->debugFlags().test(SwvkDebugFlag::kCapture);

  if (bLabel) [[unlikely]] {
    cmd->cmdBeginDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer,
                                 vk::makeLabel(kLabelColor, "Swapchain blit"));
  }

  const VkViewport Viewport = {
   .x        = static_cast<float>(dstRect.offset.x),
   .y        = static_cast<float>(dstRect.offset.y),
   .width    = static_cast<float>(dstRect.extent.width),
   .height   = static_cast<float>(dstRect.extent.height),
   .minDepth = 0.0F,
   .maxDepth = 0.0F,
  };

  cmd->cmdSetViewport(dakt::span(&Viewport, 1U));
  cmd->cmdSetScissor(dakt::span(&Scissor, 1U));

  SwvkSwapchainPipelineKey key;
  key.srcSpace                                           = srcView->image()->info().colorSpace;
  key.srcSamples                                         = srcView->image()->info().sampleCount;
  key.srcIsSrgb                                          = isSrgbFormat(srcView->info().format);
  key.dstSpace                                           = dstView->image()->info().colorSpace;
  key.dstFormat                                          = dstView->info().format;
  key.needsBlit                                          = !(dstRect.extent == srcRect.extent);
  key.needsGamma                                         = m_gamma_view != nullptr;
  key.compositeHud                                       = composite && m_hud_view != nullptr;
  key.compositeCursor                                    = composite && m_cursor_view != nullptr;

  const dakt::array<SwvkDescriptorWrite, 4U> Descriptors = {
   makeSampledImage(srcView->getDescriptor()),
   makeSampledImage(getDescriptor(m_gamma_view)),
   makeSampledImage(getDescriptor(m_hud_view)),
   makeSampledImage(getDescriptor(m_cursor_view)),
  };

  const BlitPushConstants Args = {
   .srcOffset     = srcRect.offset,
   .srcExtent     = srcRect.extent,
   .dstOffset     = dstRect.offset,
   .cursorOffset  = m_cursor_rect.offset,
   .cursorExtent  = m_cursor_rect.extent,
   .samplerGamma  = m_sampler_gamma->getDescriptor().samplerIndex,
   .samplerCursor = getCursorSampler()->getDescriptor().samplerIndex,
  };

  cmd->cmdBindPipeline(
    SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, getBlitPipeline(key));
  cmd->bindResources(
    SwvkCmdBuffer::kExecBuffer, m_blit_layout, Descriptors, dakt::as_bytes(dakt::span(&Args, 1U)));
  cmd->cmdDraw(3U, 1U, 0U, 0U);

  if (bLabel) [[unlikely]] {
    cmd->cmdEndDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer);
  }

  // Make sure to keep used resources alive
  cmd->track(srcView->image(), SwvkAccess::kRead);
  cmd->track(dstView->image(), SwvkAccess::kWrite);

  if (m_gamma_image != nullptr) {
    cmd->track(m_gamma_image, SwvkAccess::kRead);
  }

  if (m_hud_image != nullptr) {
    cmd->track(m_hud_image, SwvkAccess::kRead);
  }

  if (m_cursor_image != nullptr) {
    cmd->track(m_cursor_image, SwvkAccess::kRead);
  }

  cmd->track(m_sampler_gamma);
  cmd->track(m_sampler_cursor_linear);
  cmd->track(m_sampler_cursor_nearest);
}

void SwvkSwapchainBlitter::renderHudImage(const Rc<SwvkCommandList>& cmd,
                                          const Rc<hud::Hud>&        hud,
                                          VkExtent3D                 extent) {
  if (hud->empty()) {
    return;
  }

  if (m_hud_image == nullptr || !(m_hud_image->info().extent == extent)) {
    createHudImage(extent);
  }

  const bool bLabel = m_device->debugFlags().test(SwvkDebugFlag::kCapture);

  if (bLabel) [[unlikely]] {
    cmd->cmdBeginDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer,
                                 vk::makeLabel(kLabelColor, "HUD render"));
  }

  // Reset image. The first stage also includes the shader that read it in the last frame.
  VkImageMemoryBarrier2 barrier = makeBarrier(*m_hud_image, m_hud_target->imageSubresources());
  barrier.srcStageMask          = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  barrier.dstStageMask          = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  barrier.dstAccessMask         = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  barrier.oldLayout             = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout             = m_hud_target->getLayout();
  recordBarrier(cmd, barrier);

  beginRendering(cmd, *m_hud_target, VK_ATTACHMENT_LOAD_OP_CLEAR, {});
  hud->render(cmd, m_hud_target);
  cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

  // Make image shader-readable
  barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  barrier.dstStageMask  = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
  barrier.oldLayout     = barrier.newLayout;
  barrier.newLayout     = m_hud_image->info().layout;
  recordBarrier(cmd, barrier);

  m_hud_image->trackLayout(m_hud_target->imageSubresources(), m_hud_image->info().layout);

  if (bLabel) [[unlikely]] {
    cmd->cmdEndDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer);
  }

  cmd->track(m_hud_image, SwvkAccess::kWrite);
}

void SwvkSwapchainBlitter::createHudImage(VkExtent3D extent) {
  SwvkImageCreateInfo info;
  info.type        = VK_IMAGE_TYPE_2D;
  info.format      = VK_FORMAT_R8G8B8A8_SRGB;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = extent;
  info.numLayers   = 1U;
  info.mipLevels   = 1U;
  info.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.stages =
    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access     = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                    | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                    | VK_ACCESS_SHADER_READ_BIT;
  info.layout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  info.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  info.debugName  = "HUD composition";

  m_hud_image     = m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  m_hud_target    = m_hud_image->createView(
    makeViewInfo(VK_IMAGE_VIEW_TYPE_2D, info.format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
  m_hud_view = m_hud_image->createView(
    makeViewInfo(VK_IMAGE_VIEW_TYPE_2D, info.format, VK_IMAGE_USAGE_SAMPLED_BIT));
}

void SwvkSwapchainBlitter::destroyHudImage() noexcept {
  m_hud_image  = nullptr;
  m_hud_target = nullptr;
  m_hud_view   = nullptr;
}

void SwvkSwapchainBlitter::renderCursor(const Rc<SwvkCommandList>& cmd,
                                        const Rc<SwvkImageView>&   dstView) {
  if (m_cursor_rect.extent.width == 0U || m_cursor_rect.extent.height == 0U) {
    return;
  }

  const bool bLabel = m_device->debugFlags().test(SwvkDebugFlag::kCapture);

  if (bLabel) [[unlikely]] {
    cmd->cmdBeginDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer,
                                 vk::makeLabel(kLabelColor, "Software cursor"));
  }

  const VkRect2D   Area     = {.offset = {}, .extent = toExtent2D(dstView->mipLevelExtent(0U))};
  const VkViewport Viewport = {
   .x        = 0.0F,
   .y        = 0.0F,
   .width    = static_cast<float>(Area.extent.width),
   .height   = static_cast<float>(Area.extent.height),
   .minDepth = 0.0F,
   .maxDepth = 0.0F,
  };

  cmd->cmdSetViewport(dakt::span(&Viewport, 1U));
  cmd->cmdSetScissor(dakt::span(&Area, 1U));

  const SwvkCursorPipelineKey Key = {
   .dstSpace  = dstView->image()->info().colorSpace,
   .dstFormat = dstView->info().format,
  };

  const SwvkDescriptorWrite Descriptor = makeSampledImage(m_cursor_view->getDescriptor());
  const CursorPushConstants Args       = {
   .dstExtent    = Area.extent,
   .cursorOffset = m_cursor_rect.offset,
   .cursorExtent = m_cursor_rect.extent,
   .sampler      = getCursorSampler()->getDescriptor().samplerIndex,
  };

  cmd->cmdBindPipeline(
    SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, getCursorPipeline(Key));
  cmd->bindResources(SwvkCmdBuffer::kExecBuffer,
                     m_cursor_layout,
                     dakt::span(&Descriptor, 1U),
                     dakt::as_bytes(dakt::span(&Args, 1U)));
  cmd->cmdDraw(4U, 1U, 0U, 0U);

  if (bLabel) [[unlikely]] {
    cmd->cmdEndDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer);
  }

  cmd->track(m_cursor_image, SwvkAccess::kRead);
}

void SwvkSwapchainBlitter::uploadGammaImage(const Rc<SwvkCommandList>& cmd) {
  if (m_gamma_image == nullptr || m_gamma_image->info().extent.width != m_gamma_cp_count) {
    SwvkImageCreateInfo info;
    info.type        = VK_IMAGE_TYPE_1D;
    info.format      = VK_FORMAT_R16G16B16A16_UNORM;
    info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
    info.extent      = {.width = m_gamma_cp_count, .height = 1U, .depth = 1U};
    info.numLayers   = 1U;
    info.mipLevels   = 1U;
    info.usage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    info.stages      = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    info.access      = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    info.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    info.debugName   = "Swapchain gamma ramp";

    m_gamma_image    = m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    m_gamma_view     = m_gamma_image->createView(
      makeViewInfo(VK_IMAGE_VIEW_TYPE_1D, info.format, VK_IMAGE_USAGE_SAMPLED_BIT));
  }

  uploadTexture(cmd, m_gamma_image, m_gamma_buffer);
  m_gamma_buffer = nullptr;
}

void SwvkSwapchainBlitter::uploadCursorImage(const Rc<SwvkCommandList>& cmd) {
  uploadTexture(cmd, m_cursor_image, m_cursor_buffer);
  m_cursor_buffer = nullptr;
}

auto SwvkSwapchainBlitter::createUploadBuffer(dakt::span<const dakt::byte> data) const
  -> Rc<SwvkBuffer> {
  SwvkBufferCreateInfo info;
  info.size             = data.size();
  info.usage            = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  info.stages           = VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access           = VK_ACCESS_TRANSFER_READ_BIT;

  Rc<SwvkBuffer> buffer = m_device->createBuffer(
    info, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

  dakt::memcpy(buffer->mapPtr(0U), data.data(), data.size());
  return buffer;
}

void SwvkSwapchainBlitter::createSamplers() {
  SwvkSamplerKey info;
  info.setFilter(VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST);
  info.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                       VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                       VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  m_sampler_gamma = m_device->createSampler(info);

  // The border is transparent
  info.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
                       VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
                       VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
  m_sampler_cursor_linear = m_device->createSampler(info);

  info.setFilter(VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST);
  m_sampler_cursor_nearest = m_device->createSampler(info);
}

auto SwvkSwapchainBlitter::getCursorSampler() const noexcept -> const Rc<SwvkSampler>& {
  const bool bScaled = m_cursor_image
                       != nullptr
                       && !(m_cursor_rect.extent == toExtent2D(m_cursor_image->info().extent));

  return bScaled ? m_sampler_cursor_linear : m_sampler_cursor_nearest;
}

auto SwvkSwapchainBlitter::createBlitPipelineLayout() const -> const SwvkPipelineLayout* {
  static constexpr auto kBindings = dakt::to_array<SwvkDescriptorSetLayoutBinding>({
   {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT},
   {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT},
   {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT},
   {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT},
  });

  return m_device->createBuiltInPipelineLayout(SwvkPipelineLayoutFlag::kUsesSamplerHeap,
                                               VK_SHADER_STAGE_FRAGMENT_BIT,
                                               sizeof(BlitPushConstants),
                                               kBindings);
}

auto SwvkSwapchainBlitter::createCursorPipelineLayout() const -> const SwvkPipelineLayout* {
  static constexpr auto kBindings = dakt::to_array<SwvkDescriptorSetLayoutBinding>({
   {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT},
  });

  return m_device->createBuiltInPipelineLayout(SwvkPipelineLayoutFlag::kUsesSamplerHeap,
                                               VK_SHADER_STAGE_VERTEX_BIT
                                                 | VK_SHADER_STAGE_FRAGMENT_BIT,
                                               sizeof(CursorPushConstants),
                                               kBindings);
}

auto SwvkSwapchainBlitter::createBlitPipeline(const SwvkSwapchainPipelineKey& key) const
  -> VkPipeline {
  using Constants                     = BlitSpecConstants;

  static constexpr auto kSpec         = dakt::to_array({
   makeSpecEntry(0U, offsetof(Constants, sampleCount), sizeof(Constants::sampleCount)),
   makeSpecEntry(1U, offsetof(Constants, gammaBound), sizeof(Constants::gammaBound)),
   makeSpecEntry(2U, offsetof(Constants, srcSpace), sizeof(Constants::srcSpace)),
   makeSpecEntry(3U, offsetof(Constants, srcIsSrgb), sizeof(Constants::srcIsSrgb)),
   makeSpecEntry(4U, offsetof(Constants, dstSpace), sizeof(Constants::dstSpace)),
   makeSpecEntry(5U, offsetof(Constants, dstIsSrgb), sizeof(Constants::dstIsSrgb)),
   makeSpecEntry(6U, offsetof(Constants, compositeHud), sizeof(Constants::compositeHud)),
   makeSpecEntry(7U, offsetof(Constants, compositeCursor), sizeof(Constants::compositeCursor)),
  });

  const bool            bMultisampled = key.srcSamples != VK_SAMPLE_COUNT_1_BIT;

  Constants             constants     = {
   .sampleCount     = key.srcSamples,
   .gammaBound      = toBool32(key.needsGamma && key.srcSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR),
   .srcSpace        = key.srcSpace,
   .srcIsSrgb       = toBool32(key.srcIsSrgb),
   .dstSpace        = key.dstSpace,
   .dstIsSrgb       = toBool32(isSrgbFormat(key.dstFormat)),
   .compositeHud    = toBool32(key.compositeHud),
   .compositeCursor = toBool32(key.compositeCursor),
  };

  // Avoid redundant color space conversions if color spaces and images properties match and we
  // don't do a resolve
  if (key.srcSpace == key.dstSpace && !bMultisampled && !key.compositeCursor && !key.compositeHud) {
    constants.srcSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
    constants.dstSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  }

  const VkSpecializationInfo SpecInfo = {
   .mapEntryCount = static_cast<uint32t>(kSpec.size()),
   .pMapEntries   = kSpec.data(),
   .dataSize      = sizeof(constants),
   .pData         = &constants,
  };

  dakt::span<const uint32t> code;

  if (bMultisampled) {
    code = key.needsBlit ? dakt::span<const uint32t>(shaders::kPresentMsBlitFrag)
                         : dakt::span<const uint32t>(shaders::kPresentMsFrag);
  } else {
    code = key.needsBlit ? dakt::span<const uint32t>(shaders::kPresentBlitFrag)
                         : dakt::span<const uint32t>(shaders::kPresentFrag);
  }

  util::SwvkBuiltInGraphicsState state;
  state.vs               = util::SwvkBuiltInShaderStage(shaders::kPresentVert);
  state.fs               = util::SwvkBuiltInShaderStage(code, &SpecInfo);
  state.colorFormats[0U] = key.dstFormat;

  return m_device->createBuiltInGraphicsPipeline(m_blit_layout, state);
}

auto SwvkSwapchainBlitter::getBlitPipeline(const SwvkSwapchainPipelineKey& key) -> VkPipeline {
  if (const auto Entry = m_pipelines.find(key); Entry != m_pipelines.end()) {
    return Entry->second;
  }

  return m_pipelines.try_emplace(key, createBlitPipeline(key)).first->second;
}

auto SwvkSwapchainBlitter::createCursorPipeline(const SwvkCursorPipelineKey& key) const
  -> VkPipeline {
  static constexpr auto     kSpec     = dakt::to_array({
   makeSpecEntry(
     0U, offsetof(CursorSpecConstants, dstSpace), sizeof(CursorSpecConstants::dstSpace)),
   makeSpecEntry(
     1U, offsetof(CursorSpecConstants, dstIsSrgb), sizeof(CursorSpecConstants::dstIsSrgb)),
  });

  const CursorSpecConstants Constants = {
   .dstSpace  = key.dstSpace,
   .dstIsSrgb = toBool32(isSrgbFormat(key.dstFormat)),
  };

  const VkSpecializationInfo SpecInfo = {
   .mapEntryCount = static_cast<uint32t>(kSpec.size()),
   .pMapEntries   = kSpec.data(),
   .dataSize      = sizeof(Constants),
   .pData         = &Constants,
  };

  const VkPipelineColorBlendAttachmentState    Blend         = hud::makePremultipliedBlendState();
  const VkPipelineInputAssemblyStateCreateInfo InputAssembly = hud::makeTriangleStripState();

  util::SwvkBuiltInGraphicsState               state;
  state.vs               = util::SwvkBuiltInShaderStage(shaders::kCursorVert);
  state.fs               = util::SwvkBuiltInShaderStage(shaders::kCursorFrag, &SpecInfo);
  state.colorFormats[0U] = key.dstFormat;
  state.iaState          = &InputAssembly;
  state.cbAttachment     = &Blend;

  return m_device->createBuiltInGraphicsPipeline(m_cursor_layout, state);
}

auto SwvkSwapchainBlitter::getCursorPipeline(const SwvkCursorPipelineKey& key) -> VkPipeline {
  if (const auto Entry = m_cursor_pipelines.find(key); Entry != m_cursor_pipelines.end()) {
    return Entry->second;
  }

  return m_cursor_pipelines.try_emplace(key, createCursorPipeline(key)).first->second;
}

DAKTLIB_END_NAMESPACE_SWVK
