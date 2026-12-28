/// @file context_clear.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Clears of the context: deferred to a render pass, inside of one, and on their own
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <optional>
#include <span>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_helpers.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/meta_clear.hxx>
#include <swtor-vk/objects.hxx>
#include <swtor-vk/renderpass.hxx>
#include <swtor-vk/util.hxx>
#include <util/small_vector.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// A clear value as words. For depth-stencil values, the first is depth and the second is stencil.
using ClearWords = dakt::array<uint32t, 4U>;

static_assert(sizeof(ClearWords) == sizeof(VkClearValue));

[[nodiscard]] auto toColor(const VkClearValue& value) noexcept -> VkClearColorValue {
  return dakt::bit_cast<VkClearColorValue>(value);
}

[[nodiscard]] auto toDepthStencil(const VkClearValue& value) noexcept -> VkClearDepthStencilValue {
  const auto Words = dakt::bit_cast<ClearWords>(value);
  return {.depth = dakt::bit_cast<float>(Words[0U]), .stencil = Words[1U]};
}

/// @brief Replaces the parts of a clear value that belong to the given aspects
void mergeClearValue(VkClearValue&       value,
                     const VkClearValue& source,
                     VkImageAspectFlags  aspects) noexcept {
  if ((aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0U) {
    value = source;
    return;
  }

  const auto Source = dakt::bit_cast<ClearWords>(source);
  auto       words  = dakt::bit_cast<ClearWords>(value);

  if ((aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
    words[0U] = Source[0U];
  }

  if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
    words[1U] = Source[1U];
  }

  value = dakt::bit_cast<VkClearValue>(words);
}

/// @returns The value with its color components in the order that the image has them
[[nodiscard]] auto swizzleClearValue(const SwvkImageView& view,
                                     VkImageAspectFlags   aspects,
                                     const VkClearValue&  value) noexcept -> VkClearValue {
  if ((aspects & VK_IMAGE_ASPECT_COLOR_BIT) == 0U) {
    return value;
  }

  return dakt::bit_cast<VkClearValue>(util::swizzleClearColor(
    toColor(value), util::invertComponentMapping(view.info().unpackSwizzle())));
}

[[nodiscard]] auto determineClearStoreOp(VkAttachmentLoadOp loadOp) noexcept
  -> VkAttachmentStoreOp {
  if (loadOp == VK_ATTACHMENT_LOAD_OP_NONE) {
    return VK_ATTACHMENT_STORE_OP_NONE;
  }

  if (loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE) {
    return VK_ATTACHMENT_STORE_OP_DONT_CARE;
  }

  return VK_ATTACHMENT_STORE_OP_STORE;
}

/// @returns How to load an aspect that is cleared, discarded, or neither
[[nodiscard]] auto determineLoadOp(VkImageAspectFlagBits aspect,
                                   VkImageAspectFlags    clearAspects,
                                   VkImageAspectFlags    discardAspects,
                                   VkAttachmentLoadOp    otherwise) noexcept -> VkAttachmentLoadOp {
  if ((clearAspects & aspect) != 0U) {
    return VK_ATTACHMENT_LOAD_OP_CLEAR;
  }

  return (discardAspects & aspect) != 0U ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : otherwise;
}

/// @brief Moves a clear or discard of one aspect into the load operation of an attachment
void hoistInlineClear(SwvkDeferredClear&         clear,
                      VkRenderingAttachmentInfo& attachment,
                      VkImageAspectFlagBits      aspect) noexcept {
  if ((clear.clearAspects & aspect) != 0U) {
    attachment.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.clearValue  = clear.clearValue;

    clear.clearAspects    &= ~static_cast<VkImageAspectFlags>(aspect);
  } else if ((clear.discardAspects & aspect) != 0U) {
    attachment.loadOp     = VK_ATTACHMENT_LOAD_OP_DONT_CARE;

    clear.discardAspects &= ~static_cast<VkImageAspectFlags>(aspect);
  }
}

/// @brief Tracks the attachments that a clear inside of a render pass writes
void trackClear(SwvkAttachmentMask& mask, VkImageAspectFlags aspects, uint32t colorIndex) noexcept {
  if ((aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0U) {
    mask.trackColorWrite(colorIndex);
  }

  if ((aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
    mask.trackDepthWrite();
  }

  if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
    mask.trackStencilWrite();
  }
}

/// @returns An attachment without load and store operations
[[nodiscard]] auto makeAttachment(SwvkImageView& view, const VkClearValue& value)
  -> VkRenderingAttachmentInfo {
  auto attachment =
    vk::makeStruct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
  attachment.imageView   = view.handle();
  attachment.imageLayout = view.getLayout();
  attachment.clearValue  = value;
  return attachment;
}

} // namespace

struct SwvkContext::ClearHelpers {
    /// @brief Executes one clear of a batch in a render pass of its own
    static void
    performClear(const SwvkContext& context, SwvkCmdBuffer cmdBuffer, const SwvkClearInfo& entry) {
      constexpr uint32t        kLabelColor = 0xE6F0DCU;

      SwvkImageView&           view        = *entry.view;
      const VkImageAspectFlags Aspects     = view.info().aspects;

      const bool               bLateClear  = context.m_device->perfHints().renderPassClearFormatBug
                                             && view.info().format
                                             != view.image()->info().format;

      SharedHelpers::beginLabel(
        context, kLabelColor, "Clear render target", {view.image()->info().debugName}, cmdBuffer);

      // Set up a temporary render pass to execute the clear
      VkRenderingAttachmentInfo attachmentInfo = makeAttachment(view, entry.clearValue);
      VkRenderingAttachmentInfo stencilInfo    = attachmentInfo;

      const VkExtent3D          Extent         = view.mipLevelExtent(0U);

      auto renderingInfo = vk::makeStruct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
      renderingInfo.renderArea.extent = {.width = Extent.width, .height = Extent.height};
      renderingInfo.layerCount        = view.info().layerCount;

      if (((entry.clearAspects | entry.discardAspects) & kDepthStencilAspects) != 0U) {
        if ((Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
          renderingInfo.pDepthAttachment = &attachmentInfo;

          attachmentInfo.loadOp          = entry.loadOp;
          attachmentInfo.storeOp         = determineClearStoreOp(entry.loadOp);
        }

        if ((Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
          renderingInfo.pStencilAttachment = &stencilInfo;

          stencilInfo.loadOp               = entry.loadOpS;
          stencilInfo.storeOp              = determineClearStoreOp(entry.loadOpS);
        }
      } else {
        attachmentInfo.loadOp  = entry.loadOp;
        attachmentInfo.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

        if (bLateClear && entry.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) {
          attachmentInfo.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }

        renderingInfo.colorAttachmentCount = 1U;
        renderingInfo.pColorAttachments    = &attachmentInfo;
      }

      context.m_cmd->cmdBeginRendering(cmdBuffer, renderingInfo);

      if (bLateClear) {
        const VkClearAttachment ClearInfo = {
         .aspectMask      = entry.clearAspects,
         .colorAttachment = 0U,
         .clearValue      = entry.clearValue,
        };
        const VkClearRect ClearRect = {
         .rect           = renderingInfo.renderArea,
         .baseArrayLayer = 0U,
         .layerCount     = renderingInfo.layerCount,
        };

        context.m_cmd->cmdClearAttachments(
          cmdBuffer, dakt::span(&ClearInfo, 1U), dakt::span(&ClearRect, 1U));
      }

      context.m_cmd->cmdEndRendering(cmdBuffer);

      SharedHelpers::endLabel(context, cmdBuffer);
    }

    /// @brief Folds what it can of a clear or discard into the render pass that is being recorded
    ///
    /// Only aspects that the render pass has not used yet, and only with a secondary command
    /// buffer, since the render pass has not really begun then.
    /// @param context The context
    /// @param clear The clear. What was folded is taken out of it.
    /// @param aspects Aspects that the clear had at first
    /// @param colorIndex Index of the color attachment, if it is one
    static void hoistClear(SwvkContext&       context,
                           SwvkDeferredClear& clear,
                           VkImageAspectFlags aspects,
                           uint32t            colorIndex) noexcept {
      const SwvkAttachmentMask& mask          = context.m_state.om.attachmentMask;
      SwvkRenderingInfo&        renderingInfo = context.m_state.om.renderingInfo;

      if ((aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0U) {
        if (mask.getColorAccess(colorIndex) == SwvkAccess::kNone) {
          hoistInlineClear(clear, renderingInfo.color[colorIndex], VK_IMAGE_ASPECT_COLOR_BIT);
        }
      } else {
        if (mask.getDepthAccess() == SwvkAccess::kNone) {
          hoistInlineClear(clear, renderingInfo.depth, VK_IMAGE_ASPECT_DEPTH_BIT);
        }

        if (mask.getStencilAccess() == SwvkAccess::kNone) {
          hoistInlineClear(clear, renderingInfo.stencil, VK_IMAGE_ASPECT_STENCIL_BIT);
        }
      }
    }

    /// @returns Index of a color attachment, or 0 for the depth-stencil attachment and for discards
    ///          of a view that is not bound
    [[nodiscard]] static auto getColorIndex(const SwvkContext& context,
                                            int32t             attachmentIndex,
                                            VkImageAspectFlags aspects) -> uint32t {
      if ((aspects & VK_IMAGE_ASPECT_COLOR_BIT) == 0U || attachmentIndex < 0) {
        return 0U;
      }

      return static_cast<uint32t>(context.m_state.om.framebufferInfo.getColorAttachmentIndex(
        static_cast<uint32t>(attachmentIndex)));
    }

    /// @brief Clears a part of a view in a render pass of its own
    static void clearSeparately(SwvkContext&        context,
                                SwvkImageView&      view,
                                const VkRect2D&     rect,
                                VkImageAspectFlags  aspects,
                                const VkClearValue& value) {
      context.endRenderPass(true);

      SharedHelpers::beginLabel(
        context, kMetaOpLabelColor, "Clear view", {view.image()->info().debugName});

      // Use render area to limit the actual clear region
      VkRenderingAttachmentInfo attachmentInfo = makeAttachment(view, value);
      attachmentInfo.loadOp                    = VK_ATTACHMENT_LOAD_OP_CLEAR;
      attachmentInfo.storeOp                   = VK_ATTACHMENT_STORE_OP_STORE;

      VkRenderingAttachmentInfo stencilInfo    = attachmentInfo;

      auto renderingInfo       = vk::makeStruct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
      renderingInfo.renderArea = rect;
      renderingInfo.layerCount = view.info().layerCount;

      VkPipelineStageFlags2    clearStages = 0U;
      VkAccessFlags2           clearAccess = 0U;

      const VkImageAspectFlags ViewAspects = view.info().aspects;

      if ((ViewAspects & kDepthStencilAspects) != 0U) {
        clearStages = kDepthStages;
        clearAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

        if ((ViewAspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
          renderingInfo.pDepthAttachment = &attachmentInfo;
        }

        if ((ViewAspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
          renderingInfo.pStencilAttachment = &stencilInfo;
        }

        if (ViewAspects != aspects) {
          const bool bSeparate = SharedHelpers::hasSeparateAccess(context);

          if (!bSeparate) {
            clearAccess |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
          }

          if ((aspects & VK_IMAGE_ASPECT_DEPTH_BIT) == 0U) {
            preserveAspect(attachmentInfo, bSeparate);
          }

          if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) == 0U) {
            preserveAspect(stencilInfo, bSeparate);
          }
        }
      } else {
        clearStages                        = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        clearAccess                        = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

        renderingInfo.colorAttachmentCount = 1U;
        renderingInfo.pColorAttachments    = &attachmentInfo;
      }

      const SwvkResourceAccess Access(view, clearStages, clearAccess, false);
      context.syncResources(SwvkCmdBuffer::kExecBuffer, AccessBatch(&Access, 1U));

      context.m_cmd->cmdBeginRendering(SwvkCmdBuffer::kExecBuffer, renderingInfo);
      context.m_cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

      SharedHelpers::endLabel(context);
    }

    /// @brief Clears a part of an attachment in the current render pass, or in a new one
    static void clearAttachment(SwvkContext&             context,
                                const Rc<SwvkImageView>& view,
                                int32t                   attachmentIndex,
                                const VkRect2D&          rect,
                                VkImageAspectFlags       aspects,
                                const VkClearValue&      value) {
      SwvkOutputMergerState& om = context.m_state.om;

      // Make sure the render pass is active so that we can actually perform the clear
      context.beginRenderPass();

      if (context.findOverlappingDeferredClear(*view->image(), view->imageSubresources())
          != nullptr) {
        context.flushClearsInline();
      }

      // Inline clears may affect render area
      om.adjustRenderArea(rect, true);

      const SwvkFramebufferSize Size       = om.framebufferInfo.size();
      const uint32t             ColorIndex = getColorIndex(context, attachmentIndex, aspects);

      SwvkDeferredClear         clearInfo;
      clearInfo.imageView    = view;
      clearInfo.clearAspects = aspects;
      clearInfo.clearValue   = value;

      // Check whether we can fold the clear into the current render pass. This is the case when the
      // framebuffer size matches the clear size, even if the clear itself does not cover the entire
      // view, and if the view has not been accessed yet.
      if (context.m_flags.test(SwvkContextFlag::kGpRenderPassSecondaryCmd)
          && rect.extent
          == VkExtent2D{.width = Size.width, .height = Size.height}) {
        hoistClear(context, clearInfo, aspects, ColorIndex);
      }

      // If we hoisted everything, there's nothing left to do
      if (clearInfo.clearAspects == 0U) {
        return;
      }

      trackClear(om.attachmentMask, clearInfo.clearAspects, ColorIndex);

      // Perform the actual clear operation
      const VkClearAttachment Clear = {
       .aspectMask      = aspects,
       .colorAttachment = ColorIndex,
       .clearValue      = value,
      };
      const VkClearRect ClearRect = {
       .rect           = rect,
       .baseArrayLayer = 0U,
       .layerCount     = view->info().layerCount,
      };

      context.m_cmd->cmdClearAttachments(
        SwvkCmdBuffer::kExecBuffer, dakt::span(&Clear, 1U), dakt::span(&ClearRect, 1U));
    }
};

void SwvkContext::clearRenderTarget(const SwvkAttachment& attachment,
                                    VkImageAspectFlags    clearAspects,
                                    VkClearValue          clearValue,
                                    VkImageAspectFlags    discardAspects) {
  const Rc<SwvkImageView>& view = attachment.view;

  // Make sure the color components are ordered correctly
  clearValue                    = swizzleClearValue(*view, clearAspects, clearValue);

  // Check whether the render target view is an attachment of the current framebuffer and is
  // included entirely. If not, we need to create a temporary framebuffer.
  int32t attachmentIndex        = -1;

  if (m_state.om.framebufferInfo.isFullSize(view)) {
    attachmentIndex = m_state.om.framebufferInfo.findAttachment(view);
  }

  if (attachmentIndex < 0) {
    // Suspend works here because we'll end up with one of these scenarios:
    // 1) The render pass gets ended for good, in which case we emit barriers
    // 2) The clear gets folded into render pass ops, so the layout is correct
    // 3) The clear gets executed separately, in which case updateRenderTargets will indirectly emit
    //    barriers for the given render target.
    // If there is overlap, we need to explicitly transition affected attachments.
    endRenderPass(true);
  } else if (!m_state.om.framebufferInfo.isWritable(static_cast<uint32t>(attachmentIndex),
                                                    clearAspects)
             && m_flags.test(SwvkContextFlag::kGpRenderPassActive)) {
    // We cannot inline clears if the clear aspects are not writable. End the render pass on the
    // next draw to ensure that the image gets cleared.
    m_flags.set(SwvkContextFlag::kGpRenderPassNeedsFlush);
  }

  // Unconditionally defer clears until either the next render pass, or the next draw if there is no
  // reason to interrupt the render pass. This is useful to adjust store ops for tilers, and ensures
  // that pending resolves are handled correctly.
  if (discardAspects != 0U) {
    deferDiscard(view, discardAspects);
  }

  if (clearAspects != 0U) {
    deferClear(view, clearAspects, clearValue);
  }

  // Invalidate implicit resolves
  if (view->isMultisampled()) {
    VkImageSubresourceRange subresources = view->imageSubresources();
    subresources.aspectMask              = clearAspects;

    m_implicit_resolves.invalidate(*view->image(), subresources);
  }
}

void SwvkContext::clearImageView(const Rc<SwvkImageView>& imageView,
                                 VkOffset3D               offset,
                                 VkExtent3D               extent,
                                 VkImageAspectFlags       aspect,
                                 VkClearValue             value) {
  constexpr VkImageUsageFlags kAttachmentUsage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  const VkImageUsageFlags ViewUsage = imageView->info().usage;

  // Upstream orders the color components here. For clears of a whole view, clearRenderTarget does
  // it once more then, which swaps components back that were swapped.
  if ((ViewUsage & kAttachmentUsage) != 0U) {
    clearImageViewFb(imageView, offset, extent, aspect, value);
  } else if ((ViewUsage & VK_IMAGE_USAGE_STORAGE_BIT) != 0U) {
    clearImageViewCs(imageView, offset, extent, swizzleClearValue(*imageView, aspect, value));
  }

  if (imageView->isMultisampled()) {
    VkImageSubresourceRange subresources = imageView->imageSubresources();
    subresources.aspectMask              = aspect;

    m_implicit_resolves.invalidate(*imageView->image(), subresources);
  }
}

auto SwvkContext::batchClear(const Rc<SwvkImageView>& imageView,
                             int32t                   attachmentIndex,
                             VkImageAspectFlags       discardAspects,
                             VkImageAspectFlags       clearAspects,
                             VkClearValue             clearValue) -> dakt::optional<SwvkClearInfo> {
  const VkAttachmentLoadOp Unused  = SharedHelpers::hasSeparateAccess(*this)
                                       ? VK_ATTACHMENT_LOAD_OP_NONE
                                       : VK_ATTACHMENT_LOAD_OP_LOAD;

  const VkAttachmentLoadOp ColorOp = determineLoadOp(
    VK_IMAGE_ASPECT_COLOR_BIT, clearAspects, discardAspects, VK_ATTACHMENT_LOAD_OP_LOAD);
  const VkAttachmentLoadOp DepthOp =
    determineLoadOp(VK_IMAGE_ASPECT_DEPTH_BIT, clearAspects, discardAspects, Unused);
  const VkAttachmentLoadOp StencilOp =
    determineLoadOp(VK_IMAGE_ASPECT_STENCIL_BIT, clearAspects, discardAspects, Unused);

  const VkImageAspectFlags Aspects = clearAspects | discardAspects;

  // Do not fold the clear/discard into the render pass if any of the affected aspects isn't
  // writable. We can only hit this particular path when starting a render pass, so we can safely
  // manipulate load layouts here.
  const bool bFold =
    attachmentIndex
    >= 0
    && m_state.om.framebufferInfo.isWritable(static_cast<uint32t>(attachmentIndex), Aspects);

  if (!bFold) {
    // Completely ignore pure discards here if we can't fold them into the next render pass, since
    // all we'd do is add an extra barrier for no reason.
    if (clearAspects == 0U) {
      return dakt::nullopt;
    }

    const bool bDepthStencil = (Aspects & kDepthStencilAspects) != 0U;

    return SwvkClearInfo{
     .view           = imageView,
     .loadOp         = bDepthStencil ? DepthOp : ColorOp,
     .loadOpS        = bDepthStencil ? StencilOp : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
     .clearValue     = clearValue,
     .clearAspects   = clearAspects,
     .discardAspects = discardAspects,
    };
  }

  // Perform the operation when starting the next render pass
  SwvkRenderPassOps& ops = m_state.om.renderPassOps;

  if ((Aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0U) {
    ops.colorOps[ClearHelpers::getColorIndex(*this, attachmentIndex, Aspects)] = {
     .loadOp     = ColorOp,
     .clearValue = toColor(clearValue),
    };
  }

  if ((Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
    ops.depthOps.loadOpD          = DepthOp;
    ops.depthOps.clearValue.depth = toDepthStencil(clearValue).depth;
  }

  if ((Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
    ops.depthOps.loadOpS            = StencilOp;
    ops.depthOps.clearValue.stencil = toDepthStencil(clearValue).stencil;
  }

  return dakt::nullopt;
}

void SwvkContext::performClears(const SwvkClearBatch& batch) {
  constexpr usize kEmbeddedAccesses = 16U;

  // Batch barriers and try to hoist clears if possible
  SmallVector<SwvkResourceAccess, kEmbeddedAccesses> accessBatch;

  for (const SwvkClearInfo& entry : batch.entries()) {
    const VkImageAspectFlags Aspects       = entry.clearAspects | entry.discardAspects;
    const bool               bDepthStencil = (Aspects & kDepthStencilAspects) != 0U;

    accessBatch.emplace_back(
      *entry.view,
      bDepthStencil ? kDepthStages : VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
      bDepthStencil
        ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
            | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT
        : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
      Aspects == entry.view->info().aspects);
  }

  const AccessBatch   Accesses(accessBatch.data(), accessBatch.size());
  const SwvkCmdBuffer CmdBuffer = prepareOutOfOrderTransfer(SwvkCmdBuffer::kInitBuffer, Accesses);

  // Without flushing clears, since that is what this does
  syncResources(CmdBuffer, Accesses, false);

  // Execute clears
  for (const SwvkClearInfo& entry : batch.entries()) {
    ClearHelpers::performClear(*this, CmdBuffer, entry);
  }
}

void SwvkContext::deferClear(const Rc<SwvkImageView>& imageView,
                             VkImageAspectFlags       clearAspects,
                             VkClearValue             clearValue) {
  for (SwvkDeferredClear& entry : m_deferred_clears) {
    if (entry.imageView->matchesView(imageView)) {
      entry.imageView       = imageView;
      entry.discardAspects &= ~clearAspects;
      entry.clearAspects   |= clearAspects;

      mergeClearValue(entry.clearValue, clearValue, clearAspects);
      return;
    }

    if (entry.imageView->checkSubresourceOverlap(imageView)) {
      // Executes all deferred clears, so the list is empty afterwards
      endRenderPass(false);
      break;
    }
  }

  m_deferred_clears.push_back({
   .imageView      = imageView,
   .discardAspects = 0U,
   .clearAspects   = clearAspects,
   .clearValue     = clearValue,
  });
}

void SwvkContext::deferDiscard(const Rc<SwvkImageView>& imageView,
                               VkImageAspectFlags       discardAspects) {
  for (SwvkDeferredClear& entry : m_deferred_clears) {
    if (entry.imageView->matchesView(imageView)) {
      entry.imageView       = imageView;
      entry.discardAspects |= discardAspects;
      entry.clearAspects   &= ~discardAspects;
      return;
    }

    if (entry.imageView->checkSubresourceOverlap(imageView)) {
      endRenderPass(false);
      break;
    }
  }

  m_deferred_clears.push_back({
   .imageView      = imageView,
   .discardAspects = discardAspects,
   .clearAspects   = 0U,
   .clearValue     = {},
  });
}

void SwvkContext::flushClearsInline() {
  SmallVector<VkClearAttachment, kMaxNumAttachments> attachments;

  for (SwvkDeferredClear& clear : m_deferred_clears) {
    // If we end up here, the image is guaranteed to be bound and writable.
    const VkImageAspectFlags Aspects = clear.clearAspects | clear.discardAspects;
    const int32t  AttachmentIndex    = m_state.om.framebufferInfo.findAttachment(clear.imageView);
    const uint32t ColorIndex         = ClearHelpers::getColorIndex(*this, AttachmentIndex, Aspects);

    // If the attachment hasn't been used for rendering yet, and if we're inside a render pass using
    // secondary command buffers, we can fold the clear or discard into the render pass itself.
    if (m_flags.test(SwvkContextFlag::kGpRenderPassSecondaryCmd)) {
      ClearHelpers::hoistClear(*this, clear, Aspects, ColorIndex);
    }

    // Ignore discards here, we can't do anything useful with those without interrupting the render
    // pass again.
    if (clear.clearAspects == 0U) {
      continue;
    }

    attachments.push_back({
     .aspectMask      = clear.clearAspects,
     .colorAttachment = ColorIndex,
     .clearValue      = clear.clearValue,
    });

    trackClear(m_state.om.attachmentMask, clear.clearAspects, ColorIndex);
  }

  if (!attachments.empty()) {
    const SwvkFramebufferSize Size      = m_state.om.framebufferInfo.size();
    const VkClearRect         ClearRect = {
     .rect           = {.offset = {}, .extent = {.width = Size.width, .height = Size.height}},
     .baseArrayLayer = 0U,
     .layerCount     = Size.layers,
    };

    m_cmd->cmdClearAttachments(SwvkCmdBuffer::kExecBuffer,
                               dakt::span(attachments.data(), attachments.size()),
                               dakt::span(&ClearRect, 1U));

    m_state.om.adjustRenderArea(ClearRect.rect, true);
  }

  m_deferred_clears.clear();
}

void SwvkContext::flushClears(bool useRenderPass) {
  SwvkClearBatch clearBatch;

  for (const SwvkDeferredClear& clear : m_deferred_clears) {
    int32t attachmentIndex = -1;

    // Don't try to fuse clears when there are feedback loops. If we clear the area being read,
    // there needs to be a barrier in between the clear and the first draw.
    if (useRenderPass
        && m_state.om.framebufferInfo.isFullSize(clear.imageView)
        && (m_state.gp.state.om.feedbackLoop() & clear.imageView->info().aspects)
        == 0U) {
      attachmentIndex = m_state.om.framebufferInfo.findAttachment(clear.imageView);
    }

    clearBatch.add(batchClear(clear.imageView,
                              attachmentIndex,
                              clear.discardAspects,
                              clear.clearAspects,
                              clear.clearValue));
  }

  m_deferred_clears.clear();

  if (!clearBatch.empty()) {
    performClears(clearBatch);
  }
}

void SwvkContext::clearImageViewFb(const Rc<SwvkImageView>& imageView,
                                   VkOffset3D               offset,
                                   VkExtent3D               extent,
                                   VkImageAspectFlags       aspect,
                                   VkClearValue             value) {
  // Ensure that the clear region is actually within the bounds of the given view
  const VkExtent3D MipExtent = imageView->mipLevelExtent(0U);

  offset.x                   = dakt::clamp(offset.x, 0, static_cast<int32t>(MipExtent.width));
  offset.y                   = dakt::clamp(offset.y, 0, static_cast<int32t>(MipExtent.height));

  extent.width  = dakt::min(extent.width, MipExtent.width - static_cast<uint32t>(offset.x));
  extent.height = dakt::min(extent.height, MipExtent.height - static_cast<uint32t>(offset.y));

  if (extent.width == 0U || extent.height == 0U) [[unlikely]] {
    return;
  }

  // Use regular render target clear path if we're clearing the entire view to hit some additional
  // optimizations. It orders the color components itself.
  if (extent == MipExtent) {
    clearRenderTarget({.view = imageView}, aspect, value, 0U);
    return;
  }

  value = swizzleClearValue(*imageView, aspect, value);

  // Find out if the render target view is currently bound, so that we can avoid spilling the render
  // pass if it is. Don't try to use the render pass if the framebuffer size is too small.
  updateRenderTargets();

  const SwvkFramebufferInfo& framebufferInfo = m_state.om.framebufferInfo;
  const SwvkFramebufferSize  Size            = framebufferInfo.size();
  int32t                     attachmentIndex = -1;

  // Upstream does not compare the number of layers, which are fewer than those of the view if
  // another attachment has fewer. The others would not be cleared.
  if (static_cast<uint32t>(offset.x)
      + extent.width
      <= Size.width
      && static_cast<uint32t>(offset.y)
      + extent.height
      <= Size.height
      && imageView->info().layerCount
      <= Size.layers) {
    attachmentIndex = framebufferInfo.findAttachment(imageView);
  }

  const VkRect2D Rect = {
   .offset = {        .x = offset.x,           .y = offset.y},
   .extent = {.width = extent.width, .height = extent.height},
  };

  if (attachmentIndex
      >= 0
      && framebufferInfo.isWritable(static_cast<uint32t>(attachmentIndex), aspect)) {
    ClearHelpers::clearAttachment(*this, imageView, attachmentIndex, Rect, aspect, value);
  } else {
    ClearHelpers::clearSeparately(*this, *imageView, Rect, aspect, value);
  }
}

void SwvkContext::clearImageViewCs(const Rc<SwvkImageView>& imageView,
                                   VkOffset3D               offset,
                                   VkExtent3D               extent,
                                   VkClearValue             value) {

  const SwvkResourceAccess Access(
    *imageView,
    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
    VK_ACCESS_2_SHADER_WRITE_BIT,
    imageView->image()->isFullSubresource(
      vk::pickSubresourceLayers(imageView->imageSubresources(), 0U), extent));
  const AccessBatch   Batch(&Access, 1U);

  const SwvkCmdBuffer CmdBuffer = prepareOutOfOrderTransfer(SwvkCmdBuffer::kInitBuffer, Batch);

  if (CmdBuffer == SwvkCmdBuffer::kExecBuffer) {
    endRenderPass(true);
    unbindGraphicsPipeline();
  }

  syncResources(CmdBuffer, Batch);

  SharedHelpers::beginLabel(
    *this, kMetaOpLabelColor, "Clear view", {imageView->image()->info().debugName}, CmdBuffer);

  // Query pipeline objects to use for this clear operation
  const SwvkMetaClear Meta = m_common->metaClear().getPipeline({
   .viewType = imageView->info().viewType,
   .format   = imageView->info().format,
  });

  // Create a descriptor set pointing to the view
  SwvkDescriptorWrite imageDescriptor;
  imageDescriptor.descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  imageDescriptor.descriptor         = imageView->getDescriptor();

  // Prepare shader arguments
  const SwvkMetaClear::Args PushArgs = {
   .clearValue = toColor(value),
   .offset     = offset,
   .extent     = extent,
  };

  VkExtent3D workgroups = util::computeBlockCount(extent, Meta.workgroupSize);

  if (imageView->type()
      == VK_IMAGE_VIEW_TYPE_1D_ARRAY
      || imageView->type()
      == VK_IMAGE_VIEW_TYPE_2D_ARRAY) {
    workgroups.depth = imageView->subresources().layerCount;
  }

  m_cmd->cmdBindPipeline(CmdBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, Meta.pipeline);

  m_cmd->bindResources(CmdBuffer,
                       Meta.layout,
                       dakt::span(&imageDescriptor, 1U),
                       dakt::as_bytes(dakt::span(&PushArgs, 1U)));

  m_cmd->cmdDispatch(CmdBuffer, workgroups.width, workgroups.height, workgroups.depth);

  SharedHelpers::endLabel(*this, CmdBuffer);
}

DAKTLIB_END_NAMESPACE_SWVK
