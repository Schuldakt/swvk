/// @file context_renderpass.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Render passes of the context: attachments, load and store operations, and resolves
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <span>
#include <string>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_helpers.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/renderpass.hxx>
#include <swtor-vk/stats.hxx>
#include <swtor-vk/util.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns Whether an attachment with this load operation does not need its previous contents
[[nodiscard]] constexpr auto discardsContents(VkAttachmentLoadOp loadOp) noexcept -> bool {
  return loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR || loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE;
}

/// @brief Does not load what was never written
void discardUndefined(VkAttachmentLoadOp& loadOp) noexcept {
  if (loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) {
    loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  }
}

[[nodiscard]] constexpr auto storeOpFor(bool writable) noexcept -> VkAttachmentStoreOp {
  return writable ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_NONE;
}

[[nodiscard]] auto makeClearValue(const VkClearColorValue& color) noexcept -> VkClearValue {
  return dakt::bit_cast<VkClearValue>(color);
}

[[nodiscard]] auto makeClearValue(const VkClearDepthStencilValue& depthStencil) noexcept
  -> VkClearValue {
  // The union has the size of a color, which is twice that of this member
  return dakt::bit_cast<VkClearValue>(
    dakt::array<VkClearDepthStencilValue, 2U>{depthStencil, VkClearDepthStencilValue{}});
}

/// @brief Makes the next render pass keep the contents of all attachments
void resetRenderPassOps(SwvkRenderPassOps& ops) noexcept {
  ops.depthOps = {
   .loadOpD    = VK_ATTACHMENT_LOAD_OP_LOAD,
   .loadOpS    = VK_ATTACHMENT_LOAD_OP_LOAD,
   .clearValue = {},
  };
  ops.colorOps.fill({.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .clearValue = {}});
}

/// @brief Relaxes load and store operations of an attachment that is not written
void adjustAttachmentLoadStoreOps(VkRenderingAttachmentInfo& attachment,
                                  SwvkAccess                 access) noexcept {
  if (access == SwvkAccess::kNone) {
    // If the attachment is not accessed at all, we can set both the load and store op to NONE if
    // supported by the implementation
    attachment.loadOp  = VK_ATTACHMENT_LOAD_OP_NONE;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
  } else if (access == SwvkAccess::kRead) {
    // Unlike clears, we don't treat DONT_CARE as a write. If the attachment isn't written in this
    // pass but is read anyway, demote the store op to DONT_CARE as well.
    attachment.storeOp = attachment.loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE
                           ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                           : VK_ATTACHMENT_STORE_OP_NONE;
  }
}

[[nodiscard]] auto isCleared(const VkRenderingAttachmentInfo& attachment) noexcept -> bool {
  return attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
}

[[nodiscard]] auto isResolved(const VkRenderingAttachmentInfo& attachment) noexcept -> bool {
  return attachment.resolveImageView
         != VK_NULL_HANDLE
         && attachment.resolveMode
         != VK_RESOLVE_MODE_NONE;
}

void setResolve(VkRenderingAttachmentInfo& attachment,
                VkResolveModeFlagBits      mode,
                VkImageView                view,
                VkImageLayout              layout) noexcept {
  attachment.resolveMode        = mode;
  attachment.resolveImageView   = view;
  attachment.resolveImageLayout = layout;
}

/// @brief Adds a structure to the front of the chain of an attachment
template <typename T> void chainInfo(VkRenderingAttachmentInfo& attachment, T& info) noexcept {
  info.pNext = dakt::exchange(attachment.pNext, &info);
}

void enableFeedbackLoop(VkRenderingAttachmentInfo&       attachment,
                        VkAttachmentFeedbackLoopInfoEXT& info) noexcept {
  info = vk::makeStruct<VkAttachmentFeedbackLoopInfoEXT>(
    VK_STRUCTURE_TYPE_ATTACHMENT_FEEDBACK_LOOP_INFO_EXT);
  info.feedbackLoopEnable = VK_TRUE;
  chainInfo(attachment, info);
}

[[nodiscard]] auto hasFeedbackLoopUsage(const SwvkImageView& view) noexcept -> bool {
  return (view.image()->info().usage & VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT) != 0U;
}

/// @returns The name of an image for the label of a render pass
[[nodiscard]] auto imageName(const SwvkImageView& view) noexcept -> const char* {
  return labelName(view.image()->info().debugName);
}

} // namespace

struct SwvkContext::RenderPassHelpers {
    /// @brief What is only needed while a render pass begins. Points into itself.
    struct PassSetup {
        dakt::array<VkFormat, kMaxNumRenderTargets>          colorFormats       = {};
        dakt::array<VkClearAttachment, kMaxNumRenderTargets> lateClears         = {};
        uint32t                                              lateClearCount     = 0U;
        uint32t                                              colorCount         = 0U;
        bool                                                 hasInputAttachment = false;
        VkCommandBufferInheritanceRenderingInfo              inheritance =
          vk::makeStruct<VkCommandBufferInheritanceRenderingInfo>(
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO);
    };

