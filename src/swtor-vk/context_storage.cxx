/// @file context_storage.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The part of the context that initializes, extends and moves the storage of resources
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <span>
#include <utility>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <util/small_vector.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Number of subresource ranges that are processed without allocating memory
constexpr usize kEmbeddedRanges = 16U;

using SubresourceRanges         = SmallVector<VkImageSubresourceRange, kEmbeddedRanges>;
using ImageBarriers             = SmallVector<VkImageMemoryBarrier2, kEmbeddedRanges>;

/// @brief Finds the initialized subresources of an image
/// @param image The image
/// @param splitLevels Whether each range may only have one mip level
/// @returns As few ranges as possible: the image, whole mip levels, or single subresources
auto initializedSubresources(const SwvkImage& image, bool splitLevels) -> SubresourceRanges {
  const VkImageSubresourceRange All = image.getAvailableSubresources();
  SubresourceRanges             result;

  if (!splitLevels && image.isInitialized(All)) {
    result.push_back(All);
    return result;
  }

  for (uint32t level = 0U; level < All.levelCount; level++) {
    VkImageSubresourceRange range = All;
    range.baseMipLevel            = level;
    range.levelCount              = 1U;

    if (image.isInitialized(range)) {
      result.push_back(range);
      continue;
    }

    range.layerCount = 1U;

    for (uint32t layer = 0U; layer < All.layerCount; layer++) {
      range.baseArrayLayer = layer;

      if (image.isInitialized(range)) {
        result.push_back(range);
      }
    }
  }

  return result;
}

/// @returns A barrier for one of the two storages of an image, without stages, accesses and layouts
auto makeStorageBarrier(const SwvkImage&               image,
                        VkImage                        handle,
                        const VkImageSubresourceRange& subresources) noexcept
  -> VkImageMemoryBarrier2 {
  auto barrier = vk::makeStruct<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image               = handle;
  barrier.subresourceRange    = subresources;

  if (image.info().type == VK_IMAGE_TYPE_3D) {
    barrier.subresourceRange.baseArrayLayer = 0U;
    barrier.subresourceRange.layerCount     = VK_REMAINING_ARRAY_LAYERS;
  }

  return barrier;
}

/// @brief Adds the barriers that prepare the old and the new storage of an image for the copy
void addCopyBarriers(ImageBarriers& barriers, const SwvkRelocateImageInfo& relocation) {
  const SwvkImage&           image = *relocation.image;
  const SwvkImageCreateInfo& info  = image.info();

  // The source image may only be partially initialized. Ignore any subresources that aren't, but
  // try to process as much in one go as possible.
  for (const VkImageSubresourceRange& range : initializedSubresources(image, false)) {
    VkImageMemoryBarrier2 dstBarrier =
      makeStorageBarrier(image, relocation.storage->getImageInfo().image, range);
    dstBarrier.srcStageMask  = info.stages;
    dstBarrier.dstStageMask  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    dstBarrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    dstBarrier.oldLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
    dstBarrier.newLayout     = image.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    barriers.push_back(dstBarrier);

    VkImageMemoryBarrier2 srcBarrier = makeStorageBarrier(image, image.handle(), range);
    srcBarrier.srcStageMask          = info.stages;
    srcBarrier.srcAccessMask         = info.access;
    srcBarrier.dstStageMask          = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    srcBarrier.dstAccessMask         = VK_ACCESS_2_TRANSFER_READ_BIT;
    srcBarrier.oldLayout             = info.layout;
    srcBarrier.newLayout             = image.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barriers.push_back(srcBarrier);
  }
}

/// @brief Records image barriers, and a memory barrier if there is any
void recordBarriers(SwvkCommandList&        cmd,
                    const VkMemoryBarrier2& memoryBarrier,
                    const ImageBarriers&    imageBarriers,
                    bool                    hasMemoryBarrier) {
  auto depInfo = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  depInfo.imageMemoryBarrierCount = static_cast<uint32t>(imageBarriers.size());
  depInfo.pImageMemoryBarriers    = imageBarriers.data();

  if (hasMemoryBarrier) {
    depInfo.memoryBarrierCount = 1U;
    depInfo.pMemoryBarriers    = &memoryBarrier;
  }

  cmd.cmdPipelineBarrier(SwvkCmdBuffer::kExecBuffer, depInfo);
}

/// @returns Size of a mip level in the texels of one aspect
auto aspectExtent(const SwvkImage& image, uint32t level, VkImageAspectFlags aspect) noexcept
  -> VkExtent3D {
  const SwvkFormatInfo& format = *image.formatInfo();
  VkExtent3D            extent = image.mipLevelExtent(level);

  if (format.flags.test(SwvkFormatFlag::kMultiPlane)) {
    const VkExtent2D BlockSize  = format.planes[vk::getPlaneIndex(aspect)].blockSize;
    extent.width               /= BlockSize.width;
    extent.height              /= BlockSize.height;
  }

  return extent;
}

