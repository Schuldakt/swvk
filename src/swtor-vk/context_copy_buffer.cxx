/// @file context_copy_buffer.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Copies of the context between buffers and images
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <span>
#include <string>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_helpers.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_copy.hxx>
#include <swtor-vk/meta_resolve.hxx>
#include <swtor-vk/objects.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns Whether data of a buffer has the same layout as that of an image
[[nodiscard]] auto formatsAreBufferCopyCompatible(VkFormat imageFormat,
                                                  VkFormat bufferFormat) noexcept -> bool {
  if (bufferFormat == VK_FORMAT_UNDEFINED) {
    bufferFormat = imageFormat;
  }

  // Depth-stencil data is packed differently in client APIs than what we can do in Vulkan, and
  // these formats cannot be reinterpreted.
  const VkImageAspectFlags Aspects =
    lookupFormatInfo(imageFormat)->aspectMask | lookupFormatInfo(bufferFormat)->aspectMask;

  return (Aspects & kDepthStencilAspects) == 0U;
}

/// @returns The format of a texel buffer view that data of the given format is accessed with
[[nodiscard]] auto sanitizeTexelBufferFormat(VkFormat srcFormat) noexcept -> VkFormat {
  constexpr VkDeviceSize kSmallBlockSize = 8U;

  switch (srcFormat) {
    case VK_FORMAT_S8_UINT                 : return VK_FORMAT_R8_UINT;

    case VK_FORMAT_D16_UNORM               : return VK_FORMAT_R16_UINT;

    case VK_FORMAT_D16_UNORM_S8_UINT       : return VK_FORMAT_R16G16_UINT;

    case VK_FORMAT_D24_UNORM_S8_UINT       :
    case VK_FORMAT_X8_D24_UNORM_PACK32     :
    case VK_FORMAT_D32_SFLOAT              : return VK_FORMAT_R32_UINT;

    case VK_FORMAT_D32_SFLOAT_S8_UINT      : return VK_FORMAT_R32G32_UINT;

    case VK_FORMAT_A8_UNORM                : return VK_FORMAT_R8_UNORM;

    case VK_FORMAT_R5G6B5_UNORM_PACK16     :
    case VK_FORMAT_B5G6R5_UNORM_PACK16     :
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16   :
    case VK_FORMAT_A1B5G5R5_UNORM_PACK16   : return VK_FORMAT_R16_UINT;

    case VK_FORMAT_B8G8R8A8_SRGB           :
    case VK_FORMAT_B8G8R8A8_UNORM          : return VK_FORMAT_R8G8B8A8_UNORM;

    case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;

    case VK_FORMAT_A2R10G10B10_SNORM_PACK32: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;

    default                                : break;
  }

  const SwvkFormatInfo& info = *lookupFormatInfo(srcFormat);

  if (info.flags.test(SwvkFormatFlag::kBlockCompressed)) {
    return info.elementSize > kSmallBlockSize ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32_UINT;
  }

  return getLinearFormat(srcFormat);
}

/// @brief Applies an alignment of the client API to the size of a row, a slice or a layer
/// @param pitch Size of the packed data
/// @param alignment Alignment. If it is larger than the data, it is the pitch itself, and does not
///                  have to be a power of two.
/// @param minAlignment Alignments up to this one have no effect
[[nodiscard]] constexpr auto applyAlignment(VkDeviceSize pitch,
                                            VkDeviceSize alignment,
                                            VkDeviceSize minAlignment) noexcept -> VkDeviceSize {
  if (alignment <= minAlignment) {
    return pitch;
  }

  return alignment >= pitch ? alignment : align(pitch, alignment);
}

/// @brief Layout of the data in a texel buffer
struct TexelBufferLayout {
    VkFormat     viewFormat  = VK_FORMAT_UNDEFINED;
    VkDeviceSize elementSize = 0U;
    VkDeviceSize rowPitch    = 0U;
    VkDeviceSize slicePitch  = 0U;

    /// @returns Texels per row and rows per slice
    [[nodiscard]] auto extent() const noexcept -> VkExtent2D {
      return {
       .width  = static_cast<uint32t>(rowPitch / elementSize),
       .height = static_cast<uint32t>(slicePitch / rowPitch),
      };
    }

    /// @returns Whether shaders can address rows and slices, which takes whole texels
    [[nodiscard]] auto validate(VkFormat format) const -> bool {
      if (rowPitch % elementSize == 0U && slicePitch % elementSize == 0U) {
        return true;
      }

      Logger::error(str::format("SwvkContext: Pitches ",
                                rowPitch,
                                ",",
                                slicePitch,
                                " not a multiple of element size ",
                                elementSize,
                                " for format ",
                                format));
      return false;
    }
};