    /// @brief Adds the access to the depth-stencil attachment
    static void
    acquireDepthTarget(SwvkContext& context, SwvkImageView& view, SwvkDepthAttachmentOps& ops) {
      const VkImageLayout   Layout = view.getLayout();

      VkPipelineStageFlags2 stages = kDepthStages;
      VkAccessFlags2        access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;

      if (Layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) {
        access |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      }

      if (Layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) {
        stages |= context.m_device->getShaderPipelineStages();
        access |= VK_ACCESS_2_SHADER_READ_BIT;
      }

      if (view.image()->queryLayout(view.imageSubresources()) == VK_IMAGE_LAYOUT_UNDEFINED) {
        discardUndefined(ops.loadOpD);
        discardUndefined(ops.loadOpS);
      }

      VkImageAspectFlags preserveAspects = view.info().aspects;

      if (discardsContents(ops.loadOpD)) {
        preserveAspects &= ~static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT);
      }

      if (discardsContents(ops.loadOpS)) {
        preserveAspects &= ~static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_STENCIL_BIT);
      }

      context.m_rt_access.emplace_back(view, stages, access, preserveAspects == 0U);
    }

    /// @brief Adds the access to a color attachment
    static void
    acquireColorTarget(SwvkContext& context, SwvkImageView& view, SwvkColorAttachmentOps& ops) {
      if (view.image()->queryLayout(view.imageSubresources()) == VK_IMAGE_LAYOUT_UNDEFINED) {
        discardUndefined(ops.loadOp);
      }

      context.m_rt_access.emplace_back(view,
                                       VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                       VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT
                                         | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
                                       discardsContents(ops.loadOp));
    }

    /// @returns Whether attachments that shaders read take a structure saying so. Without unified
    ///          layouts, the layout of the attachment does.
    [[nodiscard]] static auto usesFeedbackLoopInfo(const SwvkContext&   context,
                                                   const SwvkImageView& view) noexcept -> bool {
      return hasFeedbackLoopUsage(view)
             && context.m_device->features().khrUnifiedImageLayouts.unifiedImageLayouts
             != VK_FALSE;
    }

    /// @brief Fills in the info of a color attachment
    static void bindColorTarget(SwvkContext&                  context,
                                uint32t                       index,
                                SwvkImageView&                view,
                                const SwvkColorAttachmentOps& ops,
                                PassSetup&                    setup) {
      SwvkRenderingInfo&         renderingInfo = context.m_state.om.renderingInfo;
      VkRenderingAttachmentInfo& info          = renderingInfo.color[index];
      const SwvkImageCreateInfo& imageInfo     = view.image()->info();

      info.imageView                           = view.handle();
      info.imageLayout                         = view.getLayout();
      info.loadOp                              = ops.loadOp;
      info.storeOp                             = VK_ATTACHMENT_STORE_OP_STORE;

      if (ops.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) {
        info.clearValue = makeClearValue(ops.clearValue);

        if (context.m_device->perfHints().renderPassClearFormatBug
            && view.info().format
            != imageInfo.format) {
          info.loadOp                              = VK_ATTACHMENT_LOAD_OP_DONT_CARE;

          setup.lateClears[setup.lateClearCount++] = {
           .aspectMask      = VK_IMAGE_ASPECT_COLOR_BIT,
           .colorAttachment = index,
           .clearValue      = info.clearValue,
          };
        }
      }

      setup.colorFormats[index]              = view.info().format;
      setup.colorCount                       = index + 1U;
      setup.inheritance.rasterizationSamples = imageInfo.sampleCount;
      setup.hasInputAttachment =
        setup.hasInputAttachment || (imageInfo.usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) != 0U;

      if (usesFeedbackLoopInfo(context, view)) {
        enableFeedbackLoop(info, renderingInfo.colorFeedbackLoop[index]);
      }

      // Attachment flags are used to control sRGB resolves
      if (context.m_device->features().khrMaintenance10.maintenance10 != VK_FALSE) {
        auto& flagsInfo = renderingInfo.colorAttachmentFlags[index];
        flagsInfo       = vk::makeStruct<VkRenderingAttachmentFlagsInfoKHR>(
          VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_FLAGS_INFO_KHR);
        chainInfo(info, flagsInfo);
      }
    }

    /// @brief Fills in the infos of the depth and the stencil attachment, which are the same view
    static void bindDepthTarget(SwvkContext&                  context,
                                SwvkImageView&                view,
                                const SwvkDepthAttachmentOps& ops,
                                PassSetup&                    setup) {
      SwvkRenderingInfo&         renderingInfo = context.m_state.om.renderingInfo;
      VkRenderingAttachmentInfo& depth         = renderingInfo.depth;
      VkRenderingAttachmentInfo& stencil       = renderingInfo.stencil;

      const VkImageAspectFlags   Aspects       = view.info().aspects;
      VkImageAspectFlags         writable = vk::getWritableAspectsForLayout(view.info().layout);

      if (context.m_device->properties().khrMaintenance7.separateDepthStencilAttachmentAccess
          == VK_FALSE
          && writable
          != 0U) {
        writable = Aspects;
      }

      VkClearDepthStencilValue clearValue = {};

      depth.imageView                     = view.handle();
      depth.imageLayout                   = view.getLayout();
      depth.loadOp                        = ops.loadOpD;
      depth.storeOp = storeOpFor((writable & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U);

      if (ops.loadOpD == VK_ATTACHMENT_LOAD_OP_CLEAR) {
        clearValue.depth = ops.clearValue.depth;
        depth.clearValue = makeClearValue(clearValue);
        depth.storeOp    = VK_ATTACHMENT_STORE_OP_STORE;
      }

      if (usesFeedbackLoopInfo(context, view)) {
        enableFeedbackLoop(depth, renderingInfo.depthStencilFeedbackLoop);
      }

      // Including the chain
      stencil         = depth;
      stencil.loadOp  = ops.loadOpS;
      stencil.storeOp = storeOpFor((writable & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U);

      if (ops.loadOpS == VK_ATTACHMENT_LOAD_OP_CLEAR) {
        clearValue.stencil = ops.clearValue.stencil;
        stencil.clearValue = makeClearValue(clearValue);
        stencil.storeOp    = VK_ATTACHMENT_STORE_OP_STORE;
      }

      if ((Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
        renderingInfo.rendering.pDepthAttachment = &depth;
        setup.inheritance.depthAttachmentFormat  = view.info().format;
      }

      if ((Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
        renderingInfo.rendering.pStencilAttachment = &stencil;
        setup.inheritance.stencilAttachmentFormat  = view.info().format;
      }

      setup.inheritance.rasterizationSamples = view.image()->info().sampleCount;
    }

    /// @brief Fills in the info for the whole render pass and all attachments
    static void setupRenderingInfo(SwvkContext&               context,
                                   const SwvkFramebufferInfo& framebufferInfo,
                                   const SwvkRenderPassOps&   ops,
                                   PassSetup&                 setup) {
      SwvkRenderingInfo&        renderingInfo = context.m_state.om.renderingInfo;
      VkRenderingInfo&          rendering     = renderingInfo.rendering;
      const SwvkFramebufferSize Size          = framebufferInfo.size();
      const auto                Attachment =
        vk::makeStruct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);

      renderingInfo.color.fill(Attachment);
      renderingInfo.depth   = Attachment;
      renderingInfo.stencil = Attachment;

      rendering             = vk::makeStruct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
      rendering.renderArea.extent = {.width = Size.width, .height = Size.height};
      rendering.layerCount        = Size.layers;

      for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
        if (const auto& view = framebufferInfo.getColorTarget(i).view; view != nullptr) {
          bindColorTarget(context, i, *view, ops.colorOps[i], setup);
        }
      }

      if (const auto& view = framebufferInfo.getDepthTarget().view; view != nullptr) {
        bindDepthTarget(context, *view, ops.depthOps, setup);
      }

      if (setup.colorCount != 0U) {
        rendering.colorAttachmentCount            = setup.colorCount;
        rendering.pColorAttachments               = renderingInfo.color.data();
        setup.inheritance.colorAttachmentCount    = setup.colorCount;
        setup.inheritance.pColorAttachmentFormats = setup.colorFormats.data();
      }

      // Make sure we get compression with input attachments whenever possible
      const auto& features = context.m_device->features();

      if (setup.hasInputAttachment
          && features.khrMaintenance10.maintenance10
          != VK_FALSE
          && features.khrDynamicRenderingLocalRead.dynamicRenderingLocalRead
          != VK_FALSE) {
        rendering.flags |= VK_RENDERING_LOCAL_READ_CONCURRENT_ACCESS_CONTROL_BIT_KHR;
      }
    }

    /// @brief Tracks the attachments as written, also for implicit resolves
    static void trackRenderTargets(SwvkContext&               context,
                                   const SwvkFramebufferInfo& framebufferInfo) {
      for (uint32t i = 0U; i < framebufferInfo.numAttachments(); i++) {
        const SwvkImageView& view = *framebufferInfo.getAttachment(i).view;
        context.m_cmd->track(view.image(), SwvkAccess::kWrite);

        if (view.isMultisampled()) {
          VkImageSubresourceRange subresources = view.imageSubresources();

          if ((subresources.aspectMask & kDepthStencilAspects) != 0U) {
            subresources.aspectMask = vk::getWritableAspectsForLayout(view.info().layout);
          }

          context.m_implicit_resolves.invalidate(*view.image(), subresources);
        }
      }
    }

    /// @brief Does not store an attachment that is cleared or discarded after the render pass
    static void discardAttachment(SwvkContext&       context,
                                  int32t             colorIndex,
                                  VkImageAspectFlags aspects) noexcept {
      SwvkRenderingInfo& renderingInfo = context.m_state.om.renderingInfo;

      if (colorIndex < 0) {
        if ((aspects & VK_IMAGE_ASPECT_DEPTH_BIT)
            != 0U
            && renderingInfo.rendering.pDepthAttachment
            != nullptr) {
          renderingInfo.depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }

        if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT)
            != 0U
            && renderingInfo.rendering.pStencilAttachment
            != nullptr) {
          renderingInfo.stencil.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }
      } else if ((aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0U) {
        const auto Index = static_cast<uint32t>(colorIndex);

        if (Index < renderingInfo.rendering.colorAttachmentCount) {
          renderingInfo.color[Index].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }
      }
    }

    /// @returns Whether the current contents of a resolve destination may still be read by the
    ///          render pass that is about to be recorded
    [[nodiscard]] static auto needsNewStorage(const SwvkContext&             context,
                                              SwvkImage&                     image,
                                              const VkImageSubresourceRange& subresources) -> bool {
      constexpr VkPipelineStageFlags kGraphicsStages =
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;

      if ((image.info().stages & kGraphicsStages) == 0U) {
        return false;
      }

      // We never make MSAA passes unsynchronized, so this should be fine
      if (image.hasGfxStores()) {
        return context.resourceHasAccess(image, subresources, SwvkAccess::kRead, SwvkAccessOp())
               || context.resourceHasAccess(
                 image, subresources, SwvkAccess::kWrite, SwvkAccessOp());
      }

      image.trackGfxStores();
      return image.isTracked(context.m_tracking_id, SwvkAccess::kWrite);
    }

    /// @brief Gives a resolve destination new storage
    ///
    /// Deliberately doesn't go through @c invalidateImageWithUsage since we know we only need a
    /// subset of state invalidations here and that method may mess with render passes.
    /// @returns Whether there was memory for it
    [[nodiscard]] static auto
    replaceStorage(SwvkContext& context, SwvkImage& image, VkFormat format, bool isDepthStencil)
      -> bool {
      SwvkImageUsageInfo usageInfo;
      usageInfo.usage       = isDepthStencil ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                             : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      usageInfo.viewFormats = dakt::span(&format, 1U);

      Rc<SwvkResourceAllocation> storage =
        image.allocateStorageWithUsage(usageInfo, SwvkAllocationModes());

      if (storage == nullptr) [[unlikely]] {
        return false;
      }

      Rc<SwvkResourceAllocation> oldStorage =
        image.assignStorageWithUsage(dakt::move(storage), usageInfo);

      context.m_descriptor_state.dirtyViews(image.getShaderStages());

      image.resetTracking();

      context.m_cmd->track(dakt::move(oldStorage));
      return true;
    }

    /// @brief Turns a deferred resolve into a resolve attachment of the render pass
    /// @returns @c false if that is not possible. The resolve is executed after the render pass.
    [[nodiscard]] static auto foldResolve(SwvkContext&               context,
                                          uint32t                    attachment,
                                          const SwvkDeferredResolve& resolve) -> bool {
      SwvkRenderingInfo& renderingInfo = context.m_state.om.renderingInfo;

      // We can only fold the resolve into the render pass if all layers are to be resolved
      const uint32t LayerMask          = (2U << (renderingInfo.rendering.layerCount - 1U)) - 1U;

      if (resolve.layerMask != LayerMask) {
        return false;
      }

      // Work out the image layout to use for the attachment based on image usage
      const auto&              framebufferInfo = context.m_state.om.framebufferInfo;
      const Rc<SwvkImage>      SrcImage(framebufferInfo.getAttachment(attachment).view->image());
      const Rc<SwvkImage>      DstImage(resolve.imageView->image());

      const auto               DstSubresource = resolve.imageView->imageSubresources();
      const VkImageAspectFlags Aspects        = DstSubresource.aspectMask;
      const bool               bDepthStencil  = (Aspects & kDepthStencilAspects) != 0U;

      const VkImageLayout      NewLayout =
        DstImage->pickLayout(bDepthStencil ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                           : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

      const bool bFullWrite =
        (resolve.depthMode != VK_RESOLVE_MODE_NONE || (Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) == 0U)
        && (resolve.stencilMode
            != VK_RESOLVE_MODE_NONE
            || (Aspects & VK_IMAGE_ASPECT_STENCIL_BIT)
            == 0U);

      // If the application may have used the destination image as shader input in any way, we need
      // to preserve its contents throughout the render pass and allocate new backing storage for
      // the resolve attachment itself. This is only safe to do if we are actually writing all
      // destination subresources. On desktop there's no real point in allocating extra memory, just
      // do the resolve late instead.
      if (needsNewStorage(context, *DstImage, DstSubresource)
          && (DstSubresource
              != DstImage->getAvailableSubresources()
              || !bFullWrite
              || !DstImage->canRelocate()
              || !context.m_device->perfHints().preferRenderPassOps
              || !replaceStorage(
                context, *DstImage, resolve.imageView->info().format, bDepthStencil))) {
        return false;
      }

      // Record layout transition from default layout to attachment layout. Resolves of
      // depth-stencil attachments are performed with the stage and access of color attachments as
      // well. Upstream uses those of depth-stencil attachments, which does not synchronize them.
      constexpr VkPipelineStageFlags2 kStages = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
      constexpr VkAccessFlags2        kAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

      context.transitionImageLayout(SwvkCmdBuffer::kExecBuffer,
                                    *DstImage,
                                    DstSubresource,
                                    DstImage->info().stages,
                                    DstImage->info().access,
                                    NewLayout,
                                    kStages,
                                    kAccess,
                                    bFullWrite);

      // Record post-resolve barrier. This is not a layout transition.
      context.accessImage(SwvkCmdBuffer::kExecBuffer,
                          *DstImage,
                          DstSubresource,
                          NewLayout,
                          kStages,
                          kAccess,
                          NewLayout,
                          DstImage->info().stages,
                          DstImage->info().access,
                          SwvkAccessOp());

      const VkImageView View = resolve.imageView->handle();

      if (!bDepthStencil) {
        const auto Index = static_cast<usize>(framebufferInfo.getColorAttachmentIndex(attachment));

        setResolve(renderingInfo.color[Index], VK_RESOLVE_MODE_AVERAGE_BIT, View, NewLayout);
        renderingInfo.colorAttachmentFlags[Index].flags |= resolve.flags;
      } else {
        if (resolve.depthMode != VK_RESOLVE_MODE_NONE) {
          setResolve(renderingInfo.depth, resolve.depthMode, View, NewLayout);
        }

        if (resolve.stencilMode != VK_RESOLVE_MODE_NONE) {
          setResolve(renderingInfo.stencil, resolve.stencilMode, View, NewLayout);
        }
      }

      context.m_cmd->track(DstImage, SwvkAccess::kWrite);
      context.m_cmd->track(SrcImage, SwvkAccess::kRead);
      return true;
    }

    /// @brief Tracks attachment access for render pass clears and resolves
    /// @returns Whether there are any
    [[nodiscard]] static auto trackClearsAndResolves(SwvkContext& context) noexcept -> bool {
      const SwvkRenderingInfo& renderingInfo = context.m_state.om.renderingInfo;
      SwvkAttachmentMask&      mask          = context.m_state.om.attachmentMask;
      bool                     found         = false;

      for (uint32t i = 0U; i < renderingInfo.rendering.colorAttachmentCount; i++) {
        if (isCleared(renderingInfo.color[i])) {
          mask.trackColorWrite(i);
          found = true;
        }

        if (isResolved(renderingInfo.color[i])) {
          mask.trackColorRead(i);
          found = true;
        }
      }

      if (renderingInfo.rendering.pDepthAttachment != nullptr) {
        if (isCleared(renderingInfo.depth)) {
          mask.trackDepthWrite();
          found = true;
        }

        if (isResolved(renderingInfo.depth)) {
          mask.trackDepthRead();
          found = true;
        }
      }

      if (renderingInfo.rendering.pStencilAttachment != nullptr) {
        if (isCleared(renderingInfo.stencil)) {
          mask.trackStencilWrite();
          found = true;
        }

        if (isResolved(renderingInfo.stencil)) {
          mask.trackStencilRead();
          found = true;
        }
      }

      return found;
    }

    /// @brief Reduces the render area to what was rendered to
    static void trimRenderArea(SwvkContext& context) noexcept {
      const SwvkOutputMergerState& om        = context.m_state.om;
      VkRenderingInfo&             rendering = context.m_state.om.renderingInfo.rendering;

      if (om.renderAreaLo.x < om.renderAreaHi.x && om.renderAreaLo.y < om.renderAreaHi.y) {
        rendering.renderArea.offset = om.renderAreaLo;
        rendering.renderArea.extent = {
         .width  = static_cast<uint32t>(om.renderAreaHi.x - om.renderAreaLo.x),
         .height = static_cast<uint32t>(om.renderAreaHi.y - om.renderAreaLo.y),
        };
      } else {
        // This can only happen in render passes without rasterization since adjustRenderArea will
        // never be called in that case
        rendering.renderArea = {
         .offset = {     .x = 0,       .y = 0},
         .extent = {.width = 1U, .height = 1U},
        };
      }

      // If there are no layered clears or draws, set layer count to 1. May help reduce render pass
      // memory usage on some GPUs.
      if (!om.renderLayered) {
        rendering.layerCount = 1U;
      }
    }
};

void SwvkContext::beginRenderPass() {
  if (m_flags.test(SwvkContextFlag::kGpRenderPassActive)) {
    return;
  }

  prepareShaderReadableImages(true);

  // Make sure all graphics state gets reapplied on the next draw
  m_descriptor_state.dirtyStages(VK_SHADER_STAGE_ALL_GRAPHICS);

  m_flags.set(kGpDirtyCommandState);
  m_flags.set(SwvkContextFlag::kGpRenderPassActive, SwvkContextFlag::kGpDirtySpecDataBlock);
  m_flags.clr(SwvkContextFlag::kGpRenderPassSuspended, SwvkContextFlag::kGpIndependentSets);

  if (m_features.test(SwvkContextFeature::kDebugUtils)) [[unlikely]] {
    beginRenderPassDebugRegion();
  }

  renderPassBindFramebuffer(m_state.om.framebufferInfo, m_state.om.renderPassOps);

  // Don't discard image contents if we have to spill the current render pass
  resetRenderPassOps(m_state.om.renderPassOps);

  // Begin occlusion queries
  m_query_manager.beginQueries(m_cmd);
}

void SwvkContext::endRenderPass(bool suspend) {
  if (m_flags.test(SwvkContextFlag::kGpRenderPassActive)) {
    const bool bUnsynchronized = m_flags.test(SwvkContextFlag::kGpRenderPassUnsynchronized);

    m_flags.clr(SwvkContextFlag::kGpRenderPassActive,
                SwvkContextFlag::kGpRenderPassSideEffects,
                SwvkContextFlag::kGpRenderPassNeedsFlush,
                SwvkContextFlag::kGpRenderPassUnsynchronized);

    m_query_manager.endQueries(m_cmd);

    renderPassUnbindFramebuffer();

    if (suspend) {
      m_flags.set(SwvkContextFlag::kGpRenderPassSuspended);
    }

    // For unsynchronized passes, we have full barrier tracking info for all draws that were
    // performed. Otherwise, emit a barrier to prevent hazards with resources that were not tracked
    // due to perf reasons.
    if (!bUnsynchronized) {
      if (m_render_pass_barrier_src.stages != 0U) {
        accessMemory(SwvkCmdBuffer::kExecBuffer,
                     m_render_pass_barrier_src.stages,
                     m_render_pass_barrier_src.access,
                     m_render_pass_barrier_dst.stages,
                     m_render_pass_barrier_dst.access);

        m_render_pass_barrier_src = SwvkGlobalPipelineBarrier();
      }

      flushBarriers();
    }

    flushResolves();

    if (!suspend) {
      prepareShaderReadableImages(false);
    }

    if (m_features.test(SwvkContextFeature::kDebugUtils)) [[unlikely]] {
      popDebugRegion(util::SwvkDebugLabelType::kInternalRenderPass);
    }
  } else if (!suspend) {
    // We may be ending a previously suspended render pass
    m_flags.clr(SwvkContextFlag::kGpRenderPassSuspended);

    // Ensure that all shader readable images are ready to be read and in their default layout
    prepareShaderReadableImages(false);
  }
}

void SwvkContext::updateRenderTargets() {
  if (!m_flags.test(SwvkContextFlag::kGpDirtyRenderTargets)) {
    if (m_flags.test(SwvkContextFlag::kGpRenderPassNeedsFlush)) {
      // End render pass to flush pending resolves
      endRenderPass(true);
    }

    return;
  }

  m_flags.clr(SwvkContextFlag::kGpDirtyRenderTargets);

  // Do not bind any render targets if rasterizer discard is enabled. This may in some cases fix
  // oversynchronization and reduce pipeline permutations.
  const SwvkRenderTargets  NoAttachments;
  const SwvkRenderTargets& attachments =
    m_state.gp.flags.test(SwvkGraphicsPipelineFlag::kHasRasterizerDiscard)
      ? NoAttachments
      : m_state.om.renderTargets;

  // Only interrupt an active render pass if the render targets have actually changed since the last
  // update. There are cases where client APIs cannot know in advance that consecutive draws use the
  // same set of render targets.
  if (m_flags.test(SwvkContextFlag::kGpRenderPassActive)
      && !m_flags.test(SwvkContextFlag::kGpRenderPassNeedsFlush)
      && attachments
      == m_state.om.framebufferInfo.attachments()) {
    return;
  }

  // End active render pass and reset load/store ops for the new render targets
  SwvkFramebufferInfo framebufferInfo = makeFramebufferInfo(attachments);

  endRenderPass(true);
  resetRenderPassOps(m_state.om.renderPassOps);

  // Update relevant graphics pipeline state
  m_state.gp.state.ms.setSampleCount(framebufferInfo.getSampleCount());
  m_state.gp.state.rt = framebufferInfo.getRtInfo();

  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    const Rc<SwvkImageView>& view    = framebufferInfo.getColorTarget(i).view;
    VkComponentMapping       mapping = {};

    if (view != nullptr) {
      mapping = util::invertComponentMapping(view->info().unpackSwizzle());
    }

    m_state.gp.state.omSwizzle[i] = SwvkOmAttachmentSwizzle(mapping);
  }

  m_state.om.framebufferInfo = dakt::move(framebufferInfo);

  m_flags.set(SwvkContextFlag::kGpDirtyPipelineState);
}

