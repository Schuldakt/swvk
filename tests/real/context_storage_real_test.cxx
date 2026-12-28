/// @file context_storage_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks how the context initializes and moves resources on the driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <span>
#include <string_view>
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
#include <swtor-vk/format.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/objects.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::context::Access;
using test::context::Bytes;
using test::context::createBuffer;
using test::context::createStaging;
using test::context::kSysmem;
using test::context::kVidmem;
using test::context::readBytes;
using test::context::Recording;
using test::context::Sequence;
using test::real::RealDevice;

constexpr VkDeviceSize kMib = VkDeviceSize{1U} << 20U;

/// @brief Where one aspect of one subresource is in a buffer
struct Part {
    VkImageSubresource subresource = {};
    VkExtent3D         extent      = {};
    usize              offset      = 0U;
    usize              size        = 0U;
};

/// @returns All subresources of an image, one after the other, with depth and stencil apart
auto partsOf(const SwvkImage& image) -> dakt::vector<Part> {
  // A multiple of the size of every texel
  constexpr usize       kAlignment = 16U;

  const SwvkFormatInfo& format     = *image.formatInfo();
  dakt::vector<Part>    result;
  usize                 offset = 0U;

  for (const VkImageAspectFlags Aspect :
       {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT}) {
    if ((format.aspectMask & Aspect) == 0U) {
      continue;
    }

    usize texelSize = format.elementSize;

    if (Aspect == VK_IMAGE_ASPECT_STENCIL_BIT) {
      texelSize = 1U;
    } else if (Aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
      texelSize = image.info().format == VK_FORMAT_D16_UNORM ? 2U : 4U;
    }

    for (uint32t mip = 0U; mip < image.info().mipLevels; mip++) {
      const VkExtent3D Extent = image.mipLevelExtent(mip);
      const usize      Size =
        texelSize * util::flattenImageExtent(util::computeBlockCount(Extent, format.blockSize));

      for (uint32t layer = 0U; layer < image.info().numLayers; layer++) {
        result.push_back({
         .subresource = {.aspectMask = Aspect, .mipLevel = mip, .arrayLayer = layer},
         .extent      = Extent,
         .offset      = offset,
         .size        = Size,
        });
        offset += align(Size, kAlignment);
      }
    }
  }

  return result;
}

auto totalSize(dakt::span<const Part> parts) -> usize {
  return parts.back().offset + parts.back().size;
}

auto makeCopy(const Part& part, const SwvkBuffer& buffer) -> VkBufferImageCopy2 {
  auto region         = vk::makeStruct<VkBufferImageCopy2>(VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2);
  region.bufferOffset = buffer.getSliceInfo().offset + part.offset;
  region.imageSubresource = vk::makeSubresourceLayers(part.subresource);
  region.imageExtent      = part.extent;
  return region;
}

/// @returns The range of a part, with all aspects, since layouts are not separate
auto rangeOf(const SwvkImage& image, const Part& part) -> VkImageSubresourceRange {
  VkImageSubresourceRange range = vk::makeSubresourceRange(part.subresource);
  range.aspectMask              = image.formatInfo()->aspectMask;
  return range;
}

/// @brief Waits for commands that were recorded without the context
void waitForTransfers(const Recording& context) {
  context->emitGraphicsBarrier(
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VK_ACCESS_TRANSFER_WRITE_BIT,
    VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
    VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT);
}

/// @brief Writes some subresources, and leaves the others alone
void write(const Recording&       context,
           const Rc<SwvkImage>&   image,
           dakt::span<const Part> parts,
           const Bytes&           data) {
  const Rc<SwvkBuffer>      Staging = createStaging(context.device(), data);
  const Rc<SwvkCommandList> List    = context->beginExternalRendering();
  const VkImageLayout       Layout  = image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

  List->track(image, SwvkAccess::kWrite);
  List->track(Staging, SwvkAccess::kRead);

  for (const Part& part : parts) {
    // Stencil comes after the depth of the same subresource, which must not be discarded then
    if (part.subresource.aspectMask != VK_IMAGE_ASPECT_STENCIL_BIT) {
      context->transformImage(image, rangeOf(*image, part), VK_IMAGE_LAYOUT_UNDEFINED, Layout);
    } else {
      context->transformImage(image, rangeOf(*image, part), image->info().layout, Layout);
    }

    const VkBufferImageCopy2 Region = makeCopy(part, *Staging);

    auto                     copyInfo =
      vk::makeStruct<VkCopyBufferToImageInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2);
    copyInfo.srcBuffer      = Staging->getSliceInfo().buffer;
    copyInfo.dstImage       = image->handle();
    copyInfo.dstImageLayout = Layout;
    copyInfo.regionCount    = 1U;
    copyInfo.pRegions       = &Region;
    List->cmdCopyBufferToImage(SwvkCmdBuffer::kExecBuffer, copyInfo);

    waitForTransfers(context);
  }

  // Back to the default layout
  context->transformImage(image, image->getAvailableSubresources(), Layout, Layout);
}