/// @returns Whether the image has been created with the given usage, flags and view formats
auto supportsUsage(const SwvkImage& image, const SwvkImageUsageInfo& usageInfo) -> bool {
  const SwvkImageCreateInfo& info = image.info();

  return (info.usage & usageInfo.usage)
         == usageInfo.usage
         && (info.flags & usageInfo.flags)
         == usageInfo.flags
         && dakt::ranges::all_of(usageInfo.viewFormats, [&image](VkFormat format) -> bool {
              return image.isViewCompatible(format);
            });
}

/// @returns Whether regular barriers of the image handle the given accesses and layout
auto supportsAccess(const SwvkImage& image, const SwvkImageUsageInfo& usageInfo) noexcept -> bool {
  const SwvkImageCreateInfo& info = image.info();

  return (info.stages & usageInfo.stages)
         == usageInfo.stages
         && (info.access & usageInfo.access)
         == usageInfo.access
         && (usageInfo.layout == VK_IMAGE_LAYOUT_UNDEFINED || info.layout == usageInfo.layout);
}

/// @returns The format features that an image needs for the given usage
auto requiredFeatures(VkImageUsageFlags usage) noexcept -> VkFormatFeatureFlags2 {
  struct Entry {
      VkImageUsageFlags     usage   = 0U;
      VkFormatFeatureFlags2 feature = 0U;
  };

  constexpr auto        kEntries = dakt::to_array<Entry>({
   {        .usage   = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
    .feature = VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT                                                     },
   {.usage   = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
    .feature = VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT                                             },
   {                   .usage = VK_IMAGE_USAGE_SAMPLED_BIT, .feature = VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT},
   {                   .usage = VK_IMAGE_USAGE_STORAGE_BIT, .feature = VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT},
   {              .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT,  .feature = VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT},
   {              .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT,  .feature = VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT},
  });

  VkFormatFeatureFlags2 result   = 0U;

  for (const Entry& entry : kEntries) {
    if ((usage & entry.usage) != 0U) {
      result |= entry.feature;
    }
  }

  return result;
}

/// @returns Whether an image, which Vulkan can clear, may also be cleared on this driver
[[nodiscard]] auto canClearImage(const SwvkDevice& device, const SwvkImage& image) noexcept
  -> bool {
  constexpr VkImageUsageFlags kAttachment =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  return !device.perfHints().clearImageBug
         || (image.info().usage & kAttachment)
         != 0U
         || image.formatInfo()->aspectMask
         != VK_IMAGE_ASPECT_COLOR_BIT;
}

} // namespace

struct SwvkContext::StorageHelpers {
    /// @brief Initializes an image with a clear, which only the graphics queue can do
    static void
    clearImage(SwvkContext& ctx, SwvkImage& image, const VkImageSubresourceRange& subresources);

    /// @brief Initializes an image with copies of a zero buffer on the transfer queue
    static void copyZeros(SwvkContext&                   ctx,
                          const SwvkImage&               image,
                          const VkImageSubresourceRange& subresources);

    /// @brief Makes everything that has contents accessible, and images be in their default layout
    static void acquireRelocated(SwvkContext&                             ctx,
                                 dakt::span<const SwvkRelocateBufferInfo> bufferInfos,
                                 dakt::span<const SwvkRelocateImageInfo>  imageInfos);

    static void relocateBuffer(SwvkContext& ctx, const SwvkRelocateBufferInfo& relocation);

    /// @param ctx The context
    /// @param relocation What to copy
    /// @param [out] barriers The barriers after the copy are added here
    static void relocateImage(SwvkContext&                 ctx,
                              const SwvkRelocateImageInfo& relocation,
                              ImageBarriers&               barriers);
};

void SwvkContext::StorageHelpers::clearImage(SwvkContext&                   ctx,
                                             SwvkImage&                     image,
                                             const VkImageSubresourceRange& subresources) {
  constexpr VkImageAspectFlags kDepthStencilAspects =
    VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

  const VkImageLayout ClearLayout = image.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  const dakt::span    Ranges(&subresources, 1U);

  ctx.addImageInitTransition(image,
                             subresources,
                             ClearLayout,
                             VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                             VK_ACCESS_2_TRANSFER_WRITE_BIT);
  ctx.flushImageLayoutTransitions(SwvkCmdBuffer::kInitBuffer);

  if ((subresources.aspectMask & kDepthStencilAspects) != 0U) {
    ctx.m_cmd->cmdClearDepthStencilImage(
      SwvkCmdBuffer::kInitBuffer, image.handle(), ClearLayout, VkClearDepthStencilValue{}, Ranges);
  } else {
    ctx.m_cmd->cmdClearColorImage(
      SwvkCmdBuffer::kInitBuffer, image.handle(), ClearLayout, VkClearColorValue{}, Ranges);
  }

  ctx.accessImage(SwvkCmdBuffer::kInitBuffer,
                  image,
                  subresources,
                  ClearLayout,
                  VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                  VK_ACCESS_2_TRANSFER_WRITE_BIT,
                  SwvkAccessOp());
}