void SwvkContext::acquireRenderTargets(const SwvkFramebufferInfo& framebufferInfo,
                                       SwvkRenderPassOps&         ops) {
  m_rt_access.clear();

  // Transition all images to the render layout as necessary
  if (const auto& view = framebufferInfo.getDepthTarget().view; view != nullptr) {
    RenderPassHelpers::acquireDepthTarget(*this, *view, ops.depthOps);
  }

  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    if (const auto& view = framebufferInfo.getColorTarget(i).view; view != nullptr) {
      RenderPassHelpers::acquireColorTarget(*this, *view, ops.colorOps[i]);
    }
  }

  const AccessBatch Batch(m_rt_access.data(), m_rt_access.size());

  // Try to perform the layout transitions on the init command buffer to avoid unnecessary
  // synchronization, especially around unsynchronized render passes with a clear. We can't use the
  // regular prepareOutOfOrderTransfer function here because that will ignore bound render targets.
  //
  // A synchronized pass has a barrier here anyway, so that is only worth it if there is a command
  // buffer for it already, see acquireResources. Upstream does not look at that.
  const bool    bSynchronized = !m_flags.test(SwvkContextFlag::kGpRenderPassUnsynchronized);
  SwvkCmdBuffer cmdBuffer = bSynchronized && m_init_acquires.isEmpty() ? SwvkCmdBuffer::kExecBuffer
                                                                       : SwvkCmdBuffer::kInitBuffer;

  for (const SwvkResourceAccess& access : Batch) {
    if (!prepareOutOfOrderTransition(*access.image)) {
      cmdBuffer = SwvkCmdBuffer::kExecBuffer;
    }
  }

  // For regularly synchronized render passes, emit barriers here. We need to do this even if there
  // are no layout transitions, since we don't track resource usage during render passes.
  if (bSynchronized) {
    flushBarriers();
  }

  // Ignore clears, we should already have processed all of them
  acquireResources(cmdBuffer, Batch, false);
}