/// @brief Reads some subresources, relying on the barriers of the context
/// @returns The buffer that has the contents once the commands are done
auto read(const Recording& context, const Rc<SwvkImage>& image, dakt::span<const Part> parts)
  -> Rc<SwvkBuffer> {
  Rc<SwvkBuffer> result = createBuffer(context.device(), totalSize(partsOf(*image)), kSysmem);
  const Rc<SwvkCommandList> List   = context->beginExternalRendering();
  const VkImageLayout       Layout = image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

  List->track(image, SwvkAccess::kWrite);
  List->track(result, SwvkAccess::kWrite);

  for (const Part& part : parts) {
    context->transformImage(image, rangeOf(*image, part), image->info().layout, Layout);

    const VkBufferImageCopy2 Region = makeCopy(part, *result);

    auto                     copyInfo =
      vk::makeStruct<VkCopyImageToBufferInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2);
    copyInfo.srcImage       = image->handle();
    copyInfo.srcImageLayout = Layout;
    copyInfo.dstBuffer      = result->getSliceInfo().buffer;
    copyInfo.regionCount    = 1U;
    copyInfo.pRegions       = &Region;
    List->cmdCopyImageToBuffer(SwvkCmdBuffer::kExecBuffer, copyInfo);
  }

  waitForTransfers(context);
  context->transformImage(image, image->getAvailableSubresources(), Layout, Layout);
  return result;
}

/// @returns Whether the given parts of an image have the expected contents
auto matches(const SwvkImage&       image,
             dakt::span<const Part> parts,
             const SwvkBuffer&      result,
             const Bytes&           expected) -> bool {
  constexpr usize kTexelSize = 4U;

  const bool      bPacked    = image.info().format == VK_FORMAT_D24_UNORM_S8_UINT;
  const Bytes     Actual     = readBytes(result);

  return dakt::ranges::all_of(parts, [&](const Part& part) -> bool {
    const bool bDepth24 = bPacked && part.subresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT;

    for (usize i = 0U; i < part.size; i++) {
      // The upper byte of a 24-bit depth value is undefined
      const bool bUnused = bDepth24 && i % kTexelSize == kTexelSize - 1U;

      if (!bUnused && Actual[part.offset + i] != expected[part.offset + i]) {
        return false;
      }
    }

    return true;
  });
}

/// @returns A sampled image that can be copied
auto imageInfo(VkFormat format, VkExtent3D extent, uint32t layers, uint32t mips)
  -> SwvkImageCreateInfo {
  SwvkImageCreateInfo info;
  info.type        = extent.depth > 1U ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
  info.format      = format;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = extent;
  info.numLayers   = layers;
  info.mipLevels   = mips;
  info.usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access =
    VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
  info.layout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  info.debugName = "Storage test";
  return info;
}

constexpr VkExtent3D kExtent2D = {.width = 32U, .height = 16U, .depth = 1U};
constexpr VkExtent3D kExtent3D = {.width = 16U, .height = 16U, .depth = 8U};

/// @returns An image of each kind that takes a way of its own through the code
auto imageInfos() -> dakt::vector<SwvkImageCreateInfo> {
  constexpr uint32t    kCubeFaces = 6U;
  constexpr VkExtent3D kLarge     = {.width = 1'024U, .height = 1'024U, .depth = 1U};

  return {
   imageInfo(VK_FORMAT_B8G8R8A8_UNORM, kExtent2D, 1U, 1U),
   imageInfo(VK_FORMAT_R5G6B5_UNORM_PACK16, kExtent2D, 3U, 4U),
   imageInfo(VK_FORMAT_R16G16B16A16_SFLOAT, kExtent3D, 1U, 3U),
   imageInfo(VK_FORMAT_D16_UNORM, kExtent2D, 2U, 2U),
   imageInfo(VK_FORMAT_D24_UNORM_S8_UINT, kExtent2D, 2U, 3U),
   imageInfo(VK_FORMAT_D32_SFLOAT_S8_UINT, kExtent2D, 1U, 1U),
   imageInfo(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, kExtent2D, kCubeFaces, 4U),
   imageInfo(VK_FORMAT_BC3_UNORM_BLOCK, kExtent3D, 1U, 2U),
   imageInfo(VK_FORMAT_BC3_UNORM_BLOCK, kLarge, 1U, 2U),
  };
}

/// @brief Writes to an image behind the back of the backend, which still sees it as uninitialized
void dirty(const RealDevice& real, const SwvkImage& image, dakt::span<const Part> parts) {
  Sequence             random;
  const Rc<SwvkBuffer> Staging = createStaging(*real.device(), random.bytes(totalSize(parts)));

  test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
    auto barrier = vk::makeStruct<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
    barrier.dstStageMask        = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    barrier.dstAccessMask       = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.newLayout           = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image               = image.handle();
    barrier.subresourceRange    = image.getAvailableSubresources();

    auto depInfo = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    depInfo.imageMemoryBarrierCount = 1U;
    depInfo.pImageMemoryBarriers    = &barrier;
    vkd.vkCmdPipelineBarrier2(cmd, &depInfo);

    for (const Part& part : parts) {
      const VkBufferImageCopy2 Region = makeCopy(part, *Staging);

      auto                     copyInfo =
        vk::makeStruct<VkCopyBufferToImageInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2);
      copyInfo.srcBuffer      = Staging->getSliceInfo().buffer;
      copyInfo.dstImage       = image.handle();
      copyInfo.dstImageLayout = VK_IMAGE_LAYOUT_GENERAL;
      copyInfo.regionCount    = 1U;
      copyInfo.pRegions       = &Region;
      vkd.vkCmdCopyBufferToImage2(cmd, &copyInfo);
    }
  });
}