void SwvkContext::StorageHelpers::copyZeros(SwvkContext&                   ctx,
                                            const SwvkImage&               image,
                                            const VkImageSubresourceRange& subresources) {
  const SwvkFormatInfo& format = *image.formatInfo();

  ctx.addImageInitTransition(image,
                             subresources,
                             VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                             VK_ACCESS_2_TRANSFER_WRITE_BIT);
  ctx.flushImageLayoutTransitions(SwvkCmdBuffer::kSdmaBuffer);

  VkImageAspectFlags aspects = format.aspectMask;

  while (aspects != 0U) {
    const VkImageAspectFlags Aspect      = vk::getNextAspect(aspects);
    const VkDeviceSize       ElementSize = format.flags.test(SwvkFormatFlag::kMultiPlane)
                                             ? format.planes[vk::getPlaneIndex(Aspect)].elementSize
                                             : format.elementSize;

    // Allocate enough staging buffer memory to fit one single subresource, then dispatch multiple
    // copies
    const VkExtent3D BlockCount          = util::computeBlockCount(
      aspectExtent(image, subresources.baseMipLevel, Aspect), format.blockSize);
    const VkDeviceSize           DataSize  = util::flattenImageExtent(BlockCount) * ElementSize;
    const SwvkResourceBufferInfo ZeroSlice = ctx.createZeroBuffer(DataSize)->getSliceInfo();

    for (uint32t level = 0U; level < subresources.levelCount; level++) {
      const VkExtent3D Extent = aspectExtent(image, subresources.baseMipLevel + level, Aspect);

      for (uint32t layer = 0U; layer < subresources.layerCount; layer++) {
        auto region = vk::makeStruct<VkBufferImageCopy2>(VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2);
        region.bufferOffset = ZeroSlice.offset;
        region.imageSubresource =
          vk::makeSubresourceLayers(vk::pickSubresource(subresources, level, layer));
        region.imageSubresource.aspectMask = Aspect;
        region.imageExtent                 = Extent;

        auto copyInfo =
          vk::makeStruct<VkCopyBufferToImageInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2);
        copyInfo.srcBuffer      = ZeroSlice.buffer;
        copyInfo.dstImage       = image.handle();
        copyInfo.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        copyInfo.regionCount    = 1U;
        copyInfo.pRegions       = &region;

        ctx.m_cmd->cmdCopyBufferToImage(SwvkCmdBuffer::kSdmaBuffer, copyInfo);
      }
    }
  }

  ctx.accessImageTransfer(image,
                          subresources,
                          VK_IMAGE_LAYOUT_GENERAL,
                          VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                          VK_ACCESS_2_TRANSFER_WRITE_BIT);
}

void SwvkContext::StorageHelpers::acquireRelocated(
  SwvkContext&                             ctx,
  dakt::span<const SwvkRelocateBufferInfo> bufferInfos,
  dakt::span<const SwvkRelocateImageInfo>  imageInfos) {
  SmallVector<SwvkResourceAccess, kEmbeddedRanges> batch;

  // Tracking the images first also keeps their layout transitions in the execution command buffer
  for (const SwvkRelocateBufferInfo& relocation : bufferInfos) {
    const SwvkBufferCreateInfo& info = relocation.buffer->info();
    ctx.m_cmd->track(relocation.buffer, SwvkAccess::kMove);

    batch.emplace_back(*relocation.buffer, 0U, info.size, info.stages, info.access);
  }

  for (const SwvkRelocateImageInfo& relocation : imageInfos) {
    const SwvkImageCreateInfo& info = relocation.image->info();
    ctx.m_cmd->track(relocation.image, SwvkAccess::kMove);

    for (const VkImageSubresourceRange& range : initializedSubresources(*relocation.image, false)) {
      batch.emplace_back(*relocation.image, range, info.layout, info.stages, info.access, false);
    }
  }

  ctx.acquireResources(SwvkCmdBuffer::kExecBuffer, AccessBatch(batch.data(), batch.size()));
}