void SwvkContext::releaseRenderTargets() {
  releaseResources(SwvkCmdBuffer::kExecBuffer, AccessBatch(m_rt_access.data(), m_rt_access.size()));

  m_rt_access.clear();
}

void SwvkContext::renderPassBindFramebuffer(const SwvkFramebufferInfo& framebufferInfo,
                                            SwvkRenderPassOps&         ops) {
  acquireRenderTargets(framebufferInfo, ops);

  m_state.om.attachmentMask.clear();

  RenderPassHelpers::PassSetup setup;
  RenderPassHelpers::setupRenderingInfo(*this, framebufferInfo, ops, setup);

  // Reset render area tracking, will be adjusted when drawing with viewports
  const SwvkFramebufferSize Size       = framebufferInfo.size();
  const bool                bLateClear = setup.lateClearCount != 0U;

  m_state.om.renderAreaLo              = {
   .x = static_cast<int32t>(Size.width),
   .y = static_cast<int32t>(Size.height),
  };
  m_state.om.renderAreaHi  = {.x = 0, .y = 0};
  m_state.om.renderLayered = bLateClear;

  if (bLateClear) {
    dakt::swap(m_state.om.renderAreaLo, m_state.om.renderAreaHi);
  }

  VkRenderingInfo& rendering = m_state.om.renderingInfo.rendering;

  // Some hardware will not work properly if we don't trim the render area, so unconditionally use
  // secondary command buffers on all tiler setups
  if (m_device->perfHints().preferRenderPassOps) {
    // The flags have to be the same in both places, except for the one below. Upstream leaves them
    // out here, which is invalid with input attachments.
    setup.inheritance.flags = rendering.flags;

    // Begin secondary command buffer on tiling GPUs so that subsequent resolve, discard and clear
    // commands can modify render pass ops
    m_flags.set(SwvkContextFlag::kGpRenderPassSecondaryCmd);

    auto inheritance = vk::makeStruct<VkCommandBufferInheritanceInfo>(
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO);
    inheritance.pNext  = &setup.inheritance;

    rendering.flags   |= VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;

    m_cmd->beginSecondaryCommandBuffer(inheritance);
  } else {
    // Begin rendering right away on regular GPUs
    m_cmd->cmdBeginRendering(SwvkCmdBuffer::kExecBuffer, rendering);
  }

  if (bLateClear) {
    const VkClearRect ClearRect = {
     .rect           = rendering.renderArea,
     .baseArrayLayer = 0U,
     .layerCount     = Size.layers,
    };

    m_cmd->cmdClearAttachments(SwvkCmdBuffer::kExecBuffer,
                               dakt::span(setup.lateClears).first(setup.lateClearCount),
                               dakt::span(&ClearRect, 1U));
  }

  RenderPassHelpers::trackRenderTargets(*this, framebufferInfo);

  m_cmd->addStatCtr(SwvkStatCounter::kCmdRenderPassCount, 1U);
}