/// @brief Initializes images that are full of garbage
void checkInitImage(test::Checker& checker, const RealDevice& real) {
  Recording context(real.device());

  // Block-compressed images are initialized through a buffer on their memory, if there is one
  bool                              withBuffer      = false;
  bool                              withoutBuffer   = false;

  dakt::vector<SwvkImageCreateInfo> infos           = imageInfos();

  // Drivers like to give render targets memory of their own, which then has no buffer
  constexpr dakt::array<VkFormat, 2U> kBlockFormats = {VK_FORMAT_BC3_UNORM_BLOCK,
                                                       VK_FORMAT_R32G32B32A32_UINT};
  constexpr VkExtent3D                kLarge = {.width = 2'048U, .height = 2'048U, .depth = 1U};

  SwvkImageCreateInfo& target  = infos.emplace_back(imageInfo(kBlockFormats[0U], kLarge, 1U, 1U));
  target.flags                 = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT
                                 | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT
                                 | VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
  target.usage                |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  target.viewFormats           = kBlockFormats;

  for (const SwvkImageCreateInfo& info : infos) {
    const Rc<SwvkImage>      Image = real.device()->createImage(info, kVidmem);
    const dakt::vector<Part> Parts = partsOf(*Image);
    dirty(real, *Image, Parts);

    if (Image->formatInfo()->flags.test(SwvkFormatFlag::kBlockCompressed)) {
      const bool bBuffer = Image->storage()->getBufferInfo().buffer != VK_NULL_HANDLE;
      withBuffer         = withBuffer || bBuffer;
      withoutBuffer      = withoutBuffer || !bBuffer;
    }

    context->initImage(Image, VK_IMAGE_LAYOUT_UNDEFINED);
    checker.check(Image->queryLayout(Image->getAvailableSubresources())
                    == info.layout
                    || Image->hasUnifiedLayout(),
                  "a new image is in its default layout");

    const Rc<SwvkBuffer> Result = read(context, Image, Parts);
    context.finish();
    checker.check(matches(*Image, Parts, *Result, Bytes(totalSize(Parts))), "a new image is zero");
  }

  checker.check(withBuffer, "a compressed image is initialized through its memory");

  // Up to the driver. The test on the fake driver has it in any case.
  if (!withoutBuffer) {
    dakt::cout << "  no image was initialized with a zero buffer\n";
  }
}

/// @brief Takes over an image that the host has written
void checkPreinitialized(test::Checker& checker, const RealDevice& real) {
  SwvkImageCreateInfo info       = imageInfo(VK_FORMAT_B8G8R8A8_UNORM, kExtent2D, 1U, 1U);
  info.tiling                    = VK_IMAGE_TILING_LINEAR;
  info.initialLayout             = VK_IMAGE_LAYOUT_PREINITIALIZED;
  info.layout                    = VK_IMAGE_LAYOUT_GENERAL;

  const Rc<SwvkImage>      Image = real.device()->createImage(info, kSysmem);
  const dakt::vector<Part> Parts = partsOf(*Image);
  Sequence                 random;
  const Bytes              Data   = random.bytes(totalSize(Parts));

  const auto&              vkd    = real.device()->vkd();
  VkSubresourceLayout      layout = {};
  vkd->vkGetImageSubresourceLayout(
    vkd->device(), Image->handle(), &Parts.front().subresource, &layout);

  const usize RowSize = Data.size() / kExtent2D.height;

  for (uint32t y = 0U; y < kExtent2D.height; y++) {
    dakt::memcpy(Image->mapPtr(layout.offset + (y * layout.rowPitch)),
                 dakt::span(Data).subspan(y * RowSize, RowSize).data(),
                 RowSize);
  }

  Recording context(real.device());
  context->initImage(Image, VK_IMAGE_LAYOUT_PREINITIALIZED);

  const Rc<SwvkBuffer> Result = read(context, Image, Parts);
  context.finish();
  checker.check(matches(*Image, Parts, *Result, Data), "a preinitialized image keeps its contents");
}

/// @brief Initializes buffers that are full of garbage
void checkInitBuffer(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kGarbage                    = 0xA5A5A5A5U;
  // The largest ones come first, while the backend has no memory yet that they could be a part of.
  // Aligned or not, below and above the size at which a copy alone is no longer used, and large
  // enough for a buffer and memory of its own
  constexpr dakt::array<VkDeviceSize, 6> kSizes = {
   (64U * kMib) + 3U, (64U * kMib) + 4U, 4U, 4'096U, 4'099U, kMib + 1U};

  Recording context(real.device());
  bool      ownBuffer = false;

  for (const VkDeviceSize Size : kSizes) {
    const Rc<SwvkBuffer> Buffer = createBuffer(*real.device(), Size, kVidmem);
    ownBuffer = ownBuffer || Buffer->storage()->flags().test(SwvkAllocationFlag::kOwnsBuffer);

    // As far as a fill can go. The last bytes are written below.
    test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
      const SwvkResourceBufferInfo Slice = Buffer->getSliceInfo();
      vkd.vkCmdFillBuffer(
        cmd, Slice.buffer, Slice.offset, alignDown(Size, VkDeviceSize{4U}), kGarbage);
    });

    context->copyBuffer(
      Buffer, Size - 4U, createStaging(*real.device(), Sequence().bytes(4U)), 0U, 4U);
    context.finish();

    context->initBuffer(Buffer);

    const Rc<SwvkBuffer> Result = createBuffer(*real.device(), Size, kSysmem);
    context->copyBuffer(Result, 0U, Buffer, 0U, Size);
    context.finish();

    checker.check(
      dakt::ranges::all_of(readBytes(*Result), [](uint8t value) -> bool { return value == 0U; }),
      "a new buffer is zero");
  }

  checker.check(ownBuffer, "a buffer that is not a part of a larger one");
}

/// @brief An image and what is supposed to be in it
struct Model {
    Rc<SwvkImage>      image;
    dakt::vector<Part> parts;
    Bytes              data;
};

/// @returns A new image with contents
auto makeModel(const Recording& context, Sequence& random, const SwvkImageCreateInfo& info)
  -> Model {
  Model model;
  model.image = context.device().createImage(info, kVidmem);
  model.parts = partsOf(*model.image);
  model.data  = random.bytes(totalSize(model.parts));

  write(context, model.image, model.parts, model.data);
  return model;
}

