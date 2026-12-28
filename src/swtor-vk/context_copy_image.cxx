/// @file context_copy_image.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Copies of the context between images
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <span>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_helpers.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_copy.hxx>
#include <swtor-vk/meta_resolve.hxx>
#include <swtor-vk/objects.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/util.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr VkImageUsageFlags kAttachmentUsage =
  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

[[nodiscard]] auto isBlockCompressed(const SwvkImage& image) noexcept -> bool {
  return image.formatInfo()->flags.test(SwvkFormatFlag::kBlockCompressed);
}

/// @returns Whether Vulkan can copy between two images
[[nodiscard]] auto formatsAreImageCopyCompatible(const SwvkDevice& device,
                                                 VkFormat          dstFormat,
                                                 VkFormat          srcFormat) noexcept -> bool {
  // Assume compatibility as long as no depth/stencil formats are involved, or if the aspect masks
  // are equal
  const VkImageAspectFlags DstAspects = lookupFormatInfo(dstFormat)->aspectMask;
  const VkImageAspectFlags SrcAspects = lookupFormatInfo(srcFormat)->aspectMask;

  if (SrcAspects == DstAspects || ((SrcAspects | DstAspects) & kDepthStencilAspects) == 0U) {
    return true;
  }

  // If maintenance8 is enabled on the device, we can use copy functions directly when copying
  // between certain formats. Don't bother with stencil since depth-stencil aspects are interleaved
  // in our model.
  if (device.features().khrMaintenance8.maintenance8 == VK_FALSE) {
    return false;
  }

  const VkFormat DepthFormat =
    (DstAspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U ? dstFormat : srcFormat;
  const VkFormat ColorFormat =
    (DstAspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0U ? dstFormat : srcFormat;

  if (DepthFormat == VK_FORMAT_D16_UNORM) {
    return ColorFormat
           == VK_FORMAT_R16_SFLOAT
           || ColorFormat
           == VK_FORMAT_R16_UNORM
           || ColorFormat
           == VK_FORMAT_R16_UINT;
  }

  return DepthFormat
         == VK_FORMAT_D32_SFLOAT
         && (ColorFormat == VK_FORMAT_R32_SFLOAT || ColorFormat == VK_FORMAT_R32_UINT);
}

/// @returns The range that two overlapping ranges of the same mip level span
[[nodiscard]] auto makeCommonRange(const VkImageSubresourceRange& dst,
                                   const VkImageSubresourceRange& src) noexcept
  -> VkImageSubresourceRange {
  const uint32t FirstLayer = dakt::min(src.baseArrayLayer, dst.baseArrayLayer);
  const uint32t LastLayer  = dakt::max(src.baseArrayLayer, dst.baseArrayLayer);

  return {
   .aspectMask     = src.aspectMask | dst.aspectMask,
   .baseMipLevel   = src.baseMipLevel,
   .levelCount     = 1U,
   .baseArrayLayer = FirstLayer,
   .layerCount     = LastLayer + dst.layerCount - FirstLayer,
  };
}

} // namespace

struct SwvkContext::CopyImageHelpers {
    /// @brief What the draws of a copy need
    struct ImageDraw {
        SwvkMetaImageCopy::Key  key;
        SwvkMetaImageCopy::Args args;
        /// Color or depth, and stencil
        dakt::array<SwvkDescriptorWrite, 2U> descriptors;
        uint32t                              layerCount = 0U;
    };

    /// @brief Makes sure that one image can be rendered to and the other can be sampled
    /// @returns Whether that is possible
    [[nodiscard]] static auto prepareImages(SwvkContext&               context,
                                            const Rc<SwvkImage>&       dstImage,
                                            const Rc<SwvkImage>&       srcImage,
                                            const SwvkMetaCopyFormats& formats) -> bool {
      SwvkImageUsageInfo dstUsage;
      dstUsage.usage       = (dstImage->formatInfo()->aspectMask & kDepthStencilAspects) != 0U
                               ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                               : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      dstUsage.viewFormats = dakt::span(&formats.dstFormat, 1U);

      if (isBlockCompressed(*dstImage)) {
        dstUsage.flags |= VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
      }

      if (dstImage->info().type == VK_IMAGE_TYPE_3D) {
        dstUsage.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
      }

      SwvkImageUsageInfo srcUsage;
      srcUsage.usage       = VK_IMAGE_USAGE_SAMPLED_BIT;
      srcUsage.viewFormats = dakt::span(&formats.srcFormat, 1U);

      if (isBlockCompressed(*srcImage)) {
        srcUsage.flags |= VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
      }

      // Upstream goes on with views that have no format
      return formats.dstFormat
             != VK_FORMAT_UNDEFINED
             && context.ensureImageCompatibility(dstImage, dstUsage)
             && context.ensureImageCompatibility(srcImage, srcUsage);
    }

    /// @brief Binds the pipeline for some aspects, and draws once per layer and stencil bit
    static void drawAspects(const SwvkContext& context,
                            ImageDraw&         draw,
                            VkImageAspectFlags aspects,
                            bool               bitwiseStencil) {
      SwvkCommandList& cmd         = *context.m_cmd;

      draw.key.dstAspects          = aspects;
      draw.key.bitwiseStencil      = bitwiseStencil ? VK_TRUE : VK_FALSE;

      const SwvkMetaImageCopy Meta = context.m_common->metaCopy().getPipeline(draw.key);

      cmd.cmdBindPipeline(
        SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Meta.pipeline);
      cmd.bindResources(SwvkCmdBuffer::kExecBuffer, Meta.layout, draw.descriptors, {});

      const uint32t DrawCount = bitwiseStencil ? kStencilBits : 1U;

      for (uint32t layer = 0U; layer < draw.layerCount; layer++) {
        draw.args.layerIndex = layer;

        for (uint32t i = 0U; i < DrawCount; i++) {
          draw.args.stencilBit = bitwiseStencil ? 1U << i : 0U;

          cmd.bindResources(SwvkCmdBuffer::kExecBuffer,
                            Meta.layout,
                            {},
                            dakt::as_bytes(dakt::span(&draw.args, 1U)));

          if (bitwiseStencil) {
            cmd.cmdSetStencilWriteMask(VK_STENCIL_FACE_FRONT_AND_BACK, draw.args.stencilBit);
          }

          cmd.cmdDraw(3U, draw.args.srcExtent.depth, 0U, 0U);
        }
      }
    }

    /// @returns Index of the color attachment that can be copied within the render pass, or -1
    [[nodiscard]] static auto findInlineSource(const SwvkContext&              context,
                                               const SwvkImage&                dstImage,
                                               const VkImageSubresourceLayers& dstSubresource,
                                               const SwvkImage&                srcImage,
                                               const VkImageSubresourceLayers& srcSubresource)
      -> int32t {
      constexpr int32t kNone = -1;

      if (!context.m_flags.test(SwvkContextFlag::kGpRenderPassActive)) {
        return kNone;
      }

      // Ignore non-2D image due to extra complexity
      if (dstImage.info().type != VK_IMAGE_TYPE_2D || srcImage.info().type != VK_IMAGE_TYPE_2D) {
        return kNone;
      }

      // We need to write a storage image, so ignore non-color images
      if (dstSubresource.aspectMask
          != VK_IMAGE_ASPECT_COLOR_BIT
          || srcSubresource.aspectMask
          != VK_IMAGE_ASPECT_COLOR_BIT) {
        return kNone;
      }

      // Also ignore multisampled images since we don't handle or enable any of the
      // shaderStorageImageMultisample stuff and the corresponding DLRL cap. Only AMD/NV implement
      // that anyway, so probably not worth it.
      if (dstImage.info().sampleCount != VK_SAMPLE_COUNT_1_BIT) {
        return kNone;
      }

      // Check whether the source image is bound as a color attachment
      const int32t Index =
        context.findColorAttachmentIndex(srcImage, vk::makeSubresourceRange(srcSubresource));

      if (Index < 0) {
        return kNone;
      }

      // Destination must not be bound as a render target. We could technically support this by
      // drawing to that render target, but things would get complicated real fast and no game
      // actually seems to do that.
      if (context.isBoundAsRenderTarget(dstImage, vk::makeSubresourceRange(dstSubresource))) {
        return kNone;
      }

      // Ignore images with feedback loop usage since there are weird interactions.
      if ((srcImage.info().usage & VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT) != 0U) {
        return kNone;
      }

      // Make sure we can actually hit all the fast paths
      const SwvkDeviceFeatures& features = context.m_device->features();

      if (features.khrDynamicRenderingLocalRead.dynamicRenderingLocalRead
          == VK_FALSE
          || features.khrMaintenance10.maintenance10
          == VK_FALSE
          || !srcImage.hasUnifiedLayout()
          || !dstImage.hasUnifiedLayout()) {
        return kNone;
      }

      return Index;
    }

    /// @returns Whether a region of an attachment is inside of the framebuffer
    [[nodiscard]] static auto isInsideFramebuffer(const SwvkContext&              context,
                                                  const SwvkImageView&            view,
                                                  const VkImageSubresourceLayers& subresource,
                                                  VkOffset3D                      offset,
                                                  VkExtent3D extent) noexcept -> bool {
      const SwvkFramebufferSize Size = context.m_state.om.framebufferInfo.size();

      return static_cast<uint32t>(offset.x)
             + extent.width
             <= Size.width
             && static_cast<uint32t>(offset.y)
             + extent.height
             <= Size.height
             && subresource.baseArrayLayer
             + subresource.layerCount
             <= view.info().layerIndex
             + Size.layers;
    }

    /// @brief Makes sure that one image can be a storage image and the other an input attachment
    ///
    /// This may end the render pass.
    /// @returns Whether that is possible, and whether the render pass is still active
    [[nodiscard]] static auto prepareInlineImages(SwvkContext&                    context,
                                                  const Rc<SwvkImage>&            dstImage,
                                                  const VkImageSubresourceLayers& dstSubresource,
                                                  const Rc<SwvkImage>&            srcImage,
                                                  VkFormat dstFormat) -> bool {
      const SwvkDevice& device = *context.m_device;

      // Modern hardware tends to not suffer from adding STORAGE_IMAGE usage to images, so just do
      // that if unified layouts are supported
      SwvkImageUsageInfo srcUsage;
      srcUsage.usage  = VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
      srcUsage.stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      srcUsage.access = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;

      SwvkImageUsageInfo dstUsage;
      dstUsage.usage       = VK_IMAGE_USAGE_STORAGE_BIT;
      dstUsage.stages      = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      dstUsage.access      = VK_ACCESS_SHADER_WRITE_BIT;
      dstUsage.viewFormats = dakt::span(&dstFormat, 1U);

      if (isBlockCompressed(*dstImage)) {
        dstUsage.flags =
          VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;

        if (dstSubresource.layerCount
            > 1U
            && device.properties().khrMaintenance6.blockTexelViewCompatibleMultipleLayers
            == VK_FALSE) {
          return false;
        }
      }

      if ((dstImage->info().usage & VK_IMAGE_USAGE_STORAGE_BIT) == 0U) {
        const SwvkFormatFeatures    Support = device.getFormatFeatures(dstFormat);
        const VkFormatFeatureFlags2 Features =
          dstImage->info().tiling == VK_IMAGE_TILING_LINEAR ? Support.linear : Support.optimal;

        if ((Features & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) == 0U) {
          return false;
        }
      }

      if (!context.ensureImageCompatibility(dstImage, dstUsage)
          || !context.ensureImageCompatibility(srcImage, srcUsage)) {
        return false;
      }

      // Track access to the destination resource since it may be bound as a resource to graphics
      // shaders as well
      if (!dstImage->trackGfxStores()) {
        return false;
      }

      // Might have ended the render pass in the meantime. This is fine, just means that we'll end
      // up hitting the fast path next time.
      return context.m_flags.test(SwvkContextFlag::kGpRenderPassActive);
    }

    /// @returns The storage image view for a copy within a render pass
    [[nodiscard]] static auto createStorageView(SwvkImage&                      image,
                                                const VkImageSubresourceLayers& subresource,
                                                VkFormat format) -> Rc<SwvkImageView> {
      SwvkImageViewKey key;
      key.viewType =
        subresource.layerCount > 1U ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
      key.usage      = VK_IMAGE_USAGE_STORAGE_BIT;
      key.layout     = VK_IMAGE_LAYOUT_GENERAL;
      key.format     = format;
      key.aspects    = subresource.aspectMask;
      key.layerIndex = static_cast<uint16t>(subresource.baseArrayLayer);
      key.layerCount = static_cast<uint16t>(subresource.layerCount);
      key.mipIndex   = static_cast<uint8t>(subresource.mipLevel);
      key.mipCount   = 1U;
      return image.createView(key);
    }

    /// @returns The pipeline for the current render pass
    [[nodiscard]] static auto getInlinePipeline(const SwvkContext&   context,
                                                uint32t              attachment,
                                                const SwvkImageView& srcView,
                                                const SwvkImageView& dstView)
      -> SwvkMetaInputAttachmentImageCopy {
      const SwvkFramebufferInfo&            framebuffer = context.m_state.om.framebufferInfo;

      SwvkMetaInputAttachmentImageCopy::Key key;
      key.srcViewType   = srcView.info().viewType;
      key.dstViewType   = dstView.info().viewType;
      key.dstFormat     = dstView.info().format;
      key.srcAttachment = attachment;
      key.depthFormat   = framebuffer.getDepthFormat();

      for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
        key.colorFormats[i] = framebuffer.getColorFormat(i);
      }

      return context.m_common->metaCopy().getPipeline(key);
    }
};

