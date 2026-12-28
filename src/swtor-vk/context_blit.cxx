/// @file context_blit.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Blits of the context, and the generation of mip maps
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <string>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/allocator.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_helpers.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_blit.hxx>
#include <swtor-vk/meta_mipgen.hxx>
#include <swtor-vk/objects.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

using BlitOffsets = dakt::array<VkOffset3D, 2U>;

/// @returns The features of a format for the tiling of an image
[[nodiscard]] auto getImageFeatures(const SwvkDevice& device,
                                    const SwvkImage&  image,
                                    VkFormat          format) -> VkFormatFeatureFlags2 {
  const SwvkFormatFeatures Features = device.getFormatFeatures(format);
  return image.info().tiling == VK_IMAGE_TILING_OPTIMAL ? Features.optimal : Features.linear;
}

/// @returns Offset of the corner of a mip level that is opposite to the origin
[[nodiscard]] constexpr auto endOffset(VkExtent3D extent) noexcept -> VkOffset3D {
  return {
   .x = static_cast<int32t>(extent.width),
   .y = static_cast<int32t>(extent.height),
   .z = static_cast<int32t>(extent.depth),
  };
}

/// @returns Whether two regions have the same size, no matter how they are mirrored
[[nodiscard]] auto isSameExtent(dakt::span<const VkOffset3D, 2U> a,
                                dakt::span<const VkOffset3D, 2U> b) noexcept -> bool {
  return dakt::abs(a[1].x - a[0].x)
         == dakt::abs(b[1].x - b[0].x)
         && dakt::abs(a[1].y - a[0].y)
         == dakt::abs(b[1].y - b[0].y)
         && dakt::abs(a[1].z - a[0].z)
         == dakt::abs(b[1].z - b[0].z);
}

/// @brief Sorts out offsets so that the first one of the destination is its top-left corner
void normalizeOffsets(BlitOffsets& dst, BlitOffsets& src) noexcept {
  if (dst[0].x > dst[1].x) {
    dakt::swap(dst[0].x, dst[1].x);
    dakt::swap(src[0].x, src[1].x);
  }

  if (dst[0].y > dst[1].y) {
    dakt::swap(dst[0].y, dst[1].y);
    dakt::swap(src[0].y, src[1].y);
  }

  if (dst[0].z > dst[1].z) {
    dakt::swap(dst[0].z, dst[1].z);
    dakt::swap(src[0].z, src[1].z);
  }
}

[[nodiscard]] auto sampledImageDescriptor(SwvkImageView& view) -> SwvkDescriptorWrite {
  SwvkDescriptorWrite result;
  result.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  result.descriptor     = view.getDescriptor();
  return result;
}

} // namespace

struct SwvkContext::BlitHelpers {
    /// @brief Begins rendering to a part of a view, which will be overwritten
    ///
    /// Upstream binds depth images as color attachments, which is invalid: their views and the
    /// pipelines are made for a depth attachment. Stencil cannot be blitted. The pipeline has to
    /// know about it, and writes 0.
    static void
    beginRendering(const SwvkContext& context, SwvkImageView& view, const VkRect2D& area) {
      SharedHelpers::beginRendering(
        context, view, area, view.info().layerCount, makeViewAttachments(view));
    }

    static void beginMipGenLabel(const SwvkContext& context, const SwvkImageView& view) {
      constexpr uint32t kLabelColor = 0xE6DCF0U;

      SharedHelpers::beginLabel(context, kLabelColor, "Mip gen", {view.image()->info().debugName});
    }

    /// @returns The access of a blit to its destination
    [[nodiscard]] static auto makeTargetAccess(SwvkImageView& view) -> SwvkResourceAccess {
      if ((view.info().aspects & kDepthStencilAspects) != 0U) {
        return {view,
                kDepthStages,
                VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                  | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                false};
      }

      return {view,
              VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
              false};
    }

    /// @returns The access of a blit to its source
    ///
    /// All aspects have to change their layout, also those that the view leaves out.
    [[nodiscard]] static auto makeSourceAccess(SwvkImageView& view) -> SwvkResourceAccess {
      VkImageSubresourceRange subresources = view.imageSubresources();
      subresources.aspectMask              = view.image()->formatInfo()->aspectMask;

      return {*view.image(),
              subresources,
              view.getLayout(),
              VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
              VK_ACCESS_2_SHADER_READ_BIT,
              false};
    }