[[nodiscard]] auto computeTexelBufferLayout(const SwvkFormatInfo& formatInfo,
                                            VkFormat              viewFormat,
                                            VkExtent3D            extent,
                                            VkDeviceSize          rowAlignment,
                                            VkDeviceSize          sliceAlignment) noexcept
  -> TexelBufferLayout {
  TexelBufferLayout result;
  result.viewFormat  = viewFormat;
  result.elementSize = formatInfo.elementSize;
  result.rowPitch =
    applyAlignment(extent.width * result.elementSize, rowAlignment, result.elementSize);
  result.slicePitch =
    applyAlignment(extent.height * result.rowPitch, sliceAlignment, result.elementSize);
  return result;
}

/// @brief Changes an extent to blocks of a plane
[[nodiscard]] constexpr auto planeExtent(VkExtent3D                 extent,
                                         const SwvkPlaneFormatInfo& plane) noexcept -> VkExtent3D {
  return {
   .width  = extent.width / plane.blockSize.width,
   .height = extent.height / plane.blockSize.height,
   .depth  = extent.depth,
  };
}

/// @returns The part of an extent that is inside of a mip level
[[nodiscard]] constexpr auto
clampExtent(VkExtent3D extent, VkOffset3D offset, VkExtent3D mipExtent) noexcept -> VkExtent3D {
  return {
   .width  = dakt::min(extent.width, mipExtent.width - static_cast<uint32t>(offset.x)),
   .height = dakt::min(extent.height, mipExtent.height - static_cast<uint32t>(offset.y)),
   .depth  = dakt::min(extent.depth, mipExtent.depth - static_cast<uint32t>(offset.z)),
  };
}

/// @brief Part of a plane of an image, and its layout in a buffer
struct PlaneRegion {
    VkOffset3D   offset      = {};
    VkExtent3D   extent      = {};
    VkExtent3D   blockCount  = {};
    VkDeviceSize elementSize = 0U;
    VkDeviceSize rowPitch    = 0U;
    VkDeviceSize slicePitch  = 0U;

    /// @returns Size of all slices, with padding
    [[nodiscard]] auto paddedSize() const noexcept -> VkDeviceSize {
      return blockCount.depth * slicePitch;
    }

    /// @returns Offset of the end of the last row, without padding
    [[nodiscard]] auto usedSize() const noexcept -> VkDeviceSize {
      return ((blockCount.depth - 1U) * slicePitch)
             + ((blockCount.height - 1U) * rowPitch)
             + (blockCount.width * elementSize);
    }
};

[[nodiscard]] auto computePlaneRegion(const SwvkImage&   image,
                                      uint32t            mipLevel,
                                      VkImageAspectFlags aspect,
                                      VkOffset3D         offset,
                                      VkExtent3D         extent,
                                      VkDeviceSize       rowAlignment,
                                      VkDeviceSize       sliceAlignment) noexcept -> PlaneRegion {
  const SwvkFormatInfo& formatInfo = *image.formatInfo();

  PlaneRegion           result;
  result.offset      = offset;
  result.extent      = extent;
  result.elementSize = formatInfo.elementSize;

  if (formatInfo.flags.test(SwvkFormatFlag::kMultiPlane)) {
    const SwvkPlaneFormatInfo& plane = formatInfo.planes[vk::getPlaneIndex(aspect)];
    result.offset                    = planeOffset(offset, plane);
    result.extent                    = planeExtent(extent, plane);
    result.elementSize               = plane.elementSize;
  }

  // Fix up some edge cases with unaligned mips of block-compressed images
  result.extent = clampExtent(result.extent, result.offset, image.mipLevelExtent(mipLevel, aspect));

  // Vulkan can't really express row pitch in the same way that client APIs may expect, so we'll
  // need to do some heroics here and hope that it works
  result.blockCount = util::computeBlockCount(result.extent, formatInfo.blockSize);
  result.rowPitch =
    applyAlignment(result.blockCount.width * result.elementSize, rowAlignment, result.elementSize);
  result.slicePitch = result.blockCount.height * result.rowPitch;

  if (image.info().type == VK_IMAGE_TYPE_3D) {
    result.slicePitch = applyAlignment(result.slicePitch, sliceAlignment, result.elementSize);
  }

  return result;
}