void SwvkContext::StorageHelpers::relocateBuffer(SwvkContext&                  ctx,
                                                 const SwvkRelocateBufferInfo& relocation) {
  // Has to be read before the buffer gets its new storage
  const SwvkResourceBufferInfo SrcInfo = relocation.buffer->storage()->getBufferInfo();
  const SwvkResourceBufferInfo DstInfo = relocation.storage->getBufferInfo();

  auto region          = vk::makeStruct<VkBufferCopy2>(VK_STRUCTURE_TYPE_BUFFER_COPY_2);
  region.srcOffset     = SrcInfo.offset;
  region.dstOffset     = DstInfo.offset;
  region.size          = relocation.buffer->info().size;

  auto copyInfo        = vk::makeStruct<VkCopyBufferInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2);
  copyInfo.srcBuffer   = SrcInfo.buffer;
  copyInfo.dstBuffer   = DstInfo.buffer;
  copyInfo.regionCount = 1U;
  copyInfo.pRegions    = &region;

  ctx.invalidateBuffer(relocation.buffer, Rc<SwvkResourceAllocation>(relocation.storage));

  // Again, since new storage resets the tracking: later commands must not go before the copy
  ctx.m_cmd->cmdCopyBuffer(SwvkCmdBuffer::kExecBuffer, copyInfo);
  ctx.m_cmd->track(relocation.buffer, SwvkAccess::kMove);
}

void SwvkContext::StorageHelpers::relocateImage(SwvkContext&                 ctx,
                                                const SwvkRelocateImageInfo& relocation,
                                                ImageBarriers&               barriers) {
  SwvkImage&            image          = *relocation.image;
  const SwvkFormatInfo& format         = *image.formatInfo();
  const VkImageLayout   FinalLayout    = relocation.usageInfo.layout != VK_IMAGE_LAYOUT_UNDEFINED
                                           ? relocation.usageInfo.layout
                                           : image.info().layout;

  // All of these change once the image gets its new storage
  const VkImage           SrcImage     = image.handle();
  const VkImage           DstImage     = relocation.storage->getImageInfo().image;
  const VkImageLayout     SrcLayout    = image.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  const VkImageLayout     DstLayout    = image.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  const SubresourceRanges Initialized  = initializedSubresources(image, true);
  const bool              bInitialized = image.isInitialized(image.getAvailableSubresources());

  const bool              bMultiPlane  = format.flags.test(SwvkFormatFlag::kMultiPlane);
  const uint32t           PlaneCount   = bMultiPlane ? vk::getPlaneCount(format.aspectMask) : 1U;

  // One region per mip level, or subresource, and plane
  SmallVector<VkImageCopy2, kEmbeddedRanges> regions;

  for (uint32t plane = 0U; plane < PlaneCount; plane++) {
    const VkImageAspectFlags Aspects = bMultiPlane ? vk::getPlaneAspect(plane) : format.aspectMask;

    for (const VkImageSubresourceRange& range : Initialized) {
      auto region           = vk::makeStruct<VkImageCopy2>(VK_STRUCTURE_TYPE_IMAGE_COPY_2);
      region.dstSubresource = vk::pickSubresourceLayers(range, 0U);
      region.dstSubresource.aspectMask = Aspects;
      region.srcSubresource            = region.dstSubresource;
      region.extent                    = aspectExtent(image, range.baseMipLevel, Aspects);
      regions.push_back(region);

      // Unlike upstream, this includes the stages and accesses that the image is about to get. No
      // other barrier would make them wait for the copy.
      // We could in theory transition the entire image in one go as long as all subresources are
      // initialized, but there is usually no reason to do so
      VkImageMemoryBarrier2 barrier =
        makeStorageBarrier(image, DstImage, vk::makeSubresourceRange(region.dstSubresource));
      barrier.srcStageMask  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
      barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      barrier.dstStageMask  = image.info().stages | relocation.usageInfo.stages;
      barrier.dstAccessMask = image.info().access | relocation.usageInfo.access;
      barrier.oldLayout     = DstLayout;
      barrier.newLayout     = FinalLayout;
      barriers.push_back(barrier);
    }
  }

  auto copyInfo           = vk::makeStruct<VkCopyImageInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2);
  copyInfo.srcImage       = SrcImage;
  copyInfo.srcImageLayout = SrcLayout;
  copyInfo.dstImage       = DstImage;
  copyInfo.dstImageLayout = DstLayout;
  copyInfo.regionCount    = static_cast<uint32t>(regions.size());
  copyInfo.pRegions       = regions.data();

  ctx.invalidateImageWithUsage(relocation.image,
                               Rc<SwvkResourceAllocation>(relocation.storage),
                               relocation.usageInfo,
                               FinalLayout);

  // Subresources without contents have no layout in the new storage either. Upstream believes that
  // they are in the final one, and later commands then use them without a transition.
  if (!bInitialized) {
    image.trackLayout(image.getAvailableSubresources(), VK_IMAGE_LAYOUT_UNDEFINED);

    for (const VkImageSubresourceRange& range : Initialized) {
      image.trackLayout(range, FinalLayout);
    }
  }

  // Upstream records a copy without regions, which is invalid, if nothing is initialized
  if (!regions.empty()) {
    ctx.m_cmd->cmdCopyImage(SwvkCmdBuffer::kExecBuffer, copyInfo);
  }

  ctx.m_cmd->track(relocation.image, SwvkAccess::kMove);
}