    /// @returns A view that shaders can read, which takes a single aspect
    [[nodiscard]] static auto selectSampledAspect(const Rc<SwvkImageView>& view)
      -> Rc<SwvkImageView> {
      if (view->info().aspects != kDepthStencilAspects) {
        return view;
      }

      SwvkImageViewKey key = view->info();
      key.aspects          = VK_IMAGE_ASPECT_DEPTH_BIT;
      return view->image()->createView(key);
    }

    /// @brief Draws all layers
    /// @param context The context
    /// @param meta The pipeline
    /// @param args Shader arguments. The layer index is changed.
    /// @param srcView The view to read
    static void drawLayers(const SwvkContext&  context,
                           const SwvkMetaBlit& meta,
                           SwvkMetaBlit::Args& args,
                           SwvkImageView&      srcView) {
      SwvkCommandList&          cmd        = *context.m_cmd;
      const SwvkDescriptorWrite Descriptor = sampledImageDescriptor(srcView);

      cmd.cmdBindPipeline(
        SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, meta.pipeline);
      cmd.bindResources(SwvkCmdBuffer::kExecBuffer, meta.layout, dakt::span(&Descriptor, 1U), {});

      // 3D blits are instanced, layered blits need multiple draws
      const uint32t InstanceCount =
        srcView.info().viewType == VK_IMAGE_VIEW_TYPE_3D ? args.layerCount : 1U;

      for (; args.layerIndex < args.layerCount; args.layerIndex += InstanceCount) {
        cmd.bindResources(
          SwvkCmdBuffer::kExecBuffer, meta.layout, {}, dakt::as_bytes(dakt::span(&args, 1U)));
        cmd.cmdDraw(3U, InstanceCount, 0U, 0U);
      }
    }

    /// @returns Whether blits between the formats of both views need no shader
    [[nodiscard]] static auto canBlitHw(const SwvkContext&   context,
                                        const SwvkImageView& dstView,
                                        const SwvkImageView& srcView) -> bool {
      const SwvkImage&         dstImage = *dstView.image();
      const SwvkImage&         srcImage = *srcView.image();

      const VkComponentMapping Mapping  = util::resolveSrcComponentMapping(
        dstView.info().unpackSwizzle(), srcView.info().unpackSwizzle());

      // Use render pass path if we need format reinterpretation or if any of the images are
      // multisampled, which HW blit does not support.
      if (dstImage.info().sampleCount
          != VK_SAMPLE_COUNT_1_BIT
          || srcImage.info().sampleCount
          != VK_SAMPLE_COUNT_1_BIT
          || dstImage.info().format
          != dstView.info().format
          || srcImage.info().format
          != srcView.info().format
          || !util::isIdentityMapping(Mapping)) {
        return false;
      }

      // Otherwise, verify that the vkCmdBlit path is supported for the given formats
      const SwvkDevice& device = *context.m_device;

      return (getImageFeatures(device, dstImage, dstView.info().format)
              & VK_FORMAT_FEATURE_2_BLIT_DST_BIT)
             != 0U
             && (getImageFeatures(device, srcImage, srcView.info().format)
                 & VK_FORMAT_FEATURE_2_BLIT_SRC_BIT)
             != 0U;
    }

    /// @returns Whether the compute shader can generate mip maps for a view
    ///
    /// Its main advantage is that it does not require any internal synchronization as long as only
    /// a single pass is required to process all mips in the view.
    [[nodiscard]] static auto
    canGenerateCs(SwvkContext& context, const SwvkImageView& view, VkFilter filter) -> bool {
      const Rc<SwvkImage> Image(view.image());

      if (filter
          != VK_FILTER_LINEAR
          || Image->info().type
          != VK_IMAGE_TYPE_2D
          || Image->info().sampleCount
          != VK_SAMPLE_COUNT_1_BIT
          || !context.m_common->metaMipGen().checkFormatSupport(view.info().format)) {
        return false;
      }

      SwvkImageUsageInfo usage;
      usage.usage = VK_IMAGE_USAGE_STORAGE_BIT;
      return context.ensureImageCompatibility(Image, usage);
    }