/// @brief Computes how many bytes of a buffer a transfer accesses
///
/// Upstream leaves out the padding between rows and slices, so that commands which only use the end
/// of the data do not wait for the copy.
[[nodiscard]] auto computeTransferSize(const SwvkImage&                image,
                                       const VkImageSubresourceLayers& subresource,
                                       VkOffset3D                      offset,
                                       VkExtent3D                      extent,
                                       VkDeviceSize                    rowAlignment,
                                       VkDeviceSize sliceAlignment) noexcept -> VkDeviceSize {
  VkDeviceSize       paddedSize = 0U;
  VkDeviceSize       usedSize   = 0U;
  VkImageAspectFlags aspects    = subresource.aspectMask;

  while (aspects != 0U) {
    const PlaneRegion Region  = computePlaneRegion(image,
                                                   subresource.mipLevel,
                                                   vk::getNextAspect(aspects),
                                                   offset,
                                                   extent,
                                                   rowAlignment,
                                                   sliceAlignment);

    usedSize                  = paddedSize + Region.usedSize();
    paddedSize               += Region.paddedSize();
  }

  return ((subresource.layerCount - 1U) * applyAlignment(paddedSize, sliceAlignment, 0U))
         + usedSize;
}

} // namespace

struct SwvkContext::CopyBufferHelpers {
    /// @brief What the draws of a copy to an image need
    struct ImageUpload {
        SwvkMetaBufferToImageCopy::Key  key;
        SwvkMetaBufferToImageCopy::Args args;
        /// The texel buffer
        SwvkDescriptorWrite descriptor;
        uint32t             layerCount = 0U;
        /// Instances per draw, one for each slice of a 3D image
        uint32t instanceCount          = 0U;
        /// Whether stencil is written one bit at a time
        bool useBitwiseStencil         = false;
    };

    /// @returns The aspects of an image that data of a given format is written to
    [[nodiscard]] static auto uploadAspects(const SwvkImage&   image,
                                            VkFormat           bufferFormat,
                                            VkImageAspectFlags aspects) noexcept
      -> VkImageAspectFlags {
      VkImageAspectFlags result = image.formatInfo()->aspectMask;

      if ((result & kDepthStencilAspects) == 0U) {
        return result;
      }

      // In some cases we map a depth-only format to a depth-stencil format, don't try to write
      // stencil in that case.
      const VkImageAspectFlags PackedAspects = lookupFormatInfo(bufferFormat)->aspectMask;

      if ((result & PackedAspects) != 0U) {
        result &= PackedAspects;
      }

      return result & aspects;
    }

    /// @brief Creates the view that a copy renders to
    [[nodiscard]] static auto createTargetView(SwvkImage&                      image,
                                               const VkImageSubresourceLayers& subresource,
                                               VkOffset3D                      offset,
                                               VkExtent3D                      extent,
                                               VkFormat format) -> Rc<SwvkImageView> {
      const VkImageAspectFlags Aspects = image.formatInfo()->aspectMask;

      SwvkImageViewKey         key;
      key.format     = format;
      key.usage      = (Aspects & kDepthStencilAspects) != 0U
                         ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                         : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      key.aspects    = Aspects;
      key.mipIndex   = static_cast<uint8t>(subresource.mipLevel);
      key.mipCount   = 1U;
      key.layerIndex = static_cast<uint16t>(subresource.baseArrayLayer);
      key.layerCount = static_cast<uint16t>(subresource.layerCount);

      if (image.info().type == VK_IMAGE_TYPE_3D) {
        key.layerIndex = static_cast<uint16t>(offset.z);
        key.layerCount = static_cast<uint16t>(extent.depth);
      }

      key.viewType = SwvkMetaResolveViews::viewType(image, subresource, key.usage);
      return image.createView(key);
    }

    /// @brief Binds the pipeline for some aspects, and draws once per layer and stencil bit
    static void drawAspects(const SwvkContext& context,
                            ImageUpload&       upload,
                            VkImageAspectFlags aspects,
                            bool               bitwiseStencil) {
      SwvkCommandList& cmd                 = *context.m_cmd;

      upload.key.dstAspects                = aspects;
      upload.key.bitwiseStencil            = bitwiseStencil ? VK_TRUE : VK_FALSE;

      const SwvkMetaBufferToImageCopy Meta = context.m_common->metaCopy().getPipeline(upload.key);

      cmd.cmdBindPipeline(
        SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Meta.pipeline);
      cmd.bindResources(
        SwvkCmdBuffer::kExecBuffer, Meta.layout, dakt::span(&upload.descriptor, 1U), {});

      const uint32t DrawCount = bitwiseStencil ? kStencilBits : 1U;

      for (uint32t layer = 0U; layer < upload.layerCount; layer++) {
        upload.args.layerIndex = layer;

        for (uint32t i = 0U; i < DrawCount; i++) {
          upload.args.stencilBit = bitwiseStencil ? 1U << i : 0U;

          cmd.bindResources(SwvkCmdBuffer::kExecBuffer,
                            Meta.layout,
                            {},
                            dakt::as_bytes(dakt::span(&upload.args, 1U)));

          if (bitwiseStencil) {
            cmd.cmdSetStencilWriteMask(VK_STENCIL_FACE_FRONT_AND_BACK, upload.args.stencilBit);
          }

          cmd.cmdDraw(3U, upload.instanceCount, 0U, 0U);
        }
      }
    }