/// @brief Reads an image in the current command list and compares it
void checkContents(test::Checker&    checker,
                   Recording&        context,
                   const Model&      model,
                   dakt::string_view what) {
  const Rc<SwvkBuffer> Result = read(context, model.image, model.parts);
  context.finish();
  checker.check(matches(*model.image, model.parts, *Result, model.data), what);
}

auto viewKey(const SwvkImage& image, VkFormat format, VkImageUsageFlags usage) -> SwvkImageViewKey {
  SwvkImageViewKey key;
  key.viewType   = VK_IMAGE_VIEW_TYPE_2D;
  key.usage      = usage;
  key.format     = format;
  key.aspects    = image.formatInfo()->aspectMask;
  key.mipCount   = 1U;
  key.layerCount = 1U;
  return key;
}

/// @brief Loads and stores a render target, relying on the barriers of the context
void render(const Recording& context, const Rc<SwvkImageView>& view) {
  const Rc<SwvkImage>       Image(view->image());
  const Rc<SwvkCommandList> List   = context->beginExternalRendering();
  const VkImageLayout       Layout = view->getLayout();

  List->track(Image, SwvkAccess::kWrite);
  context->transformImage(Image, Image->getAvailableSubresources(), Image->info().layout, Layout);

  auto attachment =
    vk::makeStruct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
  attachment.imageView      = view->handle();
  attachment.imageLayout    = Layout;
  attachment.loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;
  attachment.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;

  const VkExtent3D Extent   = view->mipLevelExtent(0U);

  auto             info     = vk::makeStruct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
  info.renderArea.extent    = {.width = Extent.width, .height = Extent.height};
  info.layerCount           = 1U;
  info.colorAttachmentCount = 1U;
  info.pColorAttachments    = &attachment;

  List->cmdBeginRendering(SwvkCmdBuffer::kExecBuffer, info);
  List->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

  context->emitGraphicsBarrier(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_ACCESS_TRANSFER_READ_BIT);
  context->transformImage(Image, Image->getAvailableSubresources(), Layout, Layout);
}

void render(const Recording& context, const Rc<SwvkImage>& image, VkFormat format) {
  render(context, image->createView(viewKey(*image, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)));
}

constexpr VkAccessFlags kRenderAccess =
  VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

/// @brief Adds usage to images of every kind
void checkNewUsage(test::Checker& checker, const RealDevice& real) {
  Recording context(real.device());
  Sequence  random;

  for (const SwvkImageCreateInfo& info : imageInfos()) {
    const Model        Model   = makeModel(context, random, info);
    const auto         Storage = Model.image->storage();
    const bool         bColor  = Model.image->formatInfo()->aspectMask == VK_IMAGE_ASPECT_COLOR_BIT;

    SwvkImageUsageInfo usage;

    if (Model.image->formatInfo()->flags.test(SwvkFormatFlag::kBlockCompressed)) {
      usage.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    } else if (bColor) {
      usage.usage  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      usage.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      usage.access = kRenderAccess;
    } else {
      usage.usage  = VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
      usage.access = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
    }

    checker.check(context->ensureImageCompatibility(Model.image, usage), "new usage is supported");
    checker.check(Model.image->storage()
                    != Storage
                    && (Model.image->info().usage & usage.usage)
                    == usage.usage
                    && (Model.image->info().flags & usage.flags)
                    == usage.flags
                    && (Model.image->info().stages & usage.stages)
                    == usage.stages
                    && (Model.image->info().access & usage.access)
                    == usage.access,
                  "the image has new storage with the usage");

    const auto NewStorage = Model.image->storage();
    checker.check(
      context->ensureImageCompatibility(Model.image, usage) && Model.image->storage() == NewStorage,
      "nothing is left to do the second time");

    if (bColor && info.type == VK_IMAGE_TYPE_2D && usage.stages != 0U) {
      render(context, Model.image, info.format);
    }

    checkContents(checker, context, Model, "contents after adding usage");
  }
}

/// @brief Adds view formats, also those that bring the usage with them
void checkNewFormats(test::Checker& checker, const RealDevice& real) {
  constexpr VkFormat                  kUnorm     = VK_FORMAT_B8G8R8A8_UNORM;
  constexpr VkFormat                  kSrgb      = VK_FORMAT_B8G8R8A8_SRGB;
  constexpr dakt::array<VkFormat, 1U> kBlock     = {VK_FORMAT_R32G32B32A32_UINT};
  constexpr dakt::array<VkFormat, 1U> kSrgbList  = {kSrgb};
  constexpr dakt::array<VkFormat, 1U> kUnormList = {kUnorm};

  Recording                           context(real.device());
  Sequence                            random;

  const Model        Color = makeModel(context, random, imageInfo(kUnorm, kExtent2D, 2U, 2U));

  SwvkImageUsageInfo srgb;
  srgb.viewFormats = kSrgbList;
  checker.check(!Color.image->isViewCompatible(kSrgb)
                  && context->ensureImageCompatibility(Color.image, srgb)
                  && Color.image->isViewCompatible(kSrgb)
                  && (Color.image->info().flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)
                  != 0U,
                "an sRGB view of a linear image");

  // The list of formats goes into the next storage, which has to support the format of the image
  SwvkImageUsageInfo target;
  target.usage  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  target.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  target.access = kRenderAccess;
  checker.check(context->ensureImageCompatibility(Color.image, target), "then a render target");

  for (const VkFormat Format : {kUnorm, kSrgb}) {
    render(context, Color.image, Format);
    checker.check(Color.image->createView(viewKey(*Color.image, Format, VK_IMAGE_USAGE_SAMPLED_BIT))
                      ->getDescriptor()
                    != nullptr,
                  "views of both formats");
  }

  checkContents(checker, context, Color, "contents with a new view format");

  // Only the view format can be written by shaders
  const Model        Srgb = makeModel(context, random, imageInfo(kSrgb, kExtent2D, 1U, 1U));
  SwvkImageUsageInfo storage;
  storage.usage  = VK_IMAGE_USAGE_STORAGE_BIT;
  storage.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  storage.access = VK_ACCESS_SHADER_WRITE_BIT;

  const bool bNative =
    (real.device()->getFormatFeatures(kSrgb).optimal & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) != 0U;
  const auto Before = Srgb.image->storage();

  if (!bNative) {
    checker.check(
      !context->ensureImageCompatibility(Srgb.image, storage) && Srgb.image->storage() == Before,
      "an sRGB image is no storage image");
  }

  storage.viewFormats = kUnormList;
  checker.check(context->ensureImageCompatibility(Srgb.image, storage), "unless with a view");
  checker.check(bNative || (Srgb.image->info().flags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT) != 0U,
                "which takes extended usage");
  checkContents(checker, context, Srgb, "contents of an sRGB image");

  // What a copy to a compressed image needs
  const Model Blocks =
    makeModel(context, random, imageInfo(VK_FORMAT_BC3_UNORM_BLOCK, kExtent2D, 1U, 1U));
  target.flags       = VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
  target.viewFormats = kBlock;
  checker.check(context->ensureImageCompatibility(Blocks.image, target),
                "blocks as texels of a render target");
  checkContents(checker, context, Blocks, "contents of a compressed image");
}