void SwvkContext::initBuffer(const Rc<SwvkBuffer>& buffer) {
  constexpr VkDeviceSize kFillAlignment      = 4U;
  constexpr VkDeviceSize kMinCopyAndFillSize = 1U << 20U;

  // If the buffer is suballocated, clear the entire allocated region, which is guaranteed to have a
  // nicely aligned size
  const Rc<SwvkResourceAllocation> Storage   = buffer->storage();
  const SwvkResourceBufferInfo     DstSlice = Storage->flags().test(SwvkAllocationFlag::kOwnsBuffer)
                                                ? buffer->getSliceInfo()
                                                : Storage->getBufferInfo();

  // Buffer size may be misaligned, in which case we have to use a plain buffer copy to fill the
  // last few bytes
  VkDeviceSize copySize                     = DstSlice.size % kFillAlignment;
  VkDeviceSize fillSize                     = DstSlice.size - copySize;

  // If the buffer is small, just dispatch one single copy
  if (copySize != 0U && DstSlice.size < kMinCopyAndFillSize) {
    copySize = DstSlice.size;
    fillSize = 0U;
  }

  if (fillSize != 0U) {
    m_cmd->cmdFillBuffer(
      SwvkCmdBuffer::kSdmaBuffer, DstSlice.buffer, DstSlice.offset, fillSize, 0U);
  }

  if (copySize != 0U) {
    const SwvkResourceBufferInfo SrcSlice = createZeroBuffer(copySize)->getSliceInfo();

    auto region          = vk::makeStruct<VkBufferCopy2>(VK_STRUCTURE_TYPE_BUFFER_COPY_2);
    region.srcOffset     = SrcSlice.offset;
    region.dstOffset     = DstSlice.offset + fillSize;
    region.size          = copySize;

    auto copyInfo        = vk::makeStruct<VkCopyBufferInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2);
    copyInfo.srcBuffer   = SrcSlice.buffer;
    copyInfo.dstBuffer   = DstSlice.buffer;
    copyInfo.regionCount = 1U;
    copyInfo.pRegions    = &region;

    m_cmd->cmdCopyBuffer(SwvkCmdBuffer::kSdmaBuffer, copyInfo);
  }

  accessBufferTransfer(*buffer, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

  m_cmd->track(buffer, SwvkAccess::kWrite);
}

void SwvkContext::initImage(const Rc<SwvkImage>& image, VkImageLayout initialLayout) {
  const VkImageSubresourceRange Subresources = image->getAvailableSubresources();

  if (initialLayout == VK_IMAGE_LAYOUT_PREINITIALIZED) {
    accessImage(SwvkCmdBuffer::kInitBarriers,
                *image,
                Subresources,
                initialLayout,
                VK_PIPELINE_STAGE_2_NONE,
                VK_ACCESS_2_NONE,
                SwvkAccessOp());

    m_cmd->track(image, SwvkAccess::kNone);
  } else {
    const SwvkResourceBufferInfo BufferInfo = image->storage()->getBufferInfo();

    const bool bHasBlocks = image->formatInfo()->flags.any(SwvkFormatFlag::kBlockCompressed,
                                                           SwvkFormatFlag::kMultiPlane);

    if (!bHasBlocks && canClearImage(*m_device, *image)) {
      StorageHelpers::clearImage(*this, *image, Subresources);
    } else if (bHasBlocks && BufferInfo.buffer != VK_NULL_HANDLE) {
      // If the image allocation has a buffer, use that to clear the backing storage to zero. There
      // is no strict guarantee that the image contents read zero, but in practice this should be
      // good enough and avoids having to create a very large zero buffer in some cases.
      m_cmd->cmdFillBuffer(
        SwvkCmdBuffer::kSdmaBuffer, BufferInfo.buffer, BufferInfo.offset, BufferInfo.size, 0U);

      accessMemory(SwvkCmdBuffer::kSdmaBuffer,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                   VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                   VK_ACCESS_2_NONE);

      accessImage(SwvkCmdBuffer::kInitBarriers,
                  *image,
                  Subresources,
                  VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                  VK_ACCESS_2_NONE,
                  SwvkAccessOp());
    } else {
      StorageHelpers::copyZeros(*this, *image, Subresources);
    }

    m_cmd->track(image, SwvkAccess::kWrite);
  }

  // The image will be in its default layout after this
  image->trackLayout(Subresources, image->info().layout);
}

