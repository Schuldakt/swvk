/// @file framebuffer.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Render target sets, and what the pipeline and render pass need to know about them
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Index that stands for the depth-stencil target in the list of attachments
constexpr int32t kDepthAttachment = -1;

/// @returns Size of the first mip level that the view includes
auto computeRenderTargetSize(const SwvkImageView& view) noexcept -> SwvkFramebufferSize {
  const VkExtent3D Extent = view.mipLevelExtent(0U);
  return {.width = Extent.width, .height = Extent.height, .layers = view.info().layerCount};
}

/// @brief Computes the size of a framebuffer
///
/// Some games bind render targets of a different size and expect it to work, so this is the
/// minimum size.
auto computeRenderSize(const SwvkRenderTargets&   renderTargets,
                       const SwvkFramebufferSize& defaultSize) noexcept -> SwvkFramebufferSize {
  SwvkFramebufferSize minSize = defaultSize;

  const auto          Clamp   = [&minSize](const SwvkAttachment& attachment) noexcept -> void {
    if (attachment.view != nullptr) {
      const SwvkFramebufferSize Size = computeRenderTargetSize(*attachment.view);

      minSize.width                  = dakt::min(minSize.width, Size.width);
      minSize.height                 = dakt::min(minSize.height, Size.height);
      minSize.layers                 = dakt::min(minSize.layers, Size.layers);
    }
  };

  Clamp(renderTargets.depth);

  for (const SwvkAttachment& color : renderTargets.color) {
    Clamp(color);
  }

  return minSize;
}

} // namespace

SwvkFramebufferInfo::SwvkFramebufferInfo(SwvkRenderTargets          renderTargets,
                                         const SwvkFramebufferSize& defaultSize)
    : m_render_targets(dakt::move(renderTargets))
    , m_render_size(computeRenderSize(m_render_targets, defaultSize)) {
  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    addAttachment(m_render_targets.color[i], static_cast<int32t>(i));
  }

  addAttachment(m_render_targets.depth, kDepthAttachment);
}

void SwvkFramebufferInfo::addAttachment(const SwvkAttachment& attachment,
                                        int32t                colorIndex) noexcept {
  if (attachment.view != nullptr) {
    m_attachments[m_attachment_count]  = colorIndex;
    m_attachment_count                += 1U;
    m_sample_count                     = attachment.view->image()->info().sampleCount;
  }
}

auto SwvkFramebufferInfo::findAttachment(const Rc<SwvkImageView>& view) const noexcept -> int32t {
  for (uint32t i = 0U; i < m_attachment_count; i++) {
    if (getAttachment(i).view->matchesView(view)) {
      return static_cast<int32t>(i);
    }
  }

  return -1;
}

auto SwvkFramebufferInfo::isFullSize(const Rc<SwvkImageView>& view) const noexcept -> bool {
  return m_render_size == computeRenderTargetSize(*view);
}

auto SwvkFramebufferInfo::isWritable(uint32t attachmentIndex, VkImageAspectFlags aspects) const
  -> bool {
  const SwvkAttachment& attachment = getAttachment(attachmentIndex);

  if (attachment.view == nullptr) {
    return false;
  }

  // Check the layout that the view was created for, not the view that we actually selected for
  // rendering since that may lose information about the writable aspects.
  return (vk::getWritableAspectsForLayout(attachment.view->info().layout) & aspects) == aspects;
}

auto SwvkFramebufferInfo::getRtInfo() const -> SwvkRtInfo {
  VkImageAspectFlags depthStencilReadOnlyAspects = 0U;

  if (const Rc<SwvkImageView>& depth = m_render_targets.depth.view; depth != nullptr) {
    depthStencilReadOnlyAspects =
      depth->formatInfo()->aspectMask & ~vk::getWritableAspectsForLayout(depth->info().layout);
  }

  dakt::array<VkFormat, kMaxNumRenderTargets> colorFormats = {};

  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    colorFormats[i] = getColorFormat(i);
  }

  return {colorFormats, getDepthFormat(), depthStencilReadOnlyAspects};
}

DAKTLIB_END_NAMESPACE_SWVK