    /// @brief Draws all aspects of a copy to an image
    static void draw(const SwvkContext& context, ImageUpload& upload, VkImageAspectFlags aspects) {
      if (!upload.useBitwiseStencil) {
        drawAspects(context, upload, aspects, false);
        return;
      }

      const VkImageAspectFlags Stencil = aspects & VK_IMAGE_ASPECT_STENCIL_BIT;

      if (aspects != VK_IMAGE_ASPECT_STENCIL_BIT) {
        drawAspects(context, upload, aspects & ~Stencil, false);
      }

      if (Stencil != 0U) {
        drawAspects(context, upload, Stencil, true);
      }
    }
};

void SwvkContext::copyBufferToImage(const Rc<SwvkImage>&            dstImage,
                                    const VkImageSubresourceLayers& dstSubresource,
                                    VkOffset3D                      dstOffset,
                                    VkExtent3D                      dstExtent,
                                    const Rc<SwvkBuffer>&           srcBuffer,
                                    VkDeviceSize                    srcOffset,
                                    VkDeviceSize                    rowAlignment,
                                    VkDeviceSize                    sliceAlignment,
                                    VkFormat                        srcFormat) {
  const SwvkImageCreateInfo& info = dstImage->info();

  if (formatsAreBufferCopyCompatible(info.format, srcFormat)
      && info.sampleCount
      == VK_SAMPLE_COUNT_1_BIT) {
    copyBufferToImageHw(dstImage,
                        dstSubresource,
                        dstOffset,
                        dstExtent,
                        srcBuffer,
                        srcOffset,
                        rowAlignment,
                        sliceAlignment);
  } else {
    copyBufferToImageFb(dstImage,
                        dstSubresource,
                        dstOffset,
                        dstExtent,
                        srcBuffer,
                        srcOffset,
                        rowAlignment,
                        sliceAlignment,
                        srcFormat != VK_FORMAT_UNDEFINED ? srcFormat : info.format);
  }
}

void SwvkContext::copyImageToBuffer(const Rc<SwvkBuffer>&           dstBuffer,
                                    VkDeviceSize                    dstOffset,
                                    VkDeviceSize                    rowAlignment,
                                    VkDeviceSize                    sliceAlignment,
                                    VkFormat                        dstFormat,
                                    const Rc<SwvkImage>&            srcImage,
                                    const VkImageSubresourceLayers& srcSubresource,
                                    VkOffset3D                      srcOffset,
                                    VkExtent3D                      srcExtent) {
  const VkFormat ImageFormat = srcImage->info().format;

  if (formatsAreBufferCopyCompatible(ImageFormat, dstFormat)) {
    copyImageToBufferHw(dstBuffer,
                        dstOffset,
                        rowAlignment,
                        sliceAlignment,
                        srcImage,
                        srcSubresource,
                        srcOffset,
                        srcExtent);
  } else {
    copyImageToBufferCs(dstBuffer,
                        dstOffset,
                        rowAlignment,
                        sliceAlignment,
                        dstFormat != VK_FORMAT_UNDEFINED ? dstFormat : ImageFormat,
                        srcImage,
                        srcSubresource,
                        srcOffset,
                        srcExtent);
  }
}

