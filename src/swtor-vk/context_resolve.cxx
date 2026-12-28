/// @file context_resolve.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resolves of the context: with resolve attachments, with a shader, and as clears
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <span>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_helpers.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/implicit_resolve.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_resolve.hxx>
#include <swtor-vk/objects.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

[[nodiscard]] auto hasDepthStencil(VkImageAspectFlags aspects) noexcept -> bool {
  return (aspects & kDepthStencilAspects) != 0U;
}

[[nodiscard]] auto isSrgb(VkFormat format) noexcept -> bool {
  return lookupFormatInfo(format)->flags.test(SwvkFormatFlag::kColorSpaceSrgb);
}

[[nodiscard]] auto isZero(VkOffset3D offset) noexcept -> bool {
  return offset == VkOffset3D{};
}

/// @returns Whether an attachment can be resolved in a format that may only differ in being sRGB
[[nodiscard]] auto formatsAreResolveCompatible(VkFormat resolveFormat, VkFormat viewFormat) noexcept
  -> bool {
  if (resolveFormat == viewFormat) {
    return true;
  }

  constexpr dakt::array kPairs = {
   dakt::pair{       VK_FORMAT_R8G8B8A8_UNORM,        VK_FORMAT_R8G8B8A8_SRGB},
   dakt::pair{       VK_FORMAT_B8G8R8A8_UNORM,        VK_FORMAT_B8G8R8A8_SRGB},
   dakt::pair{VK_FORMAT_A8B8G8R8_UNORM_PACK32, VK_FORMAT_A8B8G8R8_SRGB_PACK32},
  };

  return dakt::ranges::any_of(
    kPairs, [resolveFormat, viewFormat](const dakt::pair<VkFormat, VkFormat>& formats) -> bool {
      return formats
             == dakt::pair(resolveFormat, viewFormat)
             || formats
             == dakt::pair(viewFormat, resolveFormat);
    });
}

/// @brief Leaves an aspect out that has no resolve mode
void removeAspect(VkImageResolve& region, VkImageAspectFlagBits aspect) noexcept {
  region.srcSubresource.aspectMask &= ~static_cast<VkImageAspectFlags>(aspect);
  region.dstSubresource.aspectMask &= ~static_cast<VkImageAspectFlags>(aspect);
}

} // namespace

struct SwvkContext::ResolveHelpers {
    /// @brief What to draw for a resolve with a shader
    struct ShaderResolve {
        SwvkMetaResolve::Key  key;
        SwvkMetaResolve::Args args;
        uint32t               layerCount                 = 0U;
        /// Bits that can be set in the stencil values
        uint32t                              stencilBits = ~0U;
        dakt::array<SwvkDescriptorWrite, 2U> descriptors = {};
    };

    /// @returns Whether resolves can be told in which color space to average
    [[nodiscard]] static auto canControlTransferFunction(const SwvkContext& context) noexcept
      -> bool {
      return context.m_device->features().khrMaintenance10.maintenance10
             != VK_FALSE
             && context.m_device->properties()
                  .khrMaintenance10.resolveSrgbFormatSupportsTransferFunctionControl
             != VK_FALSE;
    }

    /// @returns Whether an sRGB resolve has to ask for averaging in linear space
    ///
    /// Only where the driver does not do that by itself. After a single resolve attachment with the
    /// flag, version 621.47 of Nvidia's driver converts every later resolve attachment for a linear
    /// view of an image that also has sRGB views.
    [[nodiscard]] static auto needsTransferFunctionFlag(const SwvkContext& context) noexcept
      -> bool {
      return canControlTransferFunction(context)
             && context.m_device->properties()
                  .khrMaintenance10.resolveSrgbFormatAppliesTransferFunction
             == VK_FALSE;
    }

    /// @returns Whether resolve attachments support the modes
    [[nodiscard]] static auto supportsModes(const SwvkContext&    context,
                                            const SwvkFormatInfo* formatInfo,
                                            VkResolveModeFlagBits mode,
                                            VkResolveModeFlagBits stencilMode) noexcept -> bool {
      if (!hasDepthStencil(formatInfo->aspectMask)) {
        // For color images, only the default mode is supported
        return mode == getDefaultResolveMode(formatInfo);
      }

      const auto& properties = context.m_device->properties().vk12;

      if ((properties.supportedDepthResolveModes & mode)
          != static_cast<VkResolveModeFlags>(mode)
          || (properties.supportedStencilResolveModes & stencilMode)
          != static_cast<VkResolveModeFlags>(stencilMode)) {
        return false;
      }

      if (mode == stencilMode || (formatInfo->aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) == 0U) {
        return true;
      }

      return mode == VK_RESOLVE_MODE_NONE || stencilMode == VK_RESOLVE_MODE_NONE
               ? properties.independentResolveNone != VK_FALSE
               : properties.independentResolve != VK_FALSE;
    }