void SwvkContext::renderPassUnbindFramebuffer() {
  if (m_flags.test(SwvkContextFlag::kGpRenderPassSecondaryCmd)) {
    m_flags.clr(SwvkContextFlag::kGpRenderPassSecondaryCmd);
    const VkCommandBuffer CmdBuffer = m_cmd->endSecondaryCommandBuffer();

    // Record scoped rendering commands with potentially modified store or resolve ops here
    flushRenderPassResolves();
    flushRenderPassDiscards();

    // Need information about clears, discards and resolve to set up the final load and store ops
    // for the pass
    finalizeLoadStoreOps();

    m_cmd->cmdBeginRendering(SwvkCmdBuffer::kExecBuffer, m_state.om.renderingInfo.rendering);
    m_cmd->cmdExecuteCommands(dakt::span(&CmdBuffer, 1U));
  }

  // End actual rendering command
  m_cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

  // Emit render target barriers
  releaseRenderTargets();
}

void SwvkContext::flushRenderPassDiscards() {
  if (m_deferred_clears.empty()) {
    return;
  }

  const SwvkFramebufferInfo& framebufferInfo = m_state.om.framebufferInfo;

  for (uint32t i = 0U; i < framebufferInfo.numAttachments(); i++) {
    const SwvkImageView& view = *framebufferInfo.getAttachment(i).view;

    if (m_deferred_resolves[i].imageView != nullptr) {
      continue;
    }

    for (const SwvkDeferredClear& clear : m_deferred_clears) {
      if (clear.imageView->image() != view.image()) {
        continue;
      }

      // Make sure that the cleared and discarded subresources are a superset of the subresources
      // currently active in the render pass
      const VkImageSubresourceRange ClearSubresources  = clear.imageView->subresources();
      const VkImageSubresourceRange RenderSubresources = view.subresources();

      if (ClearSubresources.aspectMask
          == RenderSubresources.aspectMask
          && vk::checkSubresourceRangeSuperset(ClearSubresources, RenderSubresources)) {
        RenderPassHelpers::discardAttachment(*this,
                                             framebufferInfo.getColorAttachmentIndex(i),
                                             clear.clearAspects | clear.discardAspects);
      }
    }
  }
}