/// @brief Changes what does not take new storage
void checkInPlace(test::Checker& checker, const RealDevice& real) {
  Recording           context(real.device());
  Sequence            random;

  SwvkImageCreateInfo info    = imageInfo(VK_FORMAT_B8G8R8A8_UNORM, kExtent2D, 2U, 2U);
  info.usage                 |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

  const Model        Model    = makeModel(context, random, info);
  const auto         Storage  = Model.image->storage();

  SwvkImageUsageInfo usage;
  usage.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  usage.access = kRenderAccess;
  checker.check(context->ensureImageCompatibility(Model.image, usage)
                  && (Model.image->info().stages & usage.stages)
                  != 0U
                  && (Model.image->info().access & kRenderAccess)
                  == kRenderAccess,
                "new stages and accesses");
  render(context, Model.image, info.format);

  usage        = {};
  usage.layout = Model.image->pickLayout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  checker.check(context->ensureImageCompatibility(Model.image, usage)
                  && Model.image->info().layout
                  == usage.layout
                  && Model.image->queryLayout(Model.image->getAvailableSubresources())
                  == usage.layout,
                "a new default layout");
  checkContents(checker, context, Model, "contents in the new layout");

  usage            = {};
  usage.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  checker.check(context->ensureImageCompatibility(Model.image, usage)
                  && Model.image->info().colorSpace
                  == usage.colorSpace
                  && Model.image->canRelocate(),
                "a new color space");

  usage                  = {};
  usage.stableGpuAddress = VK_TRUE;
  checker.check(context->ensureImageCompatibility(Model.image, usage)
                  && !Model.image->canRelocate(),
                "the image has to stay where it is");

  usage       = {};
  usage.usage = VK_IMAGE_USAGE_STORAGE_BIT;
  checker.check(!context->ensureImageCompatibility(Model.image, usage)
                  && (Model.image->info().usage & usage.usage)
                  == 0U,
                "so it gets no new usage");
  checker.check(Model.image->storage() == Storage, "all of that in the same storage");
  checkContents(checker, context, Model, "contents after all changes");
}

/// @brief New usage and a new layout at once, for an image whose layout is not the default one
void checkNewLayout(test::Checker& checker, const RealDevice& real) {
  Recording   context(real.device());
  Sequence    random;
  const Model Model =
    makeModel(context, random, imageInfo(VK_FORMAT_R5G6B5_UNORM_PACK16, kExtent2D, 2U, 3U));

  // Only one subresource, so that the layouts differ
  context->transformImage(Model.image,
                          rangeOf(*Model.image, Model.parts[1U]),
                          Model.image->info().layout,
                          Model.image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));

  SwvkImageUsageInfo usage;
  usage.usage  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  usage.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  usage.access = kRenderAccess;
  usage.layout = Model.image->pickLayout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

  checker.check(context->ensureImageCompatibility(Model.image, usage)
                  && Model.image->info().layout
                  == usage.layout
                  && Model.image->queryLayout(Model.image->getAvailableSubresources())
                  == usage.layout,
                "new storage in a new layout");
  render(context, Model.image, Model.image->info().format);
  checkContents(checker, context, Model, "contents of all subresources");
}