    /// @returns Whether a resolve cannot be done with a resolve attachment
    [[nodiscard]] static auto needsShader(const SwvkContext&    context,
                                          const SwvkImage&      dstImage,
                                          const SwvkImage&      srcImage,
                                          const VkImageResolve& region,
                                          VkFormat              format,
                                          VkResolveModeFlagBits mode,
                                          VkResolveModeFlagBits stencilMode) noexcept -> bool {
      const SwvkFormatInfo* pFormatInfo = lookupFormatInfo(format);
      const VkFormat        SrcFormat   = srcImage.info().format;
      const VkFormat        DstFormat   = dstImage.info().format;

      // Check whether the given resolve modes are supported for render pass resolves
      if (!supportsModes(context, pFormatInfo, mode, stencilMode)) {
        return true;
      }

      // Also fall back to framebuffer path if this is a partial resolve, or if two depth-stencil
      // images are not format-compatible.
      if (!dstImage.isFullSubresource(region.dstSubresource, region.extent)
          || !srcImage.isFullSubresource(region.srcSubresource, region.extent)
          || (hasDepthStencil(pFormatInfo->aspectMask) && DstFormat != SrcFormat)) {
        return true;
      }

      if (format == SrcFormat && format == DstFormat) {
        return false;
      }

      // If the resolve format does not match the base image format, the resolve attachment path is
      // broken on some drivers so use the framebuffer path.
      const auto& hints = context.m_device->perfHints();
      const bool  bSrgb = isSrgb(format)
                          && formatsAreResolveCompatible(SrcFormat, format)
                          && formatsAreResolveCompatible(DstFormat, format);

      return bSrgb ? hints.renderPassResolveSrgbBug : hints.renderPassResolveFormatBug;
    }

    /// @returns The access to the destination of a resolve with a shader
    [[nodiscard]] static auto getTargetAccess(SwvkImage&            image,
                                              const VkImageResolve& region,
                                              VkImageLayout         layout,
                                              VkResolveModeFlagBits depthMode,
                                              VkResolveModeFlagBits stencilMode) noexcept
      -> SwvkResourceAccess {
      const VkImageAspectFlags Aspects = region.dstSubresource.aspectMask;

      // Discard the destination image if we're fully writing it
      const bool bDiscard =
        image.isFullSubresource(region.dstSubresource, region.extent)
        && ((Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) == 0U || depthMode != VK_RESOLVE_MODE_NONE)
        && ((Aspects & VK_IMAGE_ASPECT_STENCIL_BIT) == 0U || stencilMode != VK_RESOLVE_MODE_NONE);

      return makeTargetAccess(image, region.dstSubresource, layout, bDiscard);
    }

    /// @brief Draws all layers of a resolve
    /// @param context The context
    /// @param resolve What to draw
    /// @param bitwiseStencil Whether to draw each layer once for every bit of the stencil value
    static void draw(const SwvkContext& context, ShaderResolve& resolve, bool bitwiseStencil) {
      constexpr uint32t kStencilMask  = 0xFFU;

      resolve.key.bitwiseStencil      = bitwiseStencil ? VK_TRUE : VK_FALSE;

      const SwvkMetaResolve      Meta = context.m_common->metaResolve().getPipeline(resolve.key);
      const Rc<SwvkCommandList>& cmd  = context.m_cmd;

      const auto                 Draw = [&cmd, &Meta, &resolve]() -> void {
        cmd->bindResources(SwvkCmdBuffer::kExecBuffer,
                           Meta.layout,
                           {},
                           dakt::as_bytes(dakt::span(&resolve.args, 1U)));
        cmd->cmdDraw(3U, 1U, 0U, 0U);
      };

      cmd->cmdBindPipeline(
        SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Meta.pipeline);
      cmd->bindResources(SwvkCmdBuffer::kExecBuffer, Meta.layout, resolve.descriptors, {});

      for (uint32t layer = 0U; layer < resolve.layerCount; layer++) {
        resolve.args.layer = layer;

        if (!bitwiseStencil) {
          Draw();
          continue;
        }

        // Issue one draw per stencil bit to set. All others are clear already.
        for (const uint32t Index : bit::BitMask(resolve.stencilBits & kStencilMask)) {
          resolve.args.stencilBit = 1U << Index;

          cmd->cmdSetStencilWriteMask(VK_STENCIL_FACE_FRONT_AND_BACK, resolve.args.stencilBit);
          Draw();
        }
      }
    }