void SwvkContext::flushRenderPassResolves() {
  for (uint32t i = 0U; i < m_state.om.framebufferInfo.numAttachments(); i++) {
    SwvkDeferredResolve& resolve = m_deferred_resolves[i];

    if (resolve.imageView != nullptr && RenderPassHelpers::foldResolve(*this, i, resolve)) {
      // Reset deferred resolve state so we don't do a redundant resolve after the render pass here
      resolve = SwvkDeferredResolve();
    }
  }

  // Transition all resolve attachments to the desired layout
  flushImageLayoutTransitions(SwvkCmdBuffer::kExecBuffer);
}

void SwvkContext::flushResolves() {
  for (uint32t i = 0U; i < m_state.om.framebufferInfo.numAttachments(); i++) {
    SwvkDeferredResolve& resolve = m_deferred_resolves[i];

    if (resolve.imageView == nullptr) {
      continue;
    }

    // Queue up normal resolves here, the render pass has already ended
    const Rc<SwvkImageView>       SrcView        = m_state.om.framebufferInfo.getAttachment(i).view;

    const VkImageSubresourceRange SrcSubresource = SrcView->imageSubresources();
    const VkImageSubresourceRange DstSubresource = resolve.imageView->imageSubresources();

    while (resolve.layerMask != 0U) {
      const auto LayerIndex = static_cast<uint32t>(dakt::countr_zero(resolve.layerMask));
      const auto LayerCount =
        static_cast<uint32t>(dakt::countr_one(resolve.layerMask >> LayerIndex));

      const VkImageResolve Region = {
       .srcSubresource = {.aspectMask     = SrcSubresource.aspectMask,
                          .mipLevel       = SrcSubresource.baseMipLevel,
                          .baseArrayLayer = SrcSubresource.baseArrayLayer + LayerIndex,
                          .layerCount     = LayerCount},
       .srcOffset      = {},
       .dstSubresource = {.aspectMask     = DstSubresource.aspectMask,
                          .mipLevel       = DstSubresource.baseMipLevel,
                          .baseArrayLayer = DstSubresource.baseArrayLayer + LayerIndex,
                          .layerCount     = LayerCount},
       .dstOffset      = {},
       .extent         = resolve.imageView->mipLevelExtent(0U),
      };

      // We're within a render pass, any pending clears will have happened after the resolve, so
      // ignore them here
      resolveImageRp(Rc<SwvkImage>(resolve.imageView->image()),
                     Rc<SwvkImage>(SrcView->image()),
                     Region,
                     SrcView->info().format,
                     resolve.depthMode,
                     resolve.stencilMode,
                     false);

      // In 64 bits, since there may be 32 layers
      resolve.layerMask &= static_cast<uint32t>(~uint64t{0U} << (LayerIndex + LayerCount));
    }

    // Reset deferred resolve state
    resolve = SwvkDeferredResolve();
  }
}