void SwvkContext::invalidateImageWithUsage(const Rc<SwvkImage>&         image,
                                           Rc<SwvkResourceAllocation>&& slice,
                                           const SwvkImageUsageInfo&    usageInfo,
                                           VkImageLayout                layout) {
  // Changes with the storage
  const SwvkImageCreateInfo&    info         = image->info();
  const VkImageSubresourceRange Subresources = image->getAvailableSubresources();

  // Invalidate active image descriptors
  if ((info.usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT)) != 0U) {
    m_descriptor_state.dirtyViews(image->getShaderStages());
  }

  // Ensure that the image is in its default layout before invalidation. Usage does not matter for
  // the search, since only images with the right one can be attachments.
  if (isBoundAsRenderTarget(*image, Subresources)) {
    m_flags.set(SwvkContextFlag::kGpDirtyRenderTargets);

    endRenderPass(true);
    flushDeferredClear(*image, Subresources);
  }

  // If there are any pending accesses that may involve layout transitions, ensure that they are
  // done
  if (resourceHasAccess(*image, Subresources, SwvkAccess::kWrite, SwvkAccessOp())) {
    endRenderPass(true);
    flushBarriers();
  }

  // Ensure that the image is in its default layout. No need to explicitly track it here though
  // since we track the storage object instead.
  if (image->queryLayout(Subresources) != info.layout) {
    endRenderPass(true);

    transitionImageLayout(SwvkCmdBuffer::kExecBuffer,
                          *image,
                          Subresources,
                          info.stages,
                          info.access,
                          info.layout,
                          info.stages,
                          info.access,
                          false);
    flushImageLayoutTransitions(SwvkCmdBuffer::kExecBuffer);
  }

  // Actually replace backing storage and make sure to keep the old one alive
  m_cmd->track(image->assignStorageWithUsage(dakt::move(slice), usageInfo));

  if (usageInfo.stableGpuAddress != VK_FALSE) {
    m_common->memoryManager().lockResourceGpuAddress(image->storage());
  }

  // If the image is new and uninitialized, submit a layout transition
  image->trackLayout(Subresources, layout);

  if (layout != info.layout) {
    if (layout == VK_IMAGE_LAYOUT_UNDEFINED || layout == VK_IMAGE_LAYOUT_PREINITIALIZED) {
      transitionImageLayout(SwvkCmdBuffer::kInitBuffer,
                            *image,
                            Subresources,
                            info.stages,
                            info.access,
                            info.layout,
                            info.stages,
                            info.access,
                            layout == VK_IMAGE_LAYOUT_UNDEFINED);
      flushImageLayoutTransitions(SwvkCmdBuffer::kInitBarriers);

      m_cmd->track(image, SwvkAccess::kRead);
    } else {
      // Track non-default layout as necessary
      m_non_default_layout_images.emplace_back(image);
    }
  }

  image->resetTracking();
}

auto SwvkContext::ensureImageCompatibility(const Rc<SwvkImage>&      image,
                                           const SwvkImageUsageInfo& usageInfo) -> bool {
  const SwvkImageCreateInfo& info = image->info();

  // Check whether image usage, flags and view formats are supported. If any of these are false, we
  // need to create a new image.
  const bool bUsageSupported      = supportsUsage(*image, usageInfo);

  // If everything matches already, no need to do anything. Only ensure that the stable address bit
  // is respected if set for the first time.
  if (bUsageSupported && supportsAccess(*image, usageInfo)) {
    const bool bNewColorSpace = usageInfo.colorSpace
                                != VK_COLOR_SPACE_MAX_ENUM_KHR
                                && usageInfo.colorSpace
                                != info.colorSpace;

    if (bNewColorSpace || (usageInfo.stableGpuAddress != VK_FALSE && image->canRelocate())) {
      image->assignStorageWithUsage(image->storage(), usageInfo);
      m_common->memoryManager().lockResourceGpuAddress(image->storage());
    }

    return true;
  }

  // Ensure the image is accessible and in its default layout. If only stages, accesses or the
  // layout are missing, this is the barrier for them. If used in internal passes, this function
  // must be called *before* emitting dirty checks there.
  //
  // Upstream leaves the new stages and accesses out of the barrier, so that nothing makes them wait
  // for earlier writes.
  endRenderPass(true);

  SwvkResourceAccess access(
    *image, image->getAvailableSubresources(), info.layout, info.stages, info.access, false);

  if (bUsageSupported) {
    access.stages |= usageInfo.stages;
    access.access |= usageInfo.access;

    if (usageInfo.layout != VK_IMAGE_LAYOUT_UNDEFINED) {
      access.imageLayout = usageInfo.layout;
    }
  }

  acquireResources(SwvkCmdBuffer::kExecBuffer, AccessBatch(&access, 1U));

  if (bUsageSupported) {
    image->assignStorageWithUsage(image->storage(), usageInfo);

    if (usageInfo.stableGpuAddress != VK_FALSE) {
      m_common->memoryManager().lockResourceGpuAddress(image->storage());
    }

    return true;
  }

  // Some images have to stay in their place, we can't do much in that case
  if (!image->canRelocate()) {
    return false;
  }

  // Enable mutable format bit as necessary. We do not require setting this explicitly so that the
  // caller does not have to check image formats every time.
  SwvkImageUsageInfo usage = usageInfo;

  if (dakt::ranges::any_of(usageInfo.viewFormats,
                           [&info](VkFormat format) -> bool { return format != info.format; })) {
    usage.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  }

  // Ensure that the image can support the requested usage
  const VkFormatFeatureFlags2 Required = requiredFeatures(usageInfo.usage);

  const auto                  Features = [this, &info](VkFormat format) -> VkFormatFeatureFlags2 {
    const SwvkFormatFeatures Supported = m_device->getFormatFeatures(format);
    return info.tiling == VK_IMAGE_TILING_OPTIMAL ? Supported.optimal : Supported.linear;
  };

  VkFormatFeatureFlags2 supported = Features(info.format);

  if ((supported & Required) != Required) {
    // Check if any of the view formats support the required features
    for (const VkFormat Format : info.viewFormats) {
      supported |= Features(Format);
    }

    for (const VkFormat Format : usageInfo.viewFormats) {
      supported |= Features(Format);
    }

    if ((supported & Required) != Required) {
      return false;
    }

    // We're good, just need to enable extended usage
    usage.flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
  }

  // Allocate new backing storage and relocate the image
  const SwvkRelocateImageInfo Relocation = {
   .image     = image,
   .storage   = image->allocateStorageWithUsage(usage, SwvkAllocationModes()),
   .usageInfo = usage,
  };

  // Upstream dereferences null if there is no memory left
  if (Relocation.storage == nullptr) {
    return false;
  }

  relocateResources({}, dakt::span(&Relocation, 1U));
  return true;
}