template <bool ToImage>
void SwvkContext::copyImageBufferData(SwvkCmdBuffer                   cmdBuffer,
                                      const Rc<SwvkImage>&            image,
                                      const VkImageSubresourceLayers& imageSubresource,
                                      VkOffset3D                      imageOffset,
                                      VkExtent3D                      imageExtent,
                                      VkImageLayout                   imageLayout,
                                      const SwvkResourceBufferInfo&   bufferSlice,
                                      VkDeviceSize                    bufferRowAlignment,
                                      VkDeviceSize                    bufferSliceAlignment) {
  const SwvkFormatInfo& formatInfo   = *image->formatInfo();
  const bool            bMultiPlane  = formatInfo.flags.test(SwvkFormatFlag::kMultiPlane);

  VkDeviceSize          bufferOffset = bufferSlice.offset;

  // Do one copy region per layer in case the buffer memory layout is weird
  const uint32t LayerCount =
    bufferSliceAlignment != 0U || bMultiPlane ? 1U : imageSubresource.layerCount;

  for (uint32t i = 0U; i < imageSubresource.layerCount; i += LayerCount) {
    VkDeviceSize       aspectOffset = bufferOffset;
    VkImageAspectFlags aspects      = imageSubresource.aspectMask;

    while (aspects != 0U) {
      const VkImageAspectFlags Aspect = vk::getNextAspect(aspects);
      const PlaneRegion        Plane  = computePlaneRegion(*image,
                                                           imageSubresource.mipLevel,
                                                           Aspect,
                                                           imageOffset,
                                                           imageExtent,
                                                           bufferRowAlignment,
                                                           bufferSliceAlignment);

      auto region = vk::makeStruct<VkBufferImageCopy2>(VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2);
      region.bufferOffset = aspectOffset;
      region.bufferRowLength =
        static_cast<uint32t>(formatInfo.blockSize.width * Plane.rowPitch / Plane.elementSize);
      region.bufferImageHeight =
        static_cast<uint32t>(formatInfo.blockSize.height * Plane.slicePitch / Plane.rowPitch);
      region.imageSubresource.aspectMask     = Aspect;
      region.imageSubresource.baseArrayLayer = imageSubresource.baseArrayLayer + i;
      region.imageSubresource.layerCount     = LayerCount;
      region.imageSubresource.mipLevel       = imageSubresource.mipLevel;
      region.imageOffset                     = Plane.offset;
      region.imageExtent                     = Plane.extent;

      // Perform the actual copy
      if constexpr (ToImage) {
        auto copyInfo =
          vk::makeStruct<VkCopyBufferToImageInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2);
        copyInfo.srcBuffer      = bufferSlice.buffer;
        copyInfo.dstImage       = image->handle();
        copyInfo.dstImageLayout = imageLayout;
        copyInfo.regionCount    = 1U;
        copyInfo.pRegions       = &region;

        m_cmd->cmdCopyBufferToImage(cmdBuffer, copyInfo);
      } else {
        auto copyInfo =
          vk::makeStruct<VkCopyImageToBufferInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2);
        copyInfo.srcImage       = image->handle();
        copyInfo.srcImageLayout = imageLayout;
        copyInfo.dstBuffer      = bufferSlice.buffer;
        copyInfo.regionCount    = 1U;
        copyInfo.pRegions       = &region;

        m_cmd->cmdCopyImageToBuffer(cmdBuffer, copyInfo);
      }

      aspectOffset += Plane.paddedSize();
    }

    // Advance to next layer. This is non-trivial for multi-plane formats since plane data for each
    // layer is expected to be packed.
    bufferOffset += applyAlignment(aspectOffset - bufferOffset, bufferSliceAlignment, 0U);
  }
}