void SwvkContext::copyImage(const Rc<SwvkImage>&            dstImage,
                            const VkImageSubresourceLayers& dstSubresource,
                            VkOffset3D                      dstOffset,
                            const Rc<SwvkImage>&            srcImage,
                            const VkImageSubresourceLayers& srcSubresource,
                            VkOffset3D                      srcOffset,
                            VkExtent3D                      extent) {
  if (copyImageClear(dstImage, dstSubresource, dstOffset, extent, srcImage, srcSubresource)
      || copyImageInline(
        dstImage, dstSubresource, dstOffset, srcImage, srcSubresource, srcOffset, extent)) {
    return;
  }

  bool useFb =
    !formatsAreImageCopyCompatible(*m_device, dstImage->info().format, srcImage->info().format);

  if (m_device->perfHints().preferFbDepthStencilCopy) {
    useFb = useFb
            || (dstSubresource.aspectMask
                == kDepthStencilAspects
                && (dstImage->info().usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
                != 0U
                && (srcImage->info().usage & VK_IMAGE_USAGE_SAMPLED_BIT)
                != 0U
                && srcImage
                != dstImage);
  }

  if (useFb) {
    copyImageFb(dstImage, dstSubresource, dstOffset, srcImage, srcSubresource, srcOffset, extent);
  } else {
    copyImageHw(dstImage, dstSubresource, dstOffset, srcImage, srcSubresource, srcOffset, extent);
  }

  if (dstImage->info().sampleCount > VK_SAMPLE_COUNT_1_BIT) {
    m_implicit_resolves.invalidate(*dstImage, vk::makeSubresourceRange(dstSubresource));
  }
}

void SwvkContext::copyImageHw(const Rc<SwvkImage>&            dstImage,
                              const VkImageSubresourceLayers& dstSubresource,
                              VkOffset3D                      dstOffset,
                              const Rc<SwvkImage>&            srcImage,
                              const VkImageSubresourceLayers& srcSubresource,
                              VkOffset3D                      srcOffset,
                              VkExtent3D                      extent) {
  // Upstream only puts the copied aspects into the barriers
  const VkImageSubresourceRange DstRange = barrierRange(*dstImage, dstSubresource);
  const VkImageSubresourceRange SrcRange = barrierRange(*srcImage, srcSubresource);

  // If we copy between disjoint regions of the same image subresources, make sure that we only do
  // one single transition to GENERAL.
  const bool bOverlap =
    dstImage == srcImage && vk::checkSubresourceRangeOverlap(DstRange, SrcRange);

  SmallVector<SwvkResourceAccess, 2U> batch;

  VkImageLayout                       dstLayout = VK_IMAGE_LAYOUT_GENERAL;
  VkImageLayout                       srcLayout = VK_IMAGE_LAYOUT_GENERAL;

  if (bOverlap) {
    batch.emplace_back(*dstImage,
                       makeCommonRange(DstRange, SrcRange),
                       dstLayout,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                       VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       false);
  } else {
    dstLayout = dstImage->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    srcLayout = srcImage->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

    SwvkResourceAccess& dstAccess =
      batch.emplace_back(*dstImage,
                         DstRange,
                         dstLayout,
                         VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                         VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         dstImage->isFullSubresource(dstSubresource, extent));
    dstAccess.imageOffset         = dstOffset;
    dstAccess.imageExtent         = extent;

    SwvkResourceAccess& srcAccess = batch.emplace_back(*srcImage,
                                                       SrcRange,
                                                       srcLayout,
                                                       VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                                       VK_ACCESS_2_TRANSFER_READ_BIT,
                                                       false);
    srcAccess.imageOffset         = srcOffset;
    srcAccess.imageExtent         = extent;
  }

  // Try to do the copy out of order to avoid barrier spam
  const AccessBatch   Accesses(batch.data(), batch.size());
  const SwvkCmdBuffer CmdBuffer = prepareOutOfOrderTransfer(SwvkCmdBuffer::kInitBuffer, Accesses);

  if (CmdBuffer == SwvkCmdBuffer::kExecBuffer) {
    endRenderPass(true);
  }

  syncResources(CmdBuffer, Accesses);

  const SwvkFormatInfo& dstFormat  = *dstImage->formatInfo();
  const SwvkFormatInfo& srcFormat  = *srcImage->formatInfo();

  VkImageAspectFlags    dstAspects = dstSubresource.aspectMask;
  VkImageAspectFlags    srcAspects = srcSubresource.aspectMask;

  while (dstAspects != 0U && srcAspects != 0U) {
    auto region                      = vk::makeStruct<VkImageCopy2>(VK_STRUCTURE_TYPE_IMAGE_COPY_2);
    region.srcSubresource            = srcSubresource;
    region.srcSubresource.aspectMask = vk::getNextAspect(srcAspects);
    region.srcOffset                 = srcOffset;
    region.dstSubresource            = dstSubresource;
    region.dstSubresource.aspectMask = vk::getNextAspect(dstAspects);
    region.dstOffset                 = dstOffset;
    region.extent                    = extent;

    if (srcFormat.flags.test(SwvkFormatFlag::kMultiPlane)) {
      region.srcOffset = planeOffset(
        srcOffset, srcFormat.planes[vk::getPlaneIndex(region.srcSubresource.aspectMask)]);
    }

    if (dstFormat.flags.test(SwvkFormatFlag::kMultiPlane)) {
      const SwvkPlaneFormatInfo& plane =
        dstFormat.planes[vk::getPlaneIndex(region.dstSubresource.aspectMask)];

      region.dstOffset      = planeOffset(dstOffset, plane);
      region.extent.width  /= plane.blockSize.width;
      region.extent.height /= plane.blockSize.height;
    }

    auto copyInfo           = vk::makeStruct<VkCopyImageInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2);
    copyInfo.srcImage       = srcImage->handle();
    copyInfo.srcImageLayout = srcLayout;
    copyInfo.dstImage       = dstImage->handle();
    copyInfo.dstImageLayout = dstLayout;
    copyInfo.regionCount    = 1U;
    copyInfo.pRegions       = &region;

    m_cmd->cmdCopyImage(CmdBuffer, copyInfo);
  }
}