void SwvkContext::finalizeLoadStoreOps() {
  SwvkRenderingInfo&  renderingInfo      = m_state.om.renderingInfo;
  SwvkAttachmentMask& mask               = m_state.om.attachmentMask;

  const bool          bHasClearOrResolve = RenderPassHelpers::trackClearsAndResolves(*this);

  // If we don't have maintenance7 support, we need to pretend that accessing one of depth or
  // stencil also accesses the other aspect in the same way
  if (m_device->properties().khrMaintenance7.separateDepthStencilAttachmentAccess == VK_FALSE) {
    mask.unifyDepthStencilAccess();
  }

  // Use attachment access info to set the final load/store ops
  for (uint32t i = 0U; i < renderingInfo.rendering.colorAttachmentCount; i++) {
    adjustAttachmentLoadStoreOps(renderingInfo.color[i], mask.getColorAccess(i));
  }

  if (renderingInfo.rendering.pDepthAttachment != nullptr) {
    adjustAttachmentLoadStoreOps(renderingInfo.depth, mask.getDepthAccess());
  }

  if (renderingInfo.rendering.pStencilAttachment != nullptr) {
    adjustAttachmentLoadStoreOps(renderingInfo.stencil, mask.getStencilAccess());
  }

  // If we can prove that the app has only rendered to a portion of the image, adjust the render
  // area to the exact rendered region
  if (!bHasClearOrResolve) {
    RenderPassHelpers::trimRenderArea(*this);
  }
}