    /// @returns Whether plain blits can generate mip maps for a view
    ///
    /// Beneficial on hardware that has dedicated 2D engines. The view format has to match the image
    /// format exactly.
    [[nodiscard]] static auto canGenerateHw(const SwvkContext& context, const SwvkImageView& view)
      -> bool {
      constexpr VkFormatFeatureFlags2 kRequired =
        VK_FORMAT_FEATURE_2_BLIT_DST_BIT | VK_FORMAT_FEATURE_2_BLIT_SRC_BIT;

      const SwvkImage& image  = *view.image();
      const VkFormat   Format = view.info().format;

      return Format
             == image.info().format
             && image.info().sampleCount
             == VK_SAMPLE_COUNT_1_BIT
             && (getImageFeatures(*context.m_device, image, Format) & kRequired)
             == kRequired;
    }

    /// Number of descriptors of the compute shader. The first is for the source level.
    static constexpr uint32t kMipGenDescriptorCount = (SwvkMetaMipGenObjects::kMipCount * 2U) + 1U;

    /// @brief Runs one pass of the compute shader
    /// @param context The context
    /// @param pipeline The pipeline, which has to be bound
    /// @param views Views of all levels
    /// @param basePass Index of the first pair of views to use
    /// @param args Shader arguments, including the number of levels to generate
    /// @param groupCount Number of workgroups
    static void dispatchMipGen(SwvkContext&                       context,
                               const SwvkMetaMipGenPipeline&      pipeline,
                               const SwvkMetaMipGenViews&         views,
                               uint32t                            basePass,
                               const SwvkMetaMipGenPushConstants& args,
                               VkExtent3D                         groupCount) {
      SmallVector<SwvkResourceAccess, kMipGenDescriptorCount> batch;

      // Bind views only for this pass, set null descriptors for unused mips.
      dakt::array<SwvkDescriptorWrite, kMipGenDescriptorCount> descriptors;

      const Rc<SwvkImageView>&                                 srcView = views.getSrcView(basePass);
      descriptors[0] = sampledImageDescriptor(*srcView);
      batch.emplace_back(
        *srcView, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, false);

      for (uint32t i = 1U; i < kMipGenDescriptorCount; i++) {
        descriptors[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;

        if (i <= args.mipCount) {
          const Rc<SwvkImageView>& dstView = views.getDstView(basePass + i - 1U);
          descriptors[i].descriptor        = dstView->getDescriptor();

          // Don't actually bother discarding mips here, there's *probably* no good reason to
          // introduce an extra sync point just for that.
          batch.emplace_back(*dstView,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_SHADER_READ_BIT,
                             false);
        }
      }

      context.m_cmd->bindResources(SwvkCmdBuffer::kExecBuffer,
                                   pipeline.layout,
                                   descriptors,
                                   dakt::as_bytes(dakt::span(&args, 1U)));

      context.syncResources(SwvkCmdBuffer::kExecBuffer, AccessBatch(batch.data(), batch.size()));

      context.m_cmd->cmdDispatch(
        SwvkCmdBuffer::kExecBuffer, groupCount.width, groupCount.height, groupCount.depth);
    }
};

void SwvkContext::blitImageView(const Rc<SwvkImageView>&         dstView,
                                dakt::span<const VkOffset3D, 2U> dstOffsets,
                                const Rc<SwvkImageView>&         srcView,
                                dakt::span<const VkOffset3D, 2U> srcOffsets,
                                VkFilter                         filter) {
  endRenderPass(true);

  if (BlitHelpers::canBlitHw(*this, *dstView, *srcView)) {
    blitImageHw(dstView, dstOffsets, srcView, srcOffsets, filter);
  } else {
    blitImageFb(dstView, dstOffsets, srcView, srcOffsets, filter);
  }
}

void SwvkContext::generateMipmaps(const Rc<SwvkImageView>& imageView, VkFilter filter) {
  if (imageView->info().mipCount <= 1U) {
    return;
  }

  endRenderPass(true);

  // This may give the image new storage
  if (BlitHelpers::canGenerateCs(*this, *imageView, filter)) {
    generateMipmapsCs(imageView);
    return;
  }

  BlitHelpers::beginMipGenLabel(*this, *imageView);

  if (BlitHelpers::canGenerateHw(*this, *imageView)) {
    generateMipmapsHw(imageView, filter);
  } else {
    generateMipmapsFb(imageView, filter);
  }

  SharedHelpers::endLabel(*this);
}

void SwvkContext::blitImageFb(Rc<SwvkImageView>                dstView,
                              dakt::span<const VkOffset3D, 2U> dstOffsets,
                              Rc<SwvkImageView>                srcView,
                              dakt::span<const VkOffset3D, 2U> srcOffsets,
                              VkFilter                         filter) {
  unbindGraphicsPipeline();

  const bool bDepthStencil = (dstView->info().aspects & kDepthStencilAspects) != 0U;

  // Slices of volumes are layers of the view. Upstream leaves the flag for that to the caller.
  if (const Rc<SwvkImage> Image(dstView->image()); Image->info().type == VK_IMAGE_TYPE_3D) {
    SwvkImageUsageInfo usageInfo;
    usageInfo.flags = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;

    if (!ensureImageCompatibility(Image, usageInfo)) {
      Logger::error("SwvkContext: blitImageFb: Resources not supported");
      return;
    }
  }

  dstView = ensureImageViewCompatibility(dstView,
                                         bDepthStencil ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                                       : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  srcView = ensureImageViewCompatibility(srcView, VK_IMAGE_USAGE_SAMPLED_BIT);

  if (dstView == nullptr || srcView == nullptr) {
    Logger::error("SwvkContext: blitImageFb: Resources not supported");
    return;
  }

  srcView = BlitHelpers::selectSampledAspect(srcView);

  SharedHelpers::beginLabel(
    *this,
    kMetaOpLabelColor,
    "Blit",
    {dstView->image()->info().debugName, srcView->image()->info().debugName});

  const dakt::array Batch = {
   BlitHelpers::makeTargetAccess(*dstView),
   BlitHelpers::makeSourceAccess(*srcView),
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

  // Sort out image offsets so that the first one points to the top-left corner of the target area
  BlitOffsets dst = {dstOffsets[0], dstOffsets[1]};
  BlitOffsets src = {srcOffsets[0], srcOffsets[1]};
  normalizeOffsets(dst, src);

  // Determine resolve mode for when the source is multisampled. If there is no stretching going on,
  // do a regular resolve.
  SwvkMetaBlit::Key key;
  key.srcViewType = srcView->info().viewType;
  key.dstFormat   = dstView->info().format;
  key.dstSamples  = dstView->image()->info().sampleCount;
  key.srcSamples  = srcView->image()->info().sampleCount;
  key.resolveMode = filter == VK_FILTER_NEAREST ? SwvkMetaBlitResolveMode::kFilterNearest
                                                : SwvkMetaBlitResolveMode::kFilterLinear;

  if (key.srcSamples != VK_SAMPLE_COUNT_1_BIT && isSameExtent(dstOffsets, srcOffsets)) {
    key.resolveMode = SwvkMetaBlitResolveMode::kResolveAverage;
  }

  const SwvkMetaBlit Meta = m_common->metaBlit().getPipeline(key);

  const VkRect2D     Area = {
   .offset = {                                      .x = dst[0].x,.y = dst[0].y                                                   },
   .extent = {.width  = static_cast<uint32t>(dst[1].x - dst[0].x),
              .height = static_cast<uint32t>(dst[1].y - dst[0].y)},
  };

  BlitHelpers::beginRendering(*this, *dstView, Area);

  Rc<SwvkSampler> sampler = createBlitSampler(filter);

  // Compute shader parameters for the operation
  SwvkMetaBlit::Args args;
  args.srcCoord0  = src[0];
  args.srcCoord1  = src[1];
  args.sampler    = sampler->getDescriptor().samplerIndex;
  args.layerCount = dstView->info().layerCount;

  BlitHelpers::drawLayers(*this, Meta, args, *srcView);

  m_cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

  SharedHelpers::endLabel(*this);

  m_cmd->track(dakt::move(sampler));
}

void SwvkContext::blitImageHw(const Rc<SwvkImageView>&         dstView,
                              dakt::span<const VkOffset3D, 2U> dstOffsets,
                              const Rc<SwvkImageView>&         srcView,
                              dakt::span<const VkOffset3D, 2U> srcOffsets,
                              VkFilter                         filter) {
  SwvkImage& dstImage           = *dstView->image();
  SwvkImage& srcImage           = *srcView->image();

  // Prepare the two images for transfer ops if necessary
  const VkImageLayout DstLayout = dstImage.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  const VkImageLayout SrcLayout = srcImage.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

  const dakt::array   Batch     = {
   SwvkResourceAccess(dstImage,
                      dstView->imageSubresources(),
                      DstLayout,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT,
                      false),
   SwvkResourceAccess(srcImage,
                      srcView->imageSubresources(),
                      SrcLayout,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_READ_BIT,
                      false),
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

  // Perform the blit operation
  auto region           = vk::makeStruct<VkImageBlit2>(VK_STRUCTURE_TYPE_IMAGE_BLIT_2);
  region.srcSubresource = vk::pickSubresourceLayers(srcView->imageSubresources(), 0U);
  region.dstSubresource = vk::pickSubresourceLayers(dstView->imageSubresources(), 0U);
  dakt::ranges::copy(srcOffsets, dakt::span(region.srcOffsets).begin());
  dakt::ranges::copy(dstOffsets, dakt::span(region.dstOffsets).begin());

  auto blitInfo           = vk::makeStruct<VkBlitImageInfo2>(VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2);
  blitInfo.srcImage       = srcImage.handle();
  blitInfo.srcImageLayout = SrcLayout;
  blitInfo.dstImage       = dstImage.handle();
  blitInfo.dstImageLayout = DstLayout;
  blitInfo.regionCount    = 1U;
  blitInfo.pRegions       = &region;
  blitInfo.filter         = filter;

  m_cmd->cmdBlitImage(blitInfo);
}

void SwvkContext::generateMipmapsHw(const Rc<SwvkImageView>& imageView, VkFilter filter) {
  SwvkImage&                    image           = *imageView->image();
  const VkImageSubresourceRange Subresources    = imageView->imageSubresources();

  VkImageSubresourceRange       srcSubresource  = Subresources;
  srcSubresource.levelCount                     = 1U;

  VkImageSubresourceRange dstSubresource        = Subresources;
  dstSubresource.baseMipLevel                  += 1U;
  dstSubresource.levelCount                    -= 1U;

  const VkImageLayout SrcLayout = image.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  const VkImageLayout DstLayout = image.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

  for (uint32t i = 0U; i < Subresources.levelCount - 1U; i++) {
    // Transition and discard all levels that will be written in the first iteration, then just
    // synchronize access as normal. Requires that the destination mip count is left intact for the
    // first iteration.
    const dakt::array Batch = {
     SwvkResourceAccess(image,
                        srcSubresource,
                        SrcLayout,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                        VK_ACCESS_2_TRANSFER_READ_BIT,
                        false),
     SwvkResourceAccess(image,
                        dstSubresource,
                        DstLayout,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                        VK_ACCESS_2_TRANSFER_WRITE_BIT,
                        i == 0U),
    };
    syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

    dstSubresource.levelCount = 1U;

    auto region               = vk::makeStruct<VkImageBlit2>(VK_STRUCTURE_TYPE_IMAGE_BLIT_2);
    region.srcSubresource     = vk::pickSubresourceLayers(srcSubresource, 0U);
    region.dstSubresource     = vk::pickSubresourceLayers(dstSubresource, 0U);
    region.srcOffsets[1]      = endOffset(image.mipLevelExtent(srcSubresource.baseMipLevel));
    region.dstOffsets[1]      = endOffset(image.mipLevelExtent(dstSubresource.baseMipLevel));

    auto blitInfo           = vk::makeStruct<VkBlitImageInfo2>(VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2);
    blitInfo.srcImage       = image.handle();
    blitInfo.srcImageLayout = SrcLayout;
    blitInfo.dstImage       = image.handle();
    blitInfo.dstImageLayout = DstLayout;
    blitInfo.regionCount    = 1U;
    blitInfo.pRegions       = &region;
    blitInfo.filter         = filter;

    m_cmd->cmdBlitImage(blitInfo);

    srcSubresource.baseMipLevel += 1U;
    dstSubresource.baseMipLevel += 1U;
  }
}

void SwvkContext::generateMipmapsFb(const Rc<SwvkImageView>& imageView, VkFilter filter) {
  unbindGraphicsPipeline();

  // Make sure we can both render to and read from the image
  const VkFormat     ViewFormat = imageView->info().format;

  SwvkImageUsageInfo usageInfo;
  usageInfo.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  usageInfo.viewFormats = dakt::span(&ViewFormat, 1U);

  // Upstream forgets this, and draws to views that do not exist
  if (imageView->image()->info().type == VK_IMAGE_TYPE_3D) {
    usageInfo.flags = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
  }

  if (!ensureImageCompatibility(Rc<SwvkImage>(imageView->image()), usageInfo)) {
    Logger::error(
      str::format("SwvkContext: generateMipmaps: Unsupported operation:\n  view format:  ",
                  ViewFormat,
                  "\n  image format: ",
                  imageView->image()->info().format));
    return;
  }

  // Create image views, etc.
  const SwvkMetaMipGenViews Views(imageView, VK_PIPELINE_BIND_POINT_GRAPHICS);

  Rc<SwvkSampler>           sampler = createBlitSampler(filter);

  // Retrieve a compatible pipeline to use for rendering
  SwvkMetaBlit::Key key;
  key.srcViewType         = Views.getSrcViewType();
  key.dstFormat           = ViewFormat;

  const SwvkMetaBlit Meta = m_common->metaBlit().getPipeline(key);

  for (uint32t i = 0U; i < Views.getPassCount(); i++) {
    const Rc<SwvkImageView>& srcView = Views.getSrcView(i);
    const Rc<SwvkImageView>& dstView = Views.getDstView(i);

    // Width, height and layer count for the current pass
    const VkExtent3D PassExtent      = Views.computePassExtent(i);

    // Emit per-subresource barriers
    const dakt::array Batch          = {
     SwvkResourceAccess(
       *srcView, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, false),
     SwvkResourceAccess(*dstView,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                        true),
    };
    syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

    BlitHelpers::beginRendering(
      *this,
      *dstView,
      {
       .offset = {},
         .extent = {.width = PassExtent.width, .height = PassExtent.height}
    });

    // Set up push constants
    SwvkMetaBlit::Args args;
    args.srcCoord1  = endOffset(srcView->mipLevelExtent(0U));
    args.layerCount = PassExtent.depth;
    args.sampler    = sampler->getDescriptor().samplerIndex;

    BlitHelpers::drawLayers(*this, Meta, args, *srcView);

    m_cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);
  }

  m_cmd->track(dakt::move(sampler));
}

void SwvkContext::generateMipmapsCs(const Rc<SwvkImageView>& imageView) {
  constexpr uint32t kMipCount          = SwvkMetaMipGenObjects::kMipCount;

  // Maximum image dimension that the mip gen shader can handle in one pass. If the image is any
  // larger, we need to emit extra passes.
  constexpr uint32t kMaxSinglePassSize = (2U << (kMipCount * 2U)) - 1U;

  // Create views. These are actually going to be usable even in a two-pass scenario since the src
  // view is *always* sampled rather than storage.
  const SwvkMetaMipGenViews Views(imageView, VK_PIPELINE_BIND_POINT_COMPUTE);

  const uint32t             LayerCount       = imageView->info().layerCount;

  // Check if we need to run two passes. This is only going to be the case if the view's top level
  // is larger than the largest mip would be in an image where we downsample *twice* the per-step
  // mip count, because the shader can read back one mip and process it in the last running
  // workgroup. However, this only works on the actual mip tail of the base image, regardless of
  // which views are accessed, so we also need to make sure that the pre-pass only processes a
  // single batch of mips.
  const VkExtent3D BaseExtent                = imageView->mipLevelExtent(0U);

  const bool       bNeedsPrepass             = dakt::max(BaseExtent.width, BaseExtent.height)
                                               > kMaxSinglePassSize
                                               && Views.getPassCount()
                                               > kMipCount;

  // Allocate scratch memory for per-layer workgroup counters. This may submit the command list, so
  // nothing of this operation is recorded before.
  const VkDeviceSize           CounterSize   = LayerCount * sizeof(uint32t);

  const SwvkResourceBufferInfo CounterMemory = allocateScratchMemory(
    m_device->properties().core.properties.limits.minStorageBufferOffsetAlignment,
    bNeedsPrepass ? 2U * CounterSize : CounterSize);

  BlitHelpers::beginMipGenLabel(*this, *imageView);
  unbindGraphicsPipeline();

  // Linear filtering only with the current implementation
  Rc<SwvkSampler> sampler = createBlitSampler(VK_FILTER_LINEAR);

  // Zero the counters on the out-of-order init command buffer to avoid having to synchronize
  m_cmd->cmdFillBuffer(
    SwvkCmdBuffer::kInitBuffer, CounterMemory.buffer, CounterMemory.offset, CounterMemory.size, 0U);

  auto barrier          = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  barrier.srcStageMask  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  barrier.dstStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
  m_init_barriers.addMemoryBarrier(barrier);

  // Bind pipeline already, no reason to do it twice if we need a pre-pass
  const SwvkMetaMipGenPipeline Pipeline =
    m_common->metaMipGen().getPipeline(imageView->info().format);

  m_cmd->cmdBindPipeline(
    SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, Pipeline.pipeline);

  SwvkMetaMipGenPushConstants args;
  args.atomicCounterVa = CounterMemory.gpuAddress;
  args.samplerIndex    = sampler->getDescriptor().samplerIndex;

  for (uint32t basePass = 0U; basePass < Views.getPassCount(); basePass += args.mipCount) {
    // It is beneficial to run the pre-pass on the maximum mip count here because sampling the
    // top-level mip tends to be the primary bottleneck. We already ensured that all these views are
    // included anyway. If we can, just do a single pass.
    args.mipCount = bNeedsPrepass && basePass == 0U ? kMipCount : Views.getPassCount() - basePass;

    // Dispatch size must always match that of the bottom mip of one pass, even if that mip is not
    // included in the view at all. Upstream uses the size for the first pass twice. The second one
    // then has too many workgroups, and one that has nothing to do may be taken for the last one.
    VkExtent3D groupCount = imageView->mipLevelExtent(basePass + kMipCount);
    groupCount.depth      = LayerCount;

    BlitHelpers::dispatchMipGen(*this, Pipeline, Views, basePass, args, groupCount);

    // Advance some stuff for the next pass
    args.atomicCounterVa += CounterSize;
  }

  m_cmd->track(dakt::move(sampler));

  SharedHelpers::endLabel(*this);
}

auto SwvkContext::createBlitSampler(VkFilter filter) -> Rc<SwvkSampler> {
  SwvkSamplerKey key;
  key.setFilter(filter, filter, VK_SAMPLER_MIPMAP_MODE_NEAREST);
  key.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  return m_device->createSampler(key);
}

auto SwvkContext::allocateScratchMemory(VkDeviceSize alignment, VkDeviceSize size)
  -> SwvkResourceBufferInfo {
  if (m_scratch_buffer == nullptr || m_scratch_buffer->info().size < size) [[unlikely]] {
    // We probably won't need a lot of scratch memory, so keep it small
    SwvkBufferCreateInfo info;
    info.size      = dakt::max(VkDeviceSize{SwvkPageAllocator::kPageSize}, align(size, alignment));
    info.usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                     | VK_BUFFER_USAGE_TRANSFER_DST_BIT
                     | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    info.stages    = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    info.access    = VK_ACCESS_TRANSFER_READ_BIT
                     | VK_ACCESS_TRANSFER_WRITE_BIT
                     | VK_ACCESS_SHADER_READ_BIT
                     | VK_ACCESS_SHADER_WRITE_BIT;
    info.debugName = "Scratch buffer";

    m_scratch_buffer = m_device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    // Upstream keeps the offset into the old buffer
    m_scratch_offset = 0U;
  }

  // Suballocate slice from buffer
  VkDeviceSize offset = align(m_scratch_offset, alignment);

  if (offset + size > m_scratch_buffer->info().size) {
    if (auto storage = m_scratch_buffer->allocateStorage(); storage != nullptr) [[likely]] {
      invalidateBuffer(m_scratch_buffer, dakt::move(storage));
    } else {
      // Upstream passes the null allocation on and crashes. The buffer is large enough, so its
      // current storage can be used from the start again once the GPU is done with it.
      flushCommandList(nullptr, 0U);
      m_device->waitForResource(*m_scratch_buffer, SwvkAccess::kRead);
    }

    offset = 0U;
  }

  m_scratch_offset = offset + align(size, alignment);

  // Unconditionally track for writing to not bother the caller with it.
  m_cmd->track(m_scratch_buffer, SwvkAccess::kWrite);
  return m_scratch_buffer->getSliceInfo(offset, size);
}

DAKTLIB_END_NAMESPACE_SWVK