    /// @returns ID of the framebuffer attachment that covers the source of a resolve, or -1
    [[nodiscard]] static auto findSourceAttachment(const SwvkContext&              context,
                                                   const SwvkImage&                image,
                                                   const VkImageSubresourceLayers& layers,
                                                   VkFormat format) noexcept -> int32t {
      const SwvkFramebufferInfo& framebufferInfo = context.m_state.om.framebufferInfo;

      for (uint32t i = 0U; i < framebufferInfo.numAttachments(); i++) {
        const SwvkImageView& view = *framebufferInfo.getAttachment(i).view;

        if (view.image() != &image) {
          continue;
        }

        const VkImageSubresourceRange Subresources = view.imageSubresources();

        if ((Subresources.aspectMask & layers.aspectMask)
            != 0U
            && Subresources.baseMipLevel
            == layers.mipLevel
            && Subresources.levelCount
            == 1U
            && Subresources.baseArrayLayer
            <= layers.baseArrayLayer
            && Subresources.baseArrayLayer
            + Subresources.layerCount
            >= layers.baseArrayLayer
            + layers.layerCount
            && formatsAreResolveCompatible(format, view.info().format)) {
          return static_cast<int32t>(i);
        }
      }

      return -1;
    }

    /// @returns Whether an attachment of the framebuffer is part of the active render pass
    [[nodiscard]] static auto isRendered(const SwvkContext& context, uint32t attachment) noexcept
      -> bool {
      const SwvkRenderingInfo& info = context.m_state.om.renderingInfo;
      const int32t Index = context.m_state.om.framebufferInfo.getColorAttachmentIndex(attachment);

      if (Index >= 0) {
        return dakt::cmp_less(Index, info.rendering.colorAttachmentCount)
               && info.color[static_cast<usize>(Index)].imageView
               != VK_NULL_HANDLE;
      }

      return (info.rendering.pDepthAttachment != nullptr && info.depth.imageView != VK_NULL_HANDLE)
             || (info.rendering.pStencilAttachment
                 != nullptr
                 && info.stencil.imageView
                 != VK_NULL_HANDLE);
    }

    /// @returns Whether a resolve covers a whole mip level and the whole render pass
    [[nodiscard]] static auto coversRenderPass(const SwvkContext&    context,
                                               const SwvkImage&      dstImage,
                                               const VkImageResolve& region) noexcept -> bool {
      const VkExtent2D Area = context.m_state.om.renderingInfo.rendering.renderArea.extent;

      return isZero(region.srcOffset)
             && isZero(region.dstOffset)
             && region.extent
             == dstImage.mipLevelExtent(region.dstSubresource.mipLevel,
                                        region.dstSubresource.aspectMask)
             && region.extent.width
             == Area.width
             && region.extent.height
             == Area.height;
    }
};

void SwvkContext::resolveImage(const Rc<SwvkImage>&  dstImage,
                               const Rc<SwvkImage>&  srcImage,
                               const VkImageResolve& region,
                               VkFormat              format,
                               VkResolveModeFlagBits mode,
                               VkResolveModeFlagBits stencilMode,
                               uint32t               sample,
                               uint32t               stencilBits) {
  // Normalize resolve modes to available subresources
  if ((region.srcSubresource.aspectMask
       & region.dstSubresource.aspectMask
       & VK_IMAGE_ASPECT_STENCIL_BIT)
      == 0U) {
    stencilMode = VK_RESOLVE_MODE_NONE;
  }

  // No-op, but legal
  if (mode == VK_RESOLVE_MODE_NONE && stencilMode == VK_RESOLVE_MODE_NONE) {
    return;
  }

  // Resolve attachments only know the first sample
  const bool bUseFb =
    sample
    != 0U
    || ResolveHelpers::needsShader(*this, *dstImage, *srcImage, region, format, mode, stencilMode);

  // Ensure that we can actually use the destination image as an attachment
  SwvkImageUsageInfo dstUsage;
  dstUsage.viewFormats = dakt::span(&format, 1U);

  if (hasDepthStencil(lookupFormatInfo(format)->aspectMask)) {
    dstUsage.usage  = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    dstUsage.stages = kDepthStages;
    dstUsage.access =
      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  } else {
    dstUsage.usage  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    dstUsage.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dstUsage.access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  }

  // Same for the source image, but check for shader usage instead in case we need to use that path
  SwvkImageUsageInfo srcUsage = dstUsage;

  if (bUseFb) {
    srcUsage.usage  = VK_IMAGE_USAGE_SAMPLED_BIT;
    srcUsage.stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    srcUsage.access = VK_ACCESS_SHADER_READ_BIT;
  }

  const bool bUseHw =
    !ensureImageCompatibility(dstImage, dstUsage) || !ensureImageCompatibility(srcImage, srcUsage);

  // If possible, fold resolve into active render pass
  if (!bUseHw
      && !bUseFb
      && resolveImageInline(dstImage, srcImage, region, format, mode, stencilMode)) {
    return;
  }

  endRenderPass(true);

  if (bUseHw) [[unlikely]] {
    // Only used as a fallback if we can't use the images any other way, format and resolve mode
    // might not match what the app requests.
    resolveImageHw(dstImage, srcImage, region);
  } else if (bUseFb) [[unlikely]] {
    // Only used for weird resolve modes, other samples than the first, or partial resolves
    resolveImageFb(dstImage, srcImage, region, format, mode, stencilMode, sample, stencilBits);
  } else {
    // Default path, use a resolve attachment
    resolveImageRp(dstImage, srcImage, region, format, mode, stencilMode, true);
  }
}