/// @brief Turns views into others that support more usage
void checkNewViews(test::Checker& checker, const RealDevice& real) {
  constexpr VkFormat kUnorm = VK_FORMAT_B8G8R8A8_UNORM;

  Recording          context(real.device());
  Sequence           random;

  const auto         Ensure = [&context](const Rc<SwvkImageView>& view,
                                         VkImageUsageFlagBits     usage) -> Rc<SwvkImageView> {
    return Access(*context).ensureImageViewCompatibility(view, usage);
  };

  const Model Color = makeModel(context, random, imageInfo(kUnorm, kExtent2D, 1U, 1U));
  const auto  View =
    Color.image->createView(viewKey(*Color.image, kUnorm, VK_IMAGE_USAGE_SAMPLED_BIT));
  const auto Storage = Color.image->storage();
  checker.check(Ensure(View, VK_IMAGE_USAGE_SAMPLED_BIT) == View, "a view that is good enough");

  const auto Target = Ensure(View, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  checker.check(Target
                  != nullptr
                  && Target->info().usage
                  == VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                  && Target->handle()
                  != VK_NULL_HANDLE
                  && Color.image->storage()
                  != Storage,
                "a render target view of an image that was none");

  const auto NewStorage = Color.image->storage();
  checker.check(Ensure(View, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
                  == Target
                  && Color.image->storage()
                  == NewStorage,
                "now only the view differs");

  const auto Srgb = Color.image->createView(
    viewKey(*Color.image, VK_FORMAT_B8G8R8A8_SRGB, VK_IMAGE_USAGE_SAMPLED_BIT));
  const auto SrgbTarget = Ensure(Srgb, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  checker.check(SrgbTarget != nullptr && SrgbTarget->handle() != VK_NULL_HANDLE,
                "a view of a format that the image did not allow");

  // The caller declares its accesses with each command, which these are recorded without
  SwvkImageUsageInfo access;
  access.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  access.access = kRenderAccess;
  checker.check(context->ensureImageCompatibility(Color.image, access), "accesses of the views");
  render(context, Target);
  render(context, SrgbTarget);
  checkContents(checker, context, Color, "contents after changing views");

  constexpr VkFormat kBlocks = VK_FORMAT_BC3_UNORM_BLOCK;
  const Model        Blocks  = makeModel(context, random, imageInfo(kBlocks, kExtent2D, 1U, 1U));
  checker.check(
    Ensure(Blocks.image->createView(viewKey(*Blocks.image, kBlocks, VK_IMAGE_USAGE_SAMPLED_BIT)),
           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
      == nullptr,
    "blocks are no render target");
}

/// @brief Replaces the storage of an image that is an attachment of the framebuffer
void checkBound(test::Checker& checker, const RealDevice& real) {
  Recording           context(real.device());
  Sequence            random;

  SwvkImageCreateInfo info  = imageInfo(VK_FORMAT_B8G8R8A8_UNORM, kExtent2D, 1U, 1U);
  info.usage               |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  const Model       Model   = makeModel(context, random, info);

  SwvkRenderTargets targets;
  targets.color[0U].view = Model.image->createView(
    viewKey(*Model.image, info.format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));

  const Access              Private(*context);
  SwvkFramebufferInfo&      bound   = Private.om().framebufferInfo;
  SwvkContextFlags&         flags   = Private.flags();
  const SwvkFramebufferInfo Unbound = bound;

  SwvkImageUsageInfo        usage;
  usage.usage = VK_IMAGE_USAGE_STORAGE_BIT;

  bound       = SwvkFramebufferInfo(targets, real.device()->getDefaultFramebufferSize());
  flags.clr(SwvkContextFlag::kGpDirtyRenderTargets);

  checker.check(context->ensureImageCompatibility(Model.image, usage), "new usage while bound");
  checker.check(flags.test(SwvkContextFlag::kGpDirtyRenderTargets),
                "the render targets have to be bound again");

  bound = Unbound;
  checkContents(checker, context, Model, "contents of a bound image");
}

/// @brief Moves a multisampled image, which can only be read with a resolve
void checkMultisampled(test::Checker& checker, const RealDevice& real) {
  constexpr VkClearColorValue kColor = {
   .float32 = {1.0F, 0.0F, 1.0F, 0.0F}
  };
  // The channels in memory order are blue, green, red and alpha
  constexpr dakt::array<uint8t, 4U> kTexel = {0xFFU, 0x00U, 0xFFU, 0x00U};

  Recording                         context(real.device());

  SwvkImageCreateInfo               info = imageInfo(VK_FORMAT_B8G8R8A8_UNORM, kExtent2D, 1U, 1U);
  // Only one image can be outside of its default layout at a time
  info.layout                            = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  const Rc<SwvkImage> Resolved           = real.device()->createImage(info, kVidmem);
  context->initImage(Resolved, VK_IMAGE_LAYOUT_UNDEFINED);

  info.sampleCount                 = VK_SAMPLE_COUNT_4_BIT;
  info.usage                      |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  const Rc<SwvkImage>       Image  = real.device()->createImage(info, kVidmem);
  const auto                All    = Image->getAvailableSubresources();
  const VkImageLayout       Dst    = Image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  const VkImageLayout       Src    = Image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

  const Rc<SwvkCommandList> List   = context->beginExternalRendering();
  List->track(Image, SwvkAccess::kWrite);
  List->track(Resolved, SwvkAccess::kWrite);

  context->transformImage(Image, All, VK_IMAGE_LAYOUT_UNDEFINED, Dst);
  List->cmdClearColorImage(
    SwvkCmdBuffer::kExecBuffer, Image->handle(), Dst, kColor, dakt::span(&All, 1U));
  waitForTransfers(context);

  SwvkImageUsageInfo usage;
  usage.usage = VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
  checker.check(context->ensureImageCompatibility(Image, usage), "a multisampled image");

  context->transformImage(Image, All, Image->info().layout, Src);

  auto region           = vk::makeStruct<VkImageResolve2>(VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2);
  region.srcSubresource = vk::pickSubresourceLayers(All, 0U);
  region.dstSubresource = region.srcSubresource;
  region.extent         = kExtent2D;

  auto resolve     = vk::makeStruct<VkResolveImageInfo2>(VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2);
  resolve.srcImage = Image->handle();
  resolve.srcImageLayout = Src;
  resolve.dstImage       = Resolved->handle();
  resolve.dstImageLayout = Dst;
  resolve.regionCount    = 1U;
  resolve.pRegions       = &region;
  List->cmdResolveImage(resolve);
  waitForTransfers(context);

  Model model = {.image = Resolved, .parts = partsOf(*Resolved), .data = {}};
  model.data.resize(totalSize(model.parts));

  for (usize i = 0U; i < model.data.size(); i++) {
    model.data[i] = kTexel[i % kTexel.size()];
  }

  checkContents(checker, context, model, "contents of a multisampled image");
}

/// @brief Asks for new storage at the end of the command list
void requestMove(const Recording& context, SwvkPagedResource* resource, bool toSystemMemory) {
  SwvkAllocationModes mode(SwvkAllocationMode::kNoFallback);

  if (toSystemMemory) {
    mode = SwvkAllocationMode::kNoDeviceMemory;
  }

  context.device().objects().memoryManager().requestMakeResident(resource, mode);
}

auto isInVidmem(const Rc<SwvkResourceAllocation>& storage) -> bool {
  return (storage->getMemoryProperties() & kVidmem) != 0U;
}

/// @brief Moves images of every kind to system memory and back
void checkMovedImages(test::Checker& checker, const RealDevice& real) {
  Recording           context(real.device());
  Sequence            random;
  dakt::vector<Model> models;

  for (const SwvkImageCreateInfo& info : imageInfos()) {
    models.push_back(makeModel(context, random, info));
  }

  for (const bool bToSystemMemory : {true, false}) {
    for (const Model& model : models) {
      const auto Storage = model.image->storage();

      // Not in the default layout. The image was not used in this command list yet.
      context->transformImage(model.image,
                              rangeOf(*model.image, model.parts.front()),
                              VK_IMAGE_LAYOUT_UNDEFINED,
                              model.image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL));
      // That was a discard
      write(context, model.image, model.parts, model.data);
      context->transformImage(model.image,
                              rangeOf(*model.image, model.parts.front()),
                              model.image->info().layout,
                              model.image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
      context->flushCommandList(nullptr, 0U);

      requestMove(context, model.image.ptr(), bToSystemMemory);
      context->flushCommandList(nullptr, 0U);
      checker.check(model.image->storage() != Storage, "the image has new storage");
      checker.check(isInVidmem(model.image->storage()) != bToSystemMemory, "in the right memory");

      checkContents(checker, context, model, "contents of a moved image");
    }
  }
}

/// @brief Moves images that only have contents in some subresources, or in none
void checkUninitialized(test::Checker& checker, const RealDevice& real) {
  Recording context(real.device());
  Sequence  random;
  bool      partial = false;

  for (SwvkImageCreateInfo info : {imageInfo(VK_FORMAT_B8G8R8A8_UNORM, kExtent2D, 3U, 4U),
                                   imageInfo(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, kExtent2D, 2U, 3U),
                                   imageInfo(VK_FORMAT_D16_UNORM, kExtent2D, 2U, 2U),
                                   imageInfo(VK_FORMAT_R16G16B16A16_SFLOAT, kExtent3D, 1U, 3U)}) {
    // Images are only written in the default layout. Returning to it from another one would
    // initialize everything.
    info.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

    // No subresource, a whole mip level, single layers, and everything but the first
    for (uint32t pattern = 0U; pattern < 4U; pattern++) {
      const Rc<SwvkImage>      Image = real.device()->createImage(info, kVidmem);
      const dakt::vector<Part> All   = partsOf(*Image);
      const Bytes              Data  = random.bytes(totalSize(All));

      dakt::vector<Part>       filled;
      dakt::vector<Part>       empty;

      for (const Part& part : All) {
        const VkImageSubresource& subresource = part.subresource;
        const dakt::array         Filled      = {
         false,
         subresource.mipLevel == 1U,
         (subresource.mipLevel + subresource.arrayLayer) % 2U == 0U,
         subresource.mipLevel + subresource.arrayLayer != 0U,
        };

        (Filled[pattern] ? filled : empty).push_back(part);
      }

      if (!filled.empty()) {
        write(context, Image, filled, Data);
      }

      context->flushCommandList(nullptr, 0U);

      const auto StateOf = [&Image, &All]() -> dakt::vector<bool> {
        dakt::vector<bool> result;
        result.reserve(All.size());

        for (const Part& part : All) {
          result.push_back(Image->isInitialized(rangeOf(*Image, part)));
        }

        return result;
      };

      const dakt::vector<bool> State   = StateOf();
      const auto               Storage = Image->storage();
      partial =
        partial || (dakt::ranges::contains(State, false) && dakt::ranges::contains(State, true));

      requestMove(context, Image.ptr(), false);
      context->flushCommandList(nullptr, 0U);
      checker.check(Image->storage() != Storage, "the image has new storage");
      checker.check(StateOf() == State, "the same subresources are initialized");

      if (!filled.empty()) {
        const Rc<SwvkBuffer> Result = read(context, Image, filled);
        context.finish();
        checker.check(matches(*Image, filled, *Result, Data), "contents of what was initialized");
      }

      // The rest can be used as before
      write(context, Image, empty, Data);
      const Rc<SwvkBuffer> Result = read(context, Image, All);
      context.finish();
      checker.check(matches(*Image, All, *Result, Data), "contents of everything");
    }
  }

  checker.check(partial, "some images are initialized in part");
}

/// @brief Copies between buffers at random while they are moved, and repeats that on the host
void checkMovedBuffers(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kBuffers = 5U;
  constexpr uint32t kSize    = 1'024U;
  constexpr uint32t kSteps   = 600U;
  constexpr uint32t kActions = 8U;

  struct Entry {
      Rc<SwvkBuffer> buffer;
      Bytes          model;
  };

  Recording           context(real.device());
  Sequence            random;
  dakt::vector<Entry> entries;
  uint32t             moves   = 0U;
  bool                tracked = true;

  for (uint32t i = 0U; i < kBuffers; i++) {
    entries.push_back(
      {.buffer = createBuffer(*real.device(), kSize, kVidmem), .model = Bytes(kSize)});
    context->initBuffer(entries.back().buffer);
  }

  for (uint32t step = 0U; step < kSteps; step++) {
    Entry&        dst    = entries[random.next(kBuffers)];
    const Entry&  src    = entries[random.next(kBuffers)];
    const uint32t Action = random.next(kActions);

    if (Action == 0U) {
      const auto Storage = dst.buffer->storage();
      requestMove(context, dst.buffer.ptr(), random.next(2U) == 0U);
      context->flushCommandList(nullptr, 0U);

      if (dst.buffer->storage() != Storage) {
        moves   += 1U;
        tracked  = tracked && dst.buffer->getTrackId() != 0U;

        // On the transfer queue, which has to wait for the move
        if (random.next(2U) == 0U) {
          context->initBuffer(dst.buffer);
          dst.model = Bytes(kSize);
        }
      }
    } else if (Action == 1U || src.buffer == dst.buffer) {
      dst.model = random.bytes(kSize);
      context->copyBuffer(dst.buffer, 0U, createStaging(*real.device(), dst.model), 0U, kSize);
    } else {
      const uint32t Count  = 1U + random.next(kSize);
      const uint32t Offset = random.next(kSize - Count + 1U);
      dakt::ranges::copy(dakt::span(src.model).first(Count),
                         dakt::span(dst.model).subspan(Offset).begin());
      context->copyBuffer(dst.buffer, Offset, src.buffer, 0U, Count);
    }
  }

  dakt::vector<Rc<SwvkBuffer>> results;

  for (const Entry& entry : entries) {
    results.push_back(createBuffer(*real.device(), kSize, kSysmem));
    context->copyBuffer(results.back(), 0U, entry.buffer, 0U, kSize);
  }

  context.finish();
  checker.check(moves > kBuffers, "buffers were moved");
  checker.check(tracked, "the move counts as a use of the buffer");

  for (uint32t i = 0U; i < kBuffers; i++) {
    checker.check(readBytes(*results[i]) == entries[i].model, "contents of a moved buffer");
  }
}

/// @brief Moves a buffer that no shader or command regularly writes to
void checkMovedVertices(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t kSize = 1'024U;

  Recording         context(real.device());
  const Bytes       Data        = Sequence().bytes(kSize);

  // Transfers are no regular use, so that only the barriers of the move protect its copy
  const Rc<SwvkBuffer> Vertices = real.device()->createBuffer(
    {
     .size   = kSize,
     .usage  = VK_BUFFER_USAGE_TRANSFER_SRC_BIT
               | VK_BUFFER_USAGE_TRANSFER_DST_BIT
               | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
     .stages = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
     .access = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT,
    },
    kVidmem);

  context->copyBuffer(Vertices, 0U, createStaging(*real.device(), Data), 0U, kSize);
  context.finish();
  context->initBuffer(Vertices);

  const auto Storage = Vertices->storage();
  requestMove(context, Vertices.ptr(), false);
  context->flushCommandList(nullptr, 0U);
  checker.check(Vertices->storage() != Storage, "the vertex buffer has new storage");

  const Rc<SwvkBuffer> Result = createBuffer(*real.device(), kSize, kSysmem);
  context->copyBuffer(Result, 0U, Vertices, 0U, kSize);
  context.finish();
  checker.check(readBytes(*Result) == Bytes(kSize), "contents of a moved vertex buffer");
}

/// @brief Moves a buffer to video memory as soon as there is room for it
void checkBudget(test::Checker& checker) {
  constexpr VkDeviceSize kSize = 40U * kMib;

  // Room for one buffer
  RealDevice real(checker, {.config = "swvk.maxMemoryBudget = 64"});

  {
    Recording            context(real.device());
    Rc<SwvkBuffer>       first  = createBuffer(*real.device(), kSize, kVidmem);
    const Rc<SwvkBuffer> Second = createBuffer(*real.device(), kSize, kVidmem);

    context->initBuffer(first);
    checker.check(!isInVidmem(Second->storage()), "no room for the second buffer");

    // Every use asks for a move, which fails, and must not be the last one that is tried
    for (uint32t i = 0U; i < 3U; i++) {
      context->initBuffer(Second);
      context.finish();
      context.finish();
      checker.check(!isInVidmem(Second->storage()), "still no room");
    }

    first = nullptr;
    context.finish();
    context->initBuffer(Second);
    context.finish();
    context.finish();
    checker.check(isInVidmem(Second->storage()), "moved to video memory");
  }

  real.finish();
}

void checkAll(test::Checker& checker, const RealDevice& real) {
  checkInitBuffer(checker, real);
  checkInitImage(checker, real);
  checkPreinitialized(checker, real);
  checkNewUsage(checker, real);
  checkNewFormats(checker, real);
  checkInPlace(checker, real);
  checkNewLayout(checker, real);
  checkNewViews(checker, real);
  checkBound(checker, real);
  checkMultisampled(checker, real);
  checkMovedImages(checker, real);
  checkUninitialized(checker, real);
  checkMovedBuffers(checker, real);
  checkMovedVertices(checker, real);
}

void run(test::Checker& checker) {
  const auto CheckAll = [&checker](const RealDevice& real) -> void { checkAll(checker, real); };

  // Every access is checked against the barriers of the context
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  test::real::forEachModel(checker, CheckAll);
  // With layout transitions, which drivers with unified layouts do not need
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.enableUnifiedImageLayouts = False"});
  // Where image barriers stay image barriers
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.tilerMode = True"});
  // With debug names and labels
  test::real::forEachModel(checker, CheckAll, {.debug = "capture"});
  checkBudget(checker);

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