void SwvkContext::copyImageFb(const Rc<SwvkImage>&     dstImage,
                              VkImageSubresourceLayers dstSubresource,
                              VkOffset3D               dstOffset,
                              const Rc<SwvkImage>&     srcImage,
                              VkImageSubresourceLayers srcSubresource,
                              VkOffset3D               srcOffset,
                              VkExtent3D               extent) {
  endRenderPass(true);
  unbindGraphicsPipeline();

  const SwvkMetaCopyFormats Formats =
    SwvkMetaCopyObjects::getCopyImageFormats(dstImage->info().format,
                                             dstSubresource.aspectMask,
                                             srcImage->info().format,
                                             srcSubresource.aspectMask);

  // Blocks of compressed images are pixels of the views
  if (isBlockCompressed(*dstImage)) {
    dstOffset = util::computeBlockOffset(dstOffset, dstImage->formatInfo()->blockSize);
  }

  if (isBlockCompressed(*srcImage)) {
    const VkExtent3D BlockSize = srcImage->formatInfo()->blockSize;
    srcOffset                  = util::computeBlockOffset(srcOffset, BlockSize);
    extent                     = util::computeBlockCount(extent, BlockSize);
  }

  // Guarantee that we can render to or sample the images
  if (!CopyImageHelpers::prepareImages(*this, dstImage, srcImage, Formats)) {
    Logger::error(str::format("SwvkContext: copyImageFb: Unsupported images:\n  dst format: ",
                              dstImage->info().format,
                              "\n  src format: ",
                              srcImage->info().format));
    return;
  }

  SharedHelpers::beginLabel(*this,
                            kMetaOpLabelColor,
                            "Copy image",
                            {dstImage->info().debugName, srcImage->info().debugName});

  // Create source and destination image views
  const SwvkMetaResolveViews Views(*dstImage,
                                   dstSubresource,
                                   Formats.dstFormat,
                                   *srcImage,
                                   srcSubresource,
                                   Formats.srcFormat,
                                   VK_SHADER_STAGE_FRAGMENT_BIT);

  const dakt::array          Batch = {
   makeTargetAccess(*dstImage,
                    dstSubresource,
                    Views.dstView->getLayout(),
                    dstImage->isFullSubresource(dstSubresource, extent)),
   SwvkResourceAccess(*srcImage,
                      barrierRange(*srcImage, srcSubresource),
                      Views.srcView->getLayout(),
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_READ_BIT,
                      false),
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

  const bool bStencil        = (dstSubresource.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U;
  const bool bBitwiseStencil = bStencil && m_device->features().extShaderStencilExport == VK_FALSE;

  SharedHelpers::beginRendering(
    *this,
    *Views.dstView,
    makeArea(dstOffset, extent),
    dstSubresource.layerCount,
    makeCopyAttachments(*Views.dstView, dstSubresource.aspectMask, bBitwiseStencil));

  // Perform the actual copy operation
  CopyImageHelpers::ImageDraw draw;
  draw.key.srcViewType               = Views.srcView->info().viewType;
  draw.key.dstFormat                 = Formats.dstFormat;
  draw.key.samples                   = dstImage->info().sampleCount;
  draw.args.srcOffset                = srcOffset;
  draw.args.srcExtent                = extent;
  draw.layerCount                    = dstSubresource.layerCount;
  draw.descriptors[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  draw.descriptors[0].descriptor     = Views.srcView->getDescriptor();
  draw.descriptors[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;

  if (Views.srcStencilView != nullptr) {
    draw.descriptors[1].descriptor = Views.srcStencilView->getDescriptor();
  }

  if (!bBitwiseStencil) {
    CopyImageHelpers::drawAspects(*this, draw, dstSubresource.aspectMask, false);
  } else {
    if (dstSubresource.aspectMask != VK_IMAGE_ASPECT_STENCIL_BIT) {
      CopyImageHelpers::drawAspects(
        *this,
        draw,
        dstSubresource.aspectMask & ~static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_STENCIL_BIT),
        false);
    }

    CopyImageHelpers::drawAspects(*this, draw, VK_IMAGE_ASPECT_STENCIL_BIT, true);
  }

  m_cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

  SharedHelpers::endLabel(*this);
}

auto SwvkContext::copyImageClear(const Rc<SwvkImage>&            dstImage,
                                 const VkImageSubresourceLayers& dstSubresource,
                                 VkOffset3D /*dstOffset*/,
                                 VkExtent3D                      dstExtent,
                                 const Rc<SwvkImage>&            srcImage,
                                 const VkImageSubresourceLayers& srcSubresource) -> bool {
  // If the source image has a pending deferred clear, we can implement the copy by clearing the
  // destination image to the same clear value.
  if ((dstImage->info().usage & kAttachmentUsage)
      == 0U
      || (srcImage->info().usage & kAttachmentUsage)
      == 0U) {
    return false;
  }

  // Ignore 3D images since those are complicated to handle
  if (dstImage->info().type == VK_IMAGE_TYPE_3D || srcImage->info().type == VK_IMAGE_TYPE_3D) {
    return false;
  }

  // Find a pending clear that overlaps with the source image
  const SwvkDeferredClear* pClear =
    findDeferredClear(*srcImage, vk::makeSubresourceRange(srcSubresource));

  if (pClear == nullptr) {
    return false;
  }

  // Create a view for the destination image with the general properties of the source image view
  // used for the clear
  SwvkImageViewKey viewKey = pClear->imageView->info();
  viewKey.viewType   = dstImage->info().type == VK_IMAGE_TYPE_1D ? VK_IMAGE_VIEW_TYPE_1D_ARRAY
                                                                 : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  viewKey.mipIndex   = static_cast<uint8t>(dstSubresource.mipLevel);
  viewKey.mipCount   = 1U;
  viewKey.layerIndex = static_cast<uint16t>(dstSubresource.baseArrayLayer);
  viewKey.layerCount = static_cast<uint16t>(dstSubresource.layerCount);

  // That is, if the formats are actually compatible so that we can safely use the same clear value
  if (!dstImage->isViewCompatible(viewKey.format)) {
    return false;
  }

  // Ignore mismatched size for now, needs more testing since we'd need to prepare the image first
  // and then call clearImageViewFb
  if (dstImage->mipLevelExtent(dstSubresource.mipLevel, dstSubresource.aspectMask) != dstExtent) {
    return false;
  }

  SwvkAttachment attachment;
  attachment.view               = dstImage->createView(viewKey);

  // The new clear may move the pending ones in memory
  const VkClearValue ClearValue = pClear->clearValue;

  clearRenderTarget(attachment, srcSubresource.aspectMask, ClearValue, 0U);
  return true;
}

auto SwvkContext::copyImageInline(const Rc<SwvkImage>&            dstImage,
                                  const VkImageSubresourceLayers& dstSubresource,
                                  VkOffset3D                      dstOffset,
                                  const Rc<SwvkImage>&            srcImage,
                                  const VkImageSubresourceLayers& srcSubresource,
                                  VkOffset3D                      srcOffset,
                                  VkExtent3D                      extent) -> bool {
  const int32t Attachment =
    CopyImageHelpers::findInlineSource(*this, *dstImage, dstSubresource, *srcImage, srcSubresource);

  if (Attachment < 0) {
    return false;
  }

  // We fake unified layouts on some GPUs, so we still need to ensure that we don't use the input
  // attachment path with invalid layouts. That could happen with the feedback loop layout in some
  // cases.
  const auto              Index = static_cast<uint32t>(Attachment);
  const Rc<SwvkImageView> SrcView(m_state.om.framebufferInfo.getColorTarget(Index).view);

  if (SrcView->getLayout() != VK_IMAGE_LAYOUT_GENERAL) {
    return false;
  }

  // Verify that the source region fits within the framebuffer
  if (!CopyImageHelpers::isInsideFramebuffer(*this, *SrcView, srcSubresource, srcOffset, extent)) {
    return false;
  }

  const VkFormat DstFormat = getLinearFormat(SrcView->info().format);

  if (!CopyImageHelpers::prepareInlineImages(
        *this, dstImage, dstSubresource, srcImage, DstFormat)) {
    return false;
  }

  // Create actual storage image view to bind for the copy
  const Rc<SwvkImageView> DstView =
    CopyImageHelpers::createStorageView(*dstImage, dstSubresource, DstFormat);

  // Check whether there are any hazards for the destination image, and track the write access as
  // necessary.
  for (const SwvkAccess Access : {SwvkAccess::kWrite, SwvkAccess::kRead}) {
    if (resourceHasAccess(*dstImage, dstSubresource, dstOffset, extent, Access, SwvkAccessOp())) {
      return false;
    }
  }

  accessImageRegion(SwvkCmdBuffer::kExecBuffer,
                    *dstImage,
                    dstSubresource,
                    dstOffset,
                    extent,
                    DstView->info().layout,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                    VK_ACCESS_2_SHADER_WRITE_BIT,
                    dstImage->info().layout,
                    dstImage->info().stages,
                    dstImage->info().access,
                    SwvkAccessOp());

  m_cmd->track(dstImage, SwvkAccess::kWrite);

  // Flush pending clears for the source image that we want to copy from
  const VkImageSubresourceRange SrcRange = vk::makeSubresourceRange(srcSubresource);

  if (findOverlappingDeferredClear(*srcImage, SrcRange) != nullptr) {
    flushClearsInline();
  }

  // Get pipeline for the current render pass setup
  const SwvkMetaInputAttachmentImageCopy Pipeline =
    CopyImageHelpers::getInlinePipeline(*this, Index, *SrcView, *DstView);

  SharedHelpers::beginLabel(*this,
                            kMetaOpLabelColor,
                            "Copy image",
                            {dstImage->info().debugName, srcImage->info().debugName});

  // Issue by-region barrier before the copy
  auto barrier  = vk::makeStruct<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
  barrier.image = srcImage->handle();
  barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  barrier.srcAccessMask =
    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
  barrier.dstStageMask     = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  barrier.dstAccessMask    = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
  barrier.oldLayout        = SrcView->getLayout();
  barrier.newLayout        = SrcView->getLayout();
  barrier.subresourceRange = SrcRange;

  auto depInfo             = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  depInfo.dependencyFlags  = VK_DEPENDENCY_BY_REGION_BIT;
  depInfo.imageMemoryBarrierCount = 1U;
  depInfo.pImageMemoryBarriers    = &barrier;

  m_cmd->cmdPipelineBarrier(SwvkCmdBuffer::kExecBuffer, depInfo);

  // Invalidate pipeline state and perform the actual draw
  unbindGraphicsPipeline();

  const VkRect2D Area = makeArea(srcOffset, extent);
  SharedHelpers::setArea(*this, Area);
  m_state.om.adjustRenderArea(Area, true);

  dakt::array<SwvkDescriptorWrite, 2U> descriptors;
  descriptors[0].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
  descriptors[0].descriptor     = SrcView->getDescriptor();
  descriptors[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  descriptors[1].descriptor     = DstView->getDescriptor();

  SwvkMetaInputAttachmentImageCopy::Args args;
  args.srcOffset = Area.offset;
  args.dstOffset = {.x = dstOffset.x, .y = dstOffset.y};

  if (isBlockCompressed(*dstImage)) {
    const VkExtent3D BlockSize  = dstImage->formatInfo()->blockSize;
    args.dstOffset.x           /= static_cast<int32t>(BlockSize.width);
    args.dstOffset.y           /= static_cast<int32t>(BlockSize.height);
  }

  m_cmd->cmdBindPipeline(
    SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Pipeline.pipeline);
  m_cmd->bindResources(SwvkCmdBuffer::kExecBuffer, Pipeline.layout, descriptors, {});

  for (uint32t i = 0U; i < dstSubresource.layerCount; i++) {
    args.srcLayer = i + srcSubresource.baseArrayLayer - SrcView->info().layerIndex;
    // The view begins with the first layer. Upstream adds that layer again.
    args.dstLayer = i;

    m_cmd->bindResources(
      SwvkCmdBuffer::kExecBuffer, Pipeline.layout, {}, dakt::as_bytes(dakt::span(&args, 1U)));
    m_cmd->cmdDraw(3U, 1U, 0U, 1U);
  }

  // Issue by-region barrier after the copy and before subsequent rendering
  dakt::swap(barrier.srcStageMask, barrier.dstStageMask);
  dakt::swap(barrier.srcAccessMask, barrier.dstAccessMask);

  m_cmd->cmdPipelineBarrier(SwvkCmdBuffer::kExecBuffer, depInfo);

  SharedHelpers::endLabel(*this);

  m_render_pass_barrier_src.stages |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  m_render_pass_barrier_src.access |=
    VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;

  m_state.om.attachmentMask.trackColorRead(Index);

  m_flags.set(SwvkContextFlag::kGpRenderPassSideEffects);
  return true;
}

DAKTLIB_END_NAMESPACE_SWVK