void SwvkContext::beginRenderPassDebugRegion() {
  constexpr uint32t        kRegularColor      = 0xF0E6DCU;
  constexpr uint32t        kMultisampledColor = 0xF0DCF0U;
  constexpr uint32t        kFeedbackLoopColor = 0xDCEFF0U;

  const SwvkRenderTargets& attachments        = m_state.om.framebufferInfo.attachments();

  VkSampleCountFlagBits    sampleCount        = VK_SAMPLE_COUNT_1_BIT;
  bool                     hasFeedbackLoop    = false;
  dakt::string             targets;

  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    if (const auto& view = attachments.color[i].view; view != nullptr) {
      targets         += str::format(targets.empty() ? "" : ", ", i, ": ", imageName(*view));
      sampleCount      = view->image()->info().sampleCount;
      hasFeedbackLoop  = hasFeedbackLoop || hasFeedbackLoopUsage(*view);
    }
  }

  const bool  bHasColor = !targets.empty();
  const char* szKind    = bHasColor ? "Color" : "Depth";

  if (const auto& view = attachments.depth.view; view != nullptr) {
    szKind           = bHasColor ? "Render" : "Depth";
    targets         += str::format(bHasColor ? ", " : "", "DS:", imageName(*view));
    sampleCount      = view->image()->info().sampleCount;
    hasFeedbackLoop  = hasFeedbackLoop || hasFeedbackLoopUsage(*view);
  } else if (!bHasColor) {
    szKind  = "Render";
    targets = "No attachments";
  }

  const bool bMultisampled = sampleCount > VK_SAMPLE_COUNT_1_BIT;

  if (bMultisampled) {
    targets += str::format(", ", static_cast<uint32t>(sampleCount), "x MSAA");
  }

  m_render_pass_index += 1U;

  const dakt::string Label = str::format(szKind, " pass ", m_render_pass_index, " (", targets, ")");
  uint32t            color = bMultisampled ? kMultisampledColor : kRegularColor;

  if (hasFeedbackLoop) {
    color = kFeedbackLoopColor;
  }

  pushDebugRegion(vk::makeLabel(color, Label.c_str()),
                  util::SwvkDebugLabelType::kInternalRenderPass);
}

DAKTLIB_END_NAMESPACE_SWVK