auto SwvkContext::ensureImageViewCompatibility(const Rc<SwvkImageView>& view,
                                               VkImageUsageFlagBits usage) -> Rc<SwvkImageView> {
  // Return existing view if it is already compatible with the image
  const Rc<SwvkImage> Image(view->image());
  SwvkImageViewKey    viewInfo          = view->info();

  const bool          bFormatCompatible = Image->isViewCompatible(viewInfo.format);
  const bool          bUsageCompatible  = (Image->info().usage & usage) != 0U;

  if (bFormatCompatible && bUsageCompatible) {
    if ((viewInfo.usage & usage) != 0U) {
      return view;
    }
  } else {
    // Actually need to relocate the image
    SwvkImageUsageInfo usageInfo;
    usageInfo.usage = usage;

    if (!bFormatCompatible) {
      usageInfo.flags       = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
      usageInfo.viewFormats = dakt::span(&viewInfo.format, 1U);
    }

    if (!ensureImageCompatibility(Image, usageInfo)) {
      return nullptr;
    }
  }

  // Just create a new view with the correct usage flag. Its layout depends on the usage; upstream
  // keeps that of the old view, in which a sampled image cannot be rendered to.
  viewInfo.usage  = usage;
  viewInfo.layout = VK_IMAGE_LAYOUT_UNDEFINED;
  return Image->createView(viewInfo);
}

void SwvkContext::relocateResources(dakt::span<const SwvkRelocateBufferInfo> bufferInfos,
                                    dakt::span<const SwvkRelocateImageInfo>  imageInfos) {
  if (bufferInfos.empty() && imageInfos.empty()) {
    return;
  }

  // Ensure that all images are in their default layout and are safely accessible, but ignore any
  // uninitialized subresources
  StorageHelpers::acquireRelocated(*this, bufferInfos, imageInfos);

  // Use low-level barriers while processing actual copies
  ImageBarriers imageBarriers;

  auto          before = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  before.dstStageMask  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  before.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;

  auto after           = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  after.srcStageMask   = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  after.srcAccessMask  = VK_ACCESS_2_TRANSFER_WRITE_BIT;

  for (const SwvkRelocateBufferInfo& relocation : bufferInfos) {
    const SwvkBufferCreateInfo& info  = relocation.buffer->info();
    before.srcStageMask              |= info.stages;
    before.srcAccessMask             |= info.access;
    after.dstStageMask               |= info.stages;
    after.dstAccessMask              |= info.access;
  }

  for (const SwvkRelocateImageInfo& relocation : imageInfos) {
    addCopyBarriers(imageBarriers, relocation);
  }

  // Submit all pending barriers in one go
  recordBarriers(*m_cmd, before, imageBarriers, before.srcStageMask != 0U);
  imageBarriers.clear();

  // Copy and invalidate all resources
  for (const SwvkRelocateBufferInfo& relocation : bufferInfos) {
    StorageHelpers::relocateBuffer(*this, relocation);
  }

  for (const SwvkRelocateImageInfo& relocation : imageInfos) {
    StorageHelpers::relocateImage(*this, relocation, imageBarriers);
  }

  recordBarriers(*m_cmd, after, imageBarriers, after.dstStageMask != 0U);
}