void SwvkContext::resolveImageHw(const Rc<SwvkImage>&  dstImage,
                                 const Rc<SwvkImage>&  srcImage,
                                 const VkImageResolve& region) {
  const VkImageLayout DstLayout = dstImage->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  const VkImageLayout SrcLayout = srcImage->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

  // If we resolve to the entire image area, we might as well discard its contents
  const dakt::array Batch       = {
   SwvkResourceAccess(*dstImage,
                      vk::makeSubresourceRange(region.dstSubresource),
                      DstLayout,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT,
                      dstImage->isFullSubresource(region.dstSubresource, region.extent)),
   SwvkResourceAccess(*srcImage,
                      vk::makeSubresourceRange(region.srcSubresource),
                      SrcLayout,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_READ_BIT,
                      false),
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

  auto resolveRegion           = vk::makeStruct<VkImageResolve2>(VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2);
  resolveRegion.srcSubresource = region.srcSubresource;
  resolveRegion.srcOffset      = region.srcOffset;
  resolveRegion.dstSubresource = region.dstSubresource;
  resolveRegion.dstOffset      = region.dstOffset;
  resolveRegion.extent         = region.extent;

  auto resolveInfo = vk::makeStruct<VkResolveImageInfo2>(VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2);
  resolveInfo.srcImage       = srcImage->handle();
  resolveInfo.srcImageLayout = SrcLayout;
  resolveInfo.dstImage       = dstImage->handle();
  resolveInfo.dstImageLayout = DstLayout;
  resolveInfo.regionCount    = 1U;
  resolveInfo.pRegions       = &resolveRegion;

  auto resolveMode =
    vk::makeStruct<VkResolveImageModeInfoKHR>(VK_STRUCTURE_TYPE_RESOLVE_IMAGE_MODE_INFO_KHR);

  if (isSrgb(srcImage->info().format) && ResolveHelpers::needsTransferFunctionFlag(*this)) {
    resolveMode.pNext       = dakt::exchange(resolveInfo.pNext, &resolveMode);
    resolveMode.flags       = VK_RESOLVE_IMAGE_ENABLE_TRANSFER_FUNCTION_BIT_KHR;
    // Upstream leaves the mode out, which is invalid
    resolveMode.resolveMode = getDefaultResolveMode(srcImage->formatInfo());
  }

  m_cmd->cmdResolveImage(resolveInfo);
}

void SwvkContext::resolveImageRp(const Rc<SwvkImage>&  dstImage,
                                 const Rc<SwvkImage>&  srcImage,
                                 const VkImageResolve& region,
                                 VkFormat              format,
                                 VkResolveModeFlagBits mode,
                                 VkResolveModeFlagBits stencilMode,
                                 bool                  flushClears) {
  const VkImageAspectFlags DstAspects    = dstImage->formatInfo()->aspectMask;
  const bool               bDepthStencil = hasDepthStencil(DstAspects);

  SharedHelpers::beginLabel(*this,
                            kMetaOpLabelColor,
                            "Resolve pass",
                            {dstImage->info().debugName, srcImage->info().debugName});

  // Transition both images to usable layouts if necessary. For the source image we can be fairly
  // lenient when dealing with writable depth-stencil layouts.
  const VkImageLayout WritableLayout = bDepthStencil
                                         ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                         : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

  const VkImageLayout DstLayout      = dstImage->pickLayout(WritableLayout);
  VkImageLayout       srcLayout      = srcImage->info().layout;

  if (srcLayout
      != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
      && srcLayout
      != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) {
    srcLayout = srcImage->pickLayout(WritableLayout);
  }

  // For some reason, someone somewhere decided that even depth-stencil resolves are performed with
  // COLOR_ATTACHMENT stage and access
  constexpr VkPipelineStageFlags2 kStages   = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

  VkPipelineStageFlags2           srcStages = kStages;
  VkAccessFlags2                  srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;

  // Loading the source is an access of the depth tests, though. Upstream does not wait for a layout
  // transition there.
  if (bDepthStencil) {
    srcStages |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT;
    srcAccess |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
  }

  const dakt::array Batch = {
   SwvkResourceAccess(*srcImage,
                      vk::makeSubresourceRange(region.srcSubresource),
                      srcLayout,
                      srcStages,
                      srcAccess,
                      false),
   SwvkResourceAccess(*dstImage,
                      vk::makeSubresourceRange(region.dstSubresource),
                      DstLayout,
                      kStages,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                      true),
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch, flushClears);

  // Create a pair of views for the attachment resolve
  const SwvkMetaResolveViews Views(
    *dstImage, region.dstSubresource, format, *srcImage, region.srcSubresource, format, 0U);

  auto attachment =
    vk::makeStruct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
  attachment.imageView          = Views.srcView->handle();
  attachment.imageLayout        = srcLayout;
  attachment.resolveMode        = mode;
  attachment.resolveImageView   = Views.dstView->handle();
  attachment.resolveImageLayout = DstLayout;
  attachment.loadOp             = VK_ATTACHMENT_LOAD_OP_LOAD;
  attachment.storeOp            = VK_ATTACHMENT_STORE_OP_NONE;

  auto attachmentFlags          = vk::makeStruct<VkRenderingAttachmentFlagsInfoKHR>(
    VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_FLAGS_INFO_KHR);

  // Averages in linear space if the views are sRGB. Upstream looks at the format of the image,
  // which is invalid for a view of an sRGB image that is not.
  if (isSrgb(format) && ResolveHelpers::needsTransferFunctionFlag(*this)) {
    attachmentFlags.pNext = dakt::exchange(attachment.pNext, &attachmentFlags);
    attachmentFlags.flags = VK_RENDERING_ATTACHMENT_RESOLVE_ENABLE_TRANSFER_FUNCTION_BIT_KHR;
  }

  VkRenderingAttachmentInfo stencilAttachment = attachment;
  stencilAttachment.resolveMode               = stencilMode;

  const VkExtent3D Extent = dstImage->mipLevelExtent(region.dstSubresource.mipLevel);

  auto             info   = vk::makeStruct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
  info.renderArea.extent  = {.width = Extent.width, .height = Extent.height};
  info.layerCount         = region.dstSubresource.layerCount;

  if (bDepthStencil) {
    if ((DstAspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
      info.pDepthAttachment = &attachment;
    }

    if ((DstAspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
      info.pStencilAttachment = &stencilAttachment;
    }
  } else {
    info.colorAttachmentCount = 1U;
    info.pColorAttachments    = &attachment;
  }

  m_cmd->cmdBeginRendering(SwvkCmdBuffer::kExecBuffer, info);
  m_cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

  SharedHelpers::endLabel(*this);
}

void SwvkContext::resolveImageFb(const Rc<SwvkImage>&  dstImage,
                                 const Rc<SwvkImage>&  srcImage,
                                 const VkImageResolve& region,
                                 VkFormat              format,
                                 VkResolveModeFlagBits depthMode,
                                 VkResolveModeFlagBits stencilMode,
                                 uint32t               sample,
                                 uint32t               stencilBits) {
  unbindGraphicsPipeline();

  SharedHelpers::beginLabel(
    *this, kMetaOpLabelColor, "Resolve", {dstImage->info().debugName, srcImage->info().debugName});

  // Create image views for the resolve operation
  const bool                 bHasFormat = format != VK_FORMAT_UNDEFINED;

  const SwvkMetaResolveViews Views(*dstImage,
                                   region.dstSubresource,
                                   bHasFormat ? format : dstImage->info().format,
                                   *srcImage,
                                   region.srcSubresource,
                                   bHasFormat ? format : srcImage->info().format,
                                   VK_SHADER_STAGE_FRAGMENT_BIT);

  // Transition the image layouts if necessary
  const VkImageLayout DstLayout = Views.dstView->getLayout();
  const dakt::array   Batch     = {
   ResolveHelpers::getTargetAccess(*dstImage, region, DstLayout, depthMode, stencilMode),
   SwvkResourceAccess(*srcImage,
                      barrierRange(*srcImage, region.srcSubresource),
                      Views.srcView->getLayout(),
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_READ_BIT,
                      false),
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

  const bool bHasStencil = (region.srcSubresource.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U;

  // Check whether we need to resolve stencil one bit at a time
  const bool bBitwiseStencil           = stencilMode
                                         != VK_RESOLVE_MODE_NONE
                                         && bHasStencil
                                         && m_device->features().extShaderStencilExport
                                         == VK_FALSE;

  // Set up render state
  const VkRect2D           Area        = makeArea(region.dstOffset, region.extent);
  const VkImageAspectFlags DstAspects  = dstImage->formatInfo()->aspectMask;
  const bool               bSeparate   = SharedHelpers::hasSeparateAccess(*this);

  SwvkViewAttachments      attachments = makeViewAttachments(*Views.dstView);

  if ((DstAspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U && depthMode == VK_RESOLVE_MODE_NONE) {
    preserveAspect(attachments.main, bSeparate);
  }

  if (stencilMode == VK_RESOLVE_MODE_NONE) {
    preserveAspect(attachments.stencil, bSeparate);
  } else if (bBitwiseStencil) {
    // For bitwise stencil, we need to initialize stencil to zero
    attachments.stencil.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  }

  // Create a pipeline for the resolve op, and another one if stencil is written bit by bit
  ResolveHelpers::ShaderResolve resolve;
  resolve.key.viewType   = Views.dstView->info().viewType;
  resolve.key.format     = Views.dstView->info().format;
  resolve.key.samples    = srcImage->info().sampleCount;
  resolve.key.mode       = depthMode;
  resolve.key.sample     = sample;
  resolve.args.srcOffset = {.x = region.srcOffset.x, .y = region.srcOffset.y};
  resolve.args.extent    = Area.extent;
  resolve.layerCount     = region.dstSubresource.layerCount;
  resolve.stencilBits    = stencilBits;

  if (bHasStencil && !bBitwiseStencil) {
    resolve.key.modeStencil = stencilMode;
  }

  for (SwvkDescriptorWrite& descriptor : resolve.descriptors) {
    descriptor.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  }

  resolve.descriptors[0U].descriptor = Views.srcView->getDescriptor();

  if (Views.srcStencilView != nullptr) {
    resolve.descriptors[1U].descriptor = Views.srcStencilView->getDescriptor();
  }

  // Perform the actual resolve operation
  SharedHelpers::beginRendering(
    *this, *Views.dstView, Area, region.dstSubresource.layerCount, attachments);

  // Do first resolve pass. This may be skipped when resolving only stencil on hardware that
  // requires us to use bit-wise stencil resolves.
  if (resolve.key.mode != VK_RESOLVE_MODE_NONE || resolve.key.modeStencil != VK_RESOLVE_MODE_NONE) {
    ResolveHelpers::draw(*this, resolve, false);
  }

  if (bBitwiseStencil) {
    // Run separate stencil resolve pass if we need to do a bitwise resolve. Requires that the
    // stencil attachment is cleared.
    resolve.key.mode        = VK_RESOLVE_MODE_NONE;
    resolve.key.modeStencil = stencilMode;
    ResolveHelpers::draw(*this, resolve, true);
  }

  m_cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

  SharedHelpers::endLabel(*this);
}

auto SwvkContext::resolveImageClear(const Rc<SwvkImage>&  dstImage,
                                    const Rc<SwvkImage>&  srcImage,
                                    const VkImageResolve& region,
                                    VkFormat              format) -> bool {
  const VkImageSubresourceLayers& dstSubresource = region.dstSubresource;

  // If the destination image is only partially written, ignore
  if (dstImage->mipLevelExtent(dstSubresource.mipLevel, dstSubresource.aspectMask)
      != region.extent) {
    return false;
  }

  // Find a pending clear that overlaps with the source image
  const SwvkDeferredClear* pClear =
    findDeferredClear(*srcImage, vk::makeSubresourceRange(region.srcSubresource));

  if (pClear == nullptr) {
    return false;
  }

  // The clear format must match the resolve format, or otherwise we cannot reuse the clear value.
  // All samples are the same, so it does not matter in which color space they would be averaged.
  const VkFormat ClearFormat = pClear->imageView->info().format;

  if (!formatsAreResolveCompatible(ClearFormat, format)) {
    return false;
  }

  // Everything below may execute clears, which changes the list that this is a part of. Upstream
  // reads the value at the end.
  const VkClearValue ClearValue            = pClear->clearValue;

  // Ensure that we can actually clear the image as intended. We can be aggressive here since we
  // know the destination image has a format that can be used for rendering.
  const bool                 bDepthStencil = hasDepthStencil(dstSubresource.aspectMask);
  const VkImageUsageFlagBits UsageBit = bDepthStencil ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                                      : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

  SwvkImageUsageInfo         usage;
  usage.usage       = static_cast<VkImageUsageFlags>(UsageBit);
  usage.viewFormats = dakt::span(&ClearFormat, 1U);

  if (!ensureImageCompatibility(dstImage, usage)) {
    return false;
  }

  // End current render pass and prepare the destination image
  endRenderPass(true);

  // Create an image view that we can use to perform the clear
  SwvkImageViewKey key;
  key.viewType   = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  key.usage      = static_cast<VkImageUsageFlags>(UsageBit);
  key.format     = ClearFormat;
  key.aspects    = bDepthStencil ? dstImage->formatInfo()->aspectMask : dstSubresource.aspectMask;
  key.layerIndex = static_cast<uint16t>(dstSubresource.baseArrayLayer);
  key.layerCount = static_cast<uint16t>(dstSubresource.layerCount);
  key.mipIndex   = static_cast<uint8t>(dstSubresource.mipLevel);
  key.mipCount   = 1U;

  deferClear(dstImage->createView(key), dstSubresource.aspectMask, ClearValue);
  return true;
}

auto SwvkContext::resolveImageInline(const Rc<SwvkImage>&  dstImage,
                                     const Rc<SwvkImage>&  srcImage,
                                     const VkImageResolve& region,
                                     VkFormat              format,
                                     VkResolveModeFlagBits depthMode,
                                     VkResolveModeFlagBits stencilMode) -> bool {
  constexpr VkImageUsageFlags kAttachmentUsage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  // Ignore any non-2D images due to the added complexity, and the source image is going to be a
  // multisampled 2D image anyway.
  if (dstImage->info().type != VK_IMAGE_TYPE_2D) {
    return false;
  }

  // Check if we can implement the resolve as a clear first
  VkImageResolve clearRegion = region;

  if (depthMode == VK_RESOLVE_MODE_NONE) {
    removeAspect(clearRegion, VK_IMAGE_ASPECT_DEPTH_BIT);
  }

  if (stencilMode == VK_RESOLVE_MODE_NONE) {
    removeAspect(clearRegion, VK_IMAGE_ASPECT_STENCIL_BIT);
  }

  if (resolveImageClear(dstImage, srcImage, clearRegion, format)) {
    return true;
  }

  // Need an active render pass with secondary command buffers to fold resolve operations into it
  if (!m_flags.test(SwvkContextFlag::kGpRenderPassSecondaryCmd)) {
    return false;
  }

  // Otherwise, if any clears are queued up for the source image, that clear operation needs to be
  // performed first.
  if (findOverlappingDeferredClear(*srcImage, vk::makeSubresourceRange(region.srcSubresource))
      != nullptr) {
    flushClearsInline();
  }

  // Check whether we're dealing with a color or depth attachment, one of those flags needs to be
  // set for resolve to even make sense. We can't support partial resolves here.
  const VkImageUsageFlags Usage = srcImage->info().usage & kAttachmentUsage;

  if (Usage == 0U || !ResolveHelpers::coversRenderPass(*this, *dstImage, region)) {
    return false;
  }

  // Need the source image to be bound with a superset of the subresources that we're resolving. The
  // resolve format is allowed to differ in sRGB-ness only. Also need to check if the source image
  // is actually currently bound for rendering.
  const int32t AttachmentIndex =
    ResolveHelpers::findSourceAttachment(*this, *srcImage, region.srcSubresource, format);

  if (AttachmentIndex
      < 0
      || !ResolveHelpers::isRendered(*this, static_cast<uint32t>(AttachmentIndex))) {
    return false;
  }

  const SwvkImageView& view =
    *m_state.om.framebufferInfo.getAttachment(static_cast<uint32t>(AttachmentIndex)).view;

  // The attachment is resolved in the format of its view, which would average encoded values
  if (isSrgb(format) && !isSrgb(view.info().format)) {
    return false;
  }

  // The array layer we're dealing with relative to the source image, if layered resolves are split
  // across multiple resolve calls.
  const uint32t RelativeLayer =
    region.srcSubresource.baseArrayLayer - view.imageSubresources().baseArrayLayer;

  // If we can't properly map bound array layers to the destination image, skip. This could e.g. be
  // the case if we're trying to resolve relative layer 1 into destination layer 0.
  const uint32t LayerCount = m_state.om.renderingInfo.rendering.layerCount;

  if (RelativeLayer
      > region.dstSubresource.baseArrayLayer
      || region.dstSubresource.baseArrayLayer
      - RelativeLayer
      + LayerCount
      > dstImage->info().numLayers) {
    return false;
  }

  // Create view to bind as the attachment
  SwvkImageViewKey dstKey;
  dstKey.viewType   = view.info().viewType;
  dstKey.usage      = Usage;
  dstKey.format     = view.info().format;
  dstKey.aspects    = (Usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U
                        ? lookupFormatInfo(format)->aspectMask
                        : region.dstSubresource.aspectMask;
  dstKey.mipIndex   = static_cast<uint8t>(region.dstSubresource.mipLevel);
  dstKey.mipCount   = 1U;
  dstKey.layerIndex = static_cast<uint16t>(region.dstSubresource.baseArrayLayer - RelativeLayer);
  dstKey.layerCount = static_cast<uint16t>(LayerCount);

  const Rc<SwvkImageView> DstView = dstImage->createView(dstKey);

  // Detect duplicate resolves, and error out if we have already set a different resolve attachment
  SwvkDeferredResolve& resolve    = m_deferred_resolves[static_cast<usize>(AttachmentIndex)];

  if (resolve.imageView != nullptr && resolve.imageView != DstView) {
    return false;
  }

  // All layers of the region. Upstream only adds the first one.
  const uint64t LayerMask  = (uint64t{1U} << region.srcSubresource.layerCount) - 1U;

  resolve.imageView        = DstView;
  resolve.layerMask       |= static_cast<uint32t>(LayerMask << RelativeLayer);

  // Depth and stencil may come one after the other. Upstream forgets the first one then.
  if (depthMode != VK_RESOLVE_MODE_NONE) {
    resolve.depthMode = depthMode;
  }

  if (stencilMode != VK_RESOLVE_MODE_NONE) {
    resolve.stencilMode = stencilMode;
  }

  // Ensure that the resolve happens in linear space only if the resolve format is sRGB
  if (isSrgb(dstKey.format)
      && m_device->properties().khrMaintenance10.resolveSrgbFormatSupportsTransferFunctionControl
      != VK_FALSE) {
    if (!isSrgb(format)) {
      resolve.flags = VK_RENDERING_ATTACHMENT_RESOLVE_SKIP_TRANSFER_FUNCTION_BIT_KHR;
    } else if (ResolveHelpers::needsTransferFunctionFlag(*this)) {
      resolve.flags = VK_RENDERING_ATTACHMENT_RESOLVE_ENABLE_TRANSFER_FUNCTION_BIT_KHR;
    } else {
      resolve.flags = 0U;
    }
  }

  // Ensure resolves get flushed before the next draw
  m_flags.set(SwvkContextFlag::kGpRenderPassNeedsFlush);
  return true;
}

void SwvkContext::flushImplicitResolves() {
  constexpr VkImageUsageFlags kAttachmentUsage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  constexpr VkResolveModeFlagBits kMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;

  endRenderPass(true);

  SwvkImplicitResolveOp op;

  while (m_implicit_resolves.extractResolve(op)) {
    // Always do a SAMPLE_ZERO resolve here since that's less expensive and closer to what happens
    // on native AMD anyway. Need to use a shader in case we are dealing with a non-integer color
    // image since render pass resolves only support AVERAGE. We know that the source image is
    // shader readable and that the resolve image can be rendered to, so reduce the image
    // compatibility checks to a minimum here.
    if (getDefaultResolveMode(op.resolveFormat)
        == kMode
        && (op.inputImage->info().usage & kAttachmentUsage)
        != 0U) {
      resolveImageRp(
        op.resolveImage, op.inputImage, op.resolveRegion, op.resolveFormat, kMode, kMode, true);
    } else {
      resolveImageFb(
        op.resolveImage, op.inputImage, op.resolveRegion, op.resolveFormat, kMode, kMode, 0U, ~0U);
    }
  }
}

DAKTLIB_END_NAMESPACE_SWVK