void SwvkContext::copyBufferToImageHw(const Rc<SwvkImage>&            image,
                                      const VkImageSubresourceLayers& imageSubresource,
                                      VkOffset3D                      imageOffset,
                                      VkExtent3D                      imageExtent,
                                      const Rc<SwvkBuffer>&           buffer,
                                      VkDeviceSize                    bufferOffset,
                                      VkDeviceSize                    bufferRowAlignment,
                                      VkDeviceSize                    bufferSliceAlignment) {
  const VkDeviceSize DataSize = computeTransferSize(
    *image, imageSubresource, imageOffset, imageExtent, bufferRowAlignment, bufferSliceAlignment);

  // We may copy to only one aspect at a time, but pipeline barriers need to have all available
  // aspect bits set
  const VkImageLayout     DstLayout      = image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

  VkImageSubresourceRange dstSubresource = vk::makeSubresourceRange(imageSubresource);
  dstSubresource.aspectMask              = image->formatInfo()->aspectMask;

  SwvkResourceAccess imageAccess(*image,
                                 dstSubresource,
                                 DstLayout,
                                 VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                 VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                 image->isFullSubresource(imageSubresource, imageExtent));
  imageAccess.imageOffset = imageOffset;
  imageAccess.imageExtent = imageExtent;

  const dakt::array Batch = {
   SwvkResourceAccess(*buffer,
                      bufferOffset,
                      DataSize,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_READ_BIT),
   imageAccess,
  };

  // Try to perform image uploads on the async transfer queue
  const bool bFromVidmem        = (buffer->memFlags() & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0U;

  const SwvkCmdBuffer CmdBuffer = prepareOutOfOrderTransfer(
    bFromVidmem ? SwvkCmdBuffer::kInitBuffer : SwvkCmdBuffer::kSdmaBuffer, Batch);

  if (CmdBuffer == SwvkCmdBuffer::kExecBuffer) {
    endRenderPass(true);
  }

  syncResources(CmdBuffer, Batch);

  copyImageBufferData<true>(CmdBuffer,
                            image,
                            imageSubresource,
                            imageOffset,
                            imageExtent,
                            DstLayout,
                            buffer->getSliceInfo(bufferOffset, DataSize),
                            bufferRowAlignment,
                            bufferSliceAlignment);
}

void SwvkContext::copyBufferToImageFb(const Rc<SwvkImage>&            image,
                                      const VkImageSubresourceLayers& imageSubresource,
                                      VkOffset3D                      imageOffset,
                                      VkExtent3D                      imageExtent,
                                      const Rc<SwvkBuffer>&           buffer,
                                      VkDeviceSize                    bufferOffset,
                                      VkDeviceSize                    bufferRowAlignment,
                                      VkDeviceSize                    bufferSliceAlignment,
                                      VkFormat                        bufferFormat) {
  endRenderPass(true);
  unbindGraphicsPipeline();

  // Ensure we can render to the destination image
  const SwvkFormatInfo& imageFormatInfo = *image->formatInfo();
  const bool            bDepthStencil   = (imageFormatInfo.aspectMask & kDepthStencilAspects) != 0U;
  const bool            bVolume         = image->info().type == VK_IMAGE_TYPE_3D;

  VkFormat              viewFormat      = image->info().format;

  SwvkImageUsageInfo    imageUsage;
  imageUsage.usage       = bDepthStencil ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                         : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  imageUsage.viewFormats = dakt::span(&viewFormat, 1U);

  if (imageFormatInfo.flags.test(SwvkFormatFlag::kBlockCompressed)) {
    imageOffset       = util::computeBlockOffset(imageOffset, imageFormatInfo.blockSize);
    imageExtent       = util::computeBlockCount(imageExtent, imageFormatInfo.blockSize);

    bufferFormat      = sanitizeTexelBufferFormat(image->info().format);
    viewFormat        = bufferFormat;

    imageUsage.flags |= VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
  }

  if (bVolume) {
    imageUsage.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
  }

  if (!ensureImageCompatibility(image, imageUsage)) {
    Logger::error(str::format("SwvkContext: copyBufferToImageFb: Unsupported image:\n  format: ",
                              image->info().format));
    return;
  }

  // Check source format and compute the actual pitches
  const SwvkFormatInfo& formatInfo = *lookupFormatInfo(bufferFormat);

  if (formatInfo.flags.test(SwvkFormatFlag::kMultiPlane)) {
    Logger::error(
      "SwvkContext: Planar formats not supported for shader-based buffer to image copies");
    return;
  }

  const TexelBufferLayout Layout = computeTexelBufferLayout(formatInfo,
                                                            sanitizeTexelBufferFormat(bufferFormat),
                                                            imageExtent,
                                                            bufferRowAlignment,
                                                            bufferSliceAlignment);

  if (!Layout.validate(bufferFormat)) {
    return;
  }

  SharedHelpers::beginLabel(
    *this, kMetaOpLabelColor, "Upload image", {image->info().debugName, buffer->info().debugName});

  // Create texel buffer view to read from
  const Rc<SwvkBufferView> BufferView = buffer->createView({
   .format = Layout.viewFormat,
   .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
   .offset = bufferOffset,
   .size   = Layout.slicePitch * imageExtent.depth * imageSubresource.layerCount,
  });

  // Create image view to render to
  const Rc<SwvkImageView> ImageView   = CopyBufferHelpers::createTargetView(
    *image, imageSubresource, imageOffset, imageExtent, viewFormat);

  const bool                  bDiscard = image->isFullSubresource(imageSubresource, imageExtent);

  const VkPipelineStageFlags2 DstStages =
    bDepthStencil ? kDepthStages : VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

  const VkAccessFlags2 DstAccess = bDepthStencil
                                     ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                                         | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                                     : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

  const dakt::array    Batch     = {
   SwvkResourceAccess(
     *BufferView, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT),
   SwvkResourceAccess(*ImageView, DstStages, DstAccess, bDiscard),
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

  // Stencil is cleared to zero if we need bitwise copies
  const bool bBitwiseStencil = (imageSubresource.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT)
                               != 0U
                               && m_device->features().extShaderStencilExport
                               == VK_FALSE;

  SharedHelpers::beginRendering(
    *this,
    *ImageView,
    makeArea(imageOffset, imageExtent),
    ImageView->info().layerCount,
    makeCopyAttachments(*ImageView, imageSubresource.aspectMask, bBitwiseStencil));

  CopyBufferHelpers::ImageUpload upload;
  // Need to pass the unmodified view type here to handle 3D properly
  upload.key.dstViewType           = SwvkMetaResolveViews::viewType(*image, imageSubresource, 0U);
  upload.key.srcFormat             = bufferFormat;
  upload.key.dstFormat             = viewFormat;
  upload.key.bufferFormat          = Layout.viewFormat;
  upload.key.samples               = image->info().sampleCount;
  upload.args.srcExtent            = Layout.extent();
  upload.args.dstExtent            = imageExtent;
  upload.descriptor.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
  upload.descriptor.descriptor     = BufferView->getDescriptor(false);
  upload.layerCount                = imageSubresource.layerCount;
  upload.instanceCount             = imageExtent.depth;
  upload.useBitwiseStencil         = bBitwiseStencil;

  CopyBufferHelpers::draw(
    *this,
    upload,
    CopyBufferHelpers::uploadAspects(*image, bufferFormat, imageSubresource.aspectMask));

  m_cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

  SharedHelpers::endLabel(*this);
}

void SwvkContext::copyImageToBufferHw(const Rc<SwvkBuffer>&           buffer,
                                      VkDeviceSize                    bufferOffset,
                                      VkDeviceSize                    bufferRowAlignment,
                                      VkDeviceSize                    bufferSliceAlignment,
                                      const Rc<SwvkImage>&            image,
                                      const VkImageSubresourceLayers& imageSubresource,
                                      VkOffset3D                      imageOffset,
                                      VkExtent3D                      imageExtent) {
  endRenderPass(true);

  const VkDeviceSize DataSize = computeTransferSize(
    *image, imageSubresource, imageOffset, imageExtent, bufferRowAlignment, bufferSliceAlignment);

  // We may copy to only one aspect of a depth-stencil image, but pipeline barriers need to have all
  // aspect bits set
  VkImageSubresourceRange srcSubresource = vk::makeSubresourceRange(imageSubresource);
  srcSubresource.aspectMask              = image->formatInfo()->aspectMask;

  // Select a suitable image layout for the transfer op
  const VkImageLayout SrcLayout          = image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

  SwvkResourceAccess  imageAccess(*image,
                                  srcSubresource,
                                  SrcLayout,
                                  VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                  VK_ACCESS_2_TRANSFER_READ_BIT,
                                  false);
  imageAccess.imageOffset = imageOffset;
  imageAccess.imageExtent = imageExtent;

  const dakt::array Batch = {
   SwvkResourceAccess(*buffer,
                      bufferOffset,
                      DataSize,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT),
   imageAccess,
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

  copyImageBufferData<false>(SwvkCmdBuffer::kExecBuffer,
                             image,
                             imageSubresource,
                             imageOffset,
                             imageExtent,
                             SrcLayout,
                             buffer->getSliceInfo(bufferOffset, DataSize),
                             bufferRowAlignment,
                             bufferSliceAlignment);
}

void SwvkContext::copyImageToBufferCs(const Rc<SwvkBuffer>&           buffer,
                                      VkDeviceSize                    bufferOffset,
                                      VkDeviceSize                    bufferRowAlignment,
                                      VkDeviceSize                    bufferSliceAlignment,
                                      VkFormat                        bufferFormat,
                                      const Rc<SwvkImage>&            image,
                                      const VkImageSubresourceLayers& imageSubresource,
                                      VkOffset3D                      imageOffset,
                                      VkExtent3D                      imageExtent) {
  endRenderPass(true);
  unbindGraphicsPipeline();

  // Ensure we can read the source image
  SwvkImageUsageInfo imageUsage;
  imageUsage.usage = VK_IMAGE_USAGE_SAMPLED_BIT;

  if (!ensureImageCompatibility(image, imageUsage)) {
    Logger::error("SwvkContext: copyImageToBufferCs: Failed to make image shader-readable.");
    return;
  }

  const VkFormat        ViewFormat = sanitizeTexelBufferFormat(bufferFormat);
  const SwvkFormatInfo& formatInfo = *lookupFormatInfo(ViewFormat);

  if (formatInfo.flags.test(SwvkFormatFlag::kMultiPlane)) {
    Logger::error(
      "SwvkContext: Planar formats not supported for shader-based image to buffer copies");
    return;
  }

  const TexelBufferLayout Layout = computeTexelBufferLayout(
    formatInfo, ViewFormat, imageExtent, bufferRowAlignment, bufferSliceAlignment);

  if (!Layout.validate(bufferFormat)) {
    return;
  }

  SharedHelpers::beginLabel(*this,
                            kMetaOpLabelColor,
                            "Readback image",
                            {buffer->info().debugName, image->info().debugName});

  // Create texel buffer view to write to
  const Rc<SwvkBufferView> BufferView = buffer->createView({
   .format = ViewFormat,
   .usage  = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
   .offset = bufferOffset,
   .size   = Layout.slicePitch * imageExtent.depth * imageSubresource.layerCount,
  });

  // Create image views
  SwvkImageViewKey viewKey;
  viewKey.viewType =
    SwvkMetaResolveViews::viewType(*image, imageSubresource, VK_IMAGE_USAGE_SAMPLED_BIT);
  viewKey.usage  = VK_IMAGE_USAGE_SAMPLED_BIT;
  viewKey.format = getLinearFormat(image->info().format);
  viewKey.aspects =
    image->formatInfo()->aspectMask & ~static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_STENCIL_BIT);
  viewKey.mipIndex   = static_cast<uint8t>(imageSubresource.mipLevel);
  viewKey.mipCount   = 1U;
  viewKey.layerIndex = static_cast<uint16t>(imageSubresource.baseArrayLayer);
  viewKey.layerCount = static_cast<uint16t>(imageSubresource.layerCount);

  const Rc<SwvkImageView>             ImageView = image->createView(viewKey);
  Rc<SwvkImageView>                   stencilView;

  dakt::array<SwvkDescriptorWrite, 3> descriptors;
  descriptors[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
  descriptors[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  descriptors[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;

  if ((imageSubresource.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
    viewKey.aspects = VK_IMAGE_ASPECT_STENCIL_BIT;
    stencilView     = image->createView(viewKey);
  }

  // Transition image to a layout we can use for reading as necessary. As for the other copies, all
  // aspects have to change their layout, which upstream forgets here.
  VkImageSubresourceRange srcSubresource = vk::makeSubresourceRange(imageSubresource);
  srcSubresource.aspectMask              = image->formatInfo()->aspectMask;

  SwvkResourceAccess imageAccess(*image,
                                 srcSubresource,
                                 ImageView->getLayout(),
                                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_2_SHADER_READ_BIT,
                                 false);
  imageAccess.imageOffset = imageOffset;
  imageAccess.imageExtent = imageExtent;

  const dakt::array Batch = {
   SwvkResourceAccess(
     *BufferView, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT),
   imageAccess,
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

  descriptors[0].descriptor = BufferView->getDescriptor(false);
  descriptors[1].descriptor = ImageView->getDescriptor();
  descriptors[2].descriptor = stencilView != nullptr ? stencilView->getDescriptor() : nullptr;

  // Retrieve pipeline
  SwvkMetaImageToBufferCopy::Key key;
  key.srcViewType                       = viewKey.viewType;
  key.srcFormat                         = bufferFormat;
  key.dstFormat                         = ViewFormat;

  const SwvkMetaImageToBufferCopy Meta  = m_common->metaCopy().getPipeline(key);

  // Compute number of workgroups
  VkExtent3D workgroupCount             = util::computeBlockCount(imageExtent, Meta.workgroupSize);
  workgroupCount.depth                 *= imageSubresource.layerCount;

  // Set up shader arguments and dispatch shader
  SwvkMetaImageToBufferCopy::Args args;
  args.dstExtent = Layout.extent();
  args.srcOffset = imageOffset;
  args.srcExtent = imageExtent;

  m_cmd->cmdBindPipeline(SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, Meta.pipeline);
  m_cmd->bindResources(
    SwvkCmdBuffer::kExecBuffer, Meta.layout, descriptors, dakt::as_bytes(dakt::span(&args, 1U)));
  m_cmd->cmdDispatch(
    SwvkCmdBuffer::kExecBuffer, workgroupCount.width, workgroupCount.height, workgroupCount.depth);

  SharedHelpers::endLabel(*this);
}

DAKTLIB_END_NAMESPACE_SWVK