void SwvkContext::relocateQueuedResources() {
  constexpr uint32t kLabelColor                                            = 0xC0A2F0U;

  // Limit the number and size of resources to process per submission to something reasonable. We
  // don't know if we are transferring over PCIe.
  constexpr uint32t                       kMaxRelocationsPerSubmission     = 128U;
  constexpr VkDeviceSize                  kMaxRelocatedMemoryPerSubmission = 16U << 20U;

  const dakt::vector<SwvkRelocationEntry> Entries = m_common->memoryManager().pollRelocationList(
    kMaxRelocationsPerSubmission, kMaxRelocatedMemoryPerSubmission);

  if (Entries.empty()) {
    return;
  }

  dakt::vector<SwvkRelocateBufferInfo> bufferInfos;
  dakt::vector<SwvkRelocateImageInfo>  imageInfos;

  // Iterate over resource list and try to create and assign new allocations for them based on the
  // mode selected by the allocator. Failures here are not fatal, but may lead to weird behaviour
  // down the line - ignore for now.
  for (const SwvkRelocationEntry& entry : Entries) {
    Rc<SwvkResourceAllocation> storage = entry.resource->relocateStorage(entry.mode);

    if (storage == nullptr) {
      entry.resource->revertResidency();
      continue;
    }

    if (auto* pImage = dynamic_cast<SwvkImage*>(entry.resource.ptr()); pImage != nullptr) {
      imageInfos.push_back(
        {.image = Rc<SwvkImage>(pImage), .storage = dakt::move(storage), .usageInfo = {}});
    } else if (auto* pBuffer = dynamic_cast<SwvkBuffer*>(entry.resource.ptr());
               pBuffer != nullptr) {
      bufferInfos.push_back({.buffer = Rc<SwvkBuffer>(pBuffer), .storage = dakt::move(storage)});
    }
  }

  if (bufferInfos.empty() && imageInfos.empty()) {
    return;
  }

  // If there are any resources to relocate, we have to stall the transfer queue so that subsequent
  // resource uploads do not overlap with resource copies on the graphics timeline
  const bool bLabel = m_features.test(SwvkContextFeature::kDebugUtils);

  if (bLabel) [[unlikely]] {
    m_cmd->cmdBeginDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer,
                                   vk::makeLabel(kLabelColor, "Memory defrag"));
  }

  relocateResources(bufferInfos, imageInfos);

  // Uploads rely on the resource not being in use and have no barrier of their own. The semaphore
  // that the transfer queue waits for makes the copies visible to them.
  m_cmd->setSubmissionBarrier();

  if (bLabel) [[unlikely]] {
    m_cmd->cmdEndDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer);
  }
}

auto SwvkContext::createZeroBuffer(VkDeviceSize size) -> Rc<SwvkBuffer> {
  constexpr VkDeviceSize kGranularity = 1U << 20U;

  if (m_zero_buffer != nullptr && m_zero_buffer->info().size >= size) {
    m_cmd->track(m_zero_buffer, SwvkAccess::kRead);
    return m_zero_buffer;
  }

  m_zero_buffer = m_device->createBuffer(
    {
     .size      = align(size, kGranularity),
     .usage     = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
     .stages    = VK_PIPELINE_STAGE_TRANSFER_BIT,
     .access    = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
     .debugName = "Zero buffer",
    },
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  const SwvkResourceBufferInfo Slice = m_zero_buffer->getSliceInfo();

  // FillBuffer is allowed even on transfer queues. Execute it on the barrier command buffer to
  // ensure that subsequent transfer commands can see it.
  m_cmd->cmdFillBuffer(SwvkCmdBuffer::kSdmaBarriers, Slice.buffer, Slice.offset, Slice.size, 0U);

  accessMemory(SwvkCmdBuffer::kSdmaBarriers,
               VK_PIPELINE_STAGE_2_TRANSFER_BIT,
               VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_2_TRANSFER_BIT,
               VK_ACCESS_2_TRANSFER_READ_BIT);

  if (m_device->hasDedicatedTransferQueue()) {
    accessMemory(SwvkCmdBuffer::kInitBarriers,
                 VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                 VK_ACCESS_2_NONE,
                 VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                 VK_ACCESS_2_TRANSFER_READ_BIT);
  }

  m_cmd->track(m_zero_buffer, SwvkAccess::kWrite);
  return m_zero_buffer;
}

DAKTLIB_END_NAMESPACE_SWVK
