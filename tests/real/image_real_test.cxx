/// @file image_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks images and image views on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::Model;
using test::real::RealDevice;

constexpr VkMemoryPropertyFlags kVidmem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kCached = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                          | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                          | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

constexpr VkImageAspectFlags    kDepthStencil =
  VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

constexpr VkImageUsageFlags kTransfer =
  VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

constexpr uint32t    kCubeFaces   = 6U;
constexpr VkExtent3D kTexture2D   = {.width = 64U, .height = 32U, .depth = 1U};
constexpr VkExtent3D kTextureCube = {.width = 32U, .height = 32U, .depth = 1U};
constexpr VkExtent3D kTexture3D   = {.width = 32U, .height = 16U, .depth = 8U};

/// The formats of D3D9 textures
constexpr auto kTextureFormats    = dakt::to_array<VkFormat>({
 VK_FORMAT_B8G8R8A8_UNORM,
 VK_FORMAT_R8G8B8A8_UNORM,
 VK_FORMAT_R5G6B5_UNORM_PACK16,
 VK_FORMAT_A1R5G5B5_UNORM_PACK16,
 VK_FORMAT_A4R4G4B4_UNORM_PACK16,
 VK_FORMAT_A2B10G10R10_UNORM_PACK32,
 VK_FORMAT_A2R10G10B10_UNORM_PACK32,
 VK_FORMAT_R16G16_UNORM,
 VK_FORMAT_R16G16B16A16_UNORM,
 VK_FORMAT_R8_UNORM,
 VK_FORMAT_R8G8_UNORM,
 VK_FORMAT_R4G4_UNORM_PACK8,
 VK_FORMAT_R16_UNORM,
 VK_FORMAT_R8G8_SNORM,
 VK_FORMAT_R8G8B8A8_SNORM,
 VK_FORMAT_R16G16_SNORM,
 VK_FORMAT_R16G16B16A16_SNORM,
 VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
 VK_FORMAT_BC2_UNORM_BLOCK,
 VK_FORMAT_BC3_UNORM_BLOCK,
 VK_FORMAT_BC4_UNORM_BLOCK,
 VK_FORMAT_BC5_UNORM_BLOCK,
 VK_FORMAT_R16_SFLOAT,
 VK_FORMAT_R16G16_SFLOAT,
 VK_FORMAT_R16G16B16A16_SFLOAT,
 VK_FORMAT_R32_SFLOAT,
 VK_FORMAT_R32G32_SFLOAT,
 VK_FORMAT_R32G32B32A32_SFLOAT,
});

/// The formats of D3D9 depth-stencil surfaces, with the replacements the frontend uses
constexpr auto kDepthFormats      = dakt::to_array<VkFormat>({
 VK_FORMAT_D16_UNORM,
 VK_FORMAT_D24_UNORM_S8_UINT,
 VK_FORMAT_D32_SFLOAT,
 VK_FORMAT_D32_SFLOAT_S8_UINT,
});

/// @returns A sampled 2D texture with a full mip chain that can be copied
auto textureInfo(VkFormat format, VkExtent3D extent = kTexture2D) -> SwvkImageCreateInfo {
  SwvkImageCreateInfo info;
  info.format      = format;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = extent;
  info.numLayers   = 1U;
  info.mipLevels   = util::computeMipLevelCount(extent);
  info.usage       = kTransfer | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.stages      = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access =
    VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  info.layout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  info.debugName = "Real image";
  return info;
}

auto targetInfo(VkFormat format, VkSampleCountFlagBits samples) -> SwvkImageCreateInfo {
  SwvkImageCreateInfo info  = textureInfo(format);
  info.mipLevels            = 1U;
  info.sampleCount          = samples;
  info.usage               |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  info.stages              |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  info.access |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  info.layout  = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  return info;
}

auto isSupported(const RealDevice& real, const SwvkImageCreateInfo& info) -> bool {
  const auto Limits = real.device()->getFormatLimits({
   .format = info.format,
   .type   = info.type,
   .tiling = info.tiling,
   .usage  = info.usage,
   .flags  = info.flags,
  });
  return Limits && (Limits->sampleCounts & info.sampleCount) != 0U;
}

/// @returns A view of the whole image
auto fullView(const SwvkImage&   image,
              VkImageViewType    type,
              VkImageUsageFlags  usage,
              VkImageAspectFlags aspects) -> SwvkImageViewKey {
  SwvkImageViewKey key;
  key.viewType   = type;
  key.usage      = usage;
  key.format     = image.info().format;
  key.aspects    = aspects;
  key.mipCount   = static_cast<uint8t>(image.info().mipLevels);
  key.layerCount = static_cast<uint16t>(image.info().numLayers);
  return key;
}

/// @brief Changes the layout of the whole image
void transition(const vk::DeviceFn& vkd,
                VkCommandBuffer     cmd,
                const SwvkImage&    image,
                VkImage             handle,
                VkImageLayout       oldLayout,
                VkImageLayout       newLayout) {
  auto barrier = vk::makeStruct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
  barrier.srcAccessMask       = VK_ACCESS_MEMORY_WRITE_BIT;
  barrier.dstAccessMask       = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  barrier.oldLayout           = oldLayout;
  barrier.newLayout           = newLayout;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image               = handle;
  barrier.subresourceRange    = image.getAvailableSubresources();

  vkd.vkCmdPipelineBarrier(cmd,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           0U,
                           0U,
                           nullptr,
                           0U,
                           nullptr,
                           1U,
                           &barrier);
}

/// @returns The size of the texels of one mip level, all layers and slices, tightly packed
auto levelSize(const SwvkImage& image, VkExtent3D extent, VkDeviceSize elementSize)
  -> VkDeviceSize {
  const VkExtent3D Blocks = util::computeBlockCount(extent, image.formatInfo()->blockSize);
  return elementSize * util::flattenImageExtent(Blocks) * image.info().numLayers;
}

/// @brief Where every mip level of one aspect is in a buffer
struct CopyLayout {
    dakt::vector<VkBufferImageCopy> regions;
    VkDeviceSize                    size = 0U;
};

auto makeCopyLayout(const SwvkImage& image, VkImageAspectFlags aspect, VkDeviceSize elementSize)
  -> CopyLayout {
  // A multiple of every element size
  constexpr VkDeviceSize kAlignment = 16U;

  CopyLayout             result;

  for (uint32t mip = 0U; mip < image.info().mipLevels; mip++) {
    const VkExtent3D Extent = image.mipLevelExtent(mip);

    result.regions.push_back({
     .bufferOffset      = result.size,
     .bufferRowLength   = 0U,
     .bufferImageHeight = 0U,
     .imageSubresource  = {.aspectMask     = aspect,
                           .mipLevel       = mip,
                           .baseArrayLayer = 0U,
                           .layerCount     = image.info().numLayers},
     .imageOffset       = {},
     .imageExtent       = Extent,
    });

    result.size += align(levelSize(image, Extent, elementSize), kAlignment);
  }

  return result;
}

auto stagingBuffer(const RealDevice& real, VkDeviceSize size) -> Rc<SwvkBuffer> {
  return real.device()->createBuffer(
    {
     .size   = size,
     .usage  = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
     .stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
     .access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
    },
    kCached);
}

template <typename T = uint8t> auto contents(const SwvkBuffer& buffer) -> dakt::span<T> {
  return {static_cast<T*>(buffer.mapPtr(0U)), static_cast<usize>(buffer.info().size / sizeof(T))};
}

/// @returns The regions for a range of a global buffer, which does not start at offset 0
auto regionsFor(const CopyLayout& layout, const SwvkBuffer& buffer)
  -> dakt::vector<VkBufferImageCopy> {
  dakt::vector<VkBufferImageCopy> regions = layout.regions;

  for (VkBufferImageCopy& region : regions) {
    region.bufferOffset += buffer.getSliceInfo().offset;
  }

  return regions;
}

/// @brief Writes every mip level and layer of an image
void upload(const RealDevice& real,
            const SwvkImage&  image,
            const CopyLayout& layout,
            const SwvkBuffer& buffer) {
  const auto          Regions = regionsFor(layout, buffer);
  const VkImageLayout Dst     = image.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  const VkImageLayout Src     = image.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

  test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
    transition(vkd, cmd, image, image.handle(), VK_IMAGE_LAYOUT_UNDEFINED, Dst);
    vkd.vkCmdCopyBufferToImage(cmd,
                               buffer.getSliceInfo().buffer,
                               image.handle(),
                               Dst,
                               static_cast<uint32t>(Regions.size()),
                               Regions.data());
    transition(vkd, cmd, image, image.handle(), Dst, Src);
  });
}

/// @brief Reads every mip level and layer of an image that is in the source layout for copies
void download(const RealDevice& real,
              const SwvkImage&  image,
              const CopyLayout& layout,
              const SwvkBuffer& buffer) {
  const auto Regions = regionsFor(layout, buffer);

  test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
    vkd.vkCmdCopyImageToBuffer(cmd,
                               image.handle(),
                               image.pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL),
                               buffer.getSliceInfo().buffer,
                               static_cast<uint32t>(Regions.size()),
                               Regions.data());
    test::real::fullBarrier(vkd, cmd);
  });
}

/// @brief Fills a buffer with bytes that depend on the position
void fill(const SwvkBuffer& buffer) {
  // Below the exponent of any special float value, which a driver may change in a copy, and
  // never the most negative signed normalized value, which has two encodings
  constexpr uint32t kRange = 59U;
  uint32t           value  = 0U;

  for (uint8t& byte : contents(buffer)) {
    byte  = static_cast<uint8t>(1U + (value % kRange));
    value = value + 1U + (value / kRange);
  }
}

/// @returns Whether two buffers agree in every byte that a copy of an image touches
auto equalTexels(const SwvkImage&  image,
                 const CopyLayout& layout,
                 const SwvkBuffer& a,
                 const SwvkBuffer& b) -> bool {
  const VkDeviceSize ElementSize = image.formatInfo()->elementSize;

  return dakt::ranges::all_of(layout.regions, [&](const VkBufferImageCopy& region) -> bool {
    const VkDeviceSize Size = levelSize(image, region.imageExtent, ElementSize);

    return dakt::ranges::equal(contents(a).subspan(region.bufferOffset, Size),
                               contents(b).subspan(region.bufferOffset, Size));
  });
}

/// @returns Whether any byte of the descriptor data was written
auto hasData(const SwvkDescriptor& descriptor) -> bool {
  return dakt::ranges::any_of(descriptor.descriptor, [](char value) -> bool { return value != 0; });
}

/// @brief Checks the descriptor of a view for one view type
void checkDescriptor(test::Checker&           checker,
                     const RealDevice&        real,
                     const Rc<SwvkImageView>& view,
                     VkImageViewType          type) {
  constexpr VkImageUsageFlags kAttachment =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  const Model           Active      = test::real::modelOf(*real.device());
  const bool            bAttachment = (view->info().usage & kAttachment) != 0U;
  const SwvkDescriptor* pDescriptor = view->getDescriptor(type);

  checker.check(pDescriptor != nullptr, "the view has a descriptor");

  if (pDescriptor == nullptr) {
    return;
  }

  checker.check((pDescriptor->legacy.image().imageView != VK_NULL_HANDLE)
                  == (bAttachment || Active != Model::kHeap),
                "a Vulkan view exists, unless a descriptor heap makes it unnecessary");
  checker.check(hasData(*pDescriptor) == (!bAttachment && Active != Model::kLegacy),
                "descriptor data is written for shader resources");
}

void checkTexture(test::Checker&             checker,
                  const RealDevice&          real,
                  const SwvkImageCreateInfo& info,
                  VkImageViewType            viewType) {
  const Rc<SwvkImage> Image = real.device()->createImage(info, kVidmem);

  checker.check(Image->handle()
                  != VK_NULL_HANDLE
                  && Image->mapPtr(0U)
                  == nullptr
                  && Image->getMemoryInfo().size
                  != 0U,
                "a texture in video memory");

  const CopyLayout Layout =
    makeCopyLayout(*Image, VK_IMAGE_ASPECT_COLOR_BIT, Image->formatInfo()->elementSize);
  const Rc<SwvkBuffer> Upload   = stagingBuffer(real, Layout.size);
  const Rc<SwvkBuffer> Readback = stagingBuffer(real, Layout.size);

  fill(*Upload);
  upload(real, *Image, Layout, *Upload);
  download(real, *Image, Layout, *Readback);
  checker.check(equalTexels(*Image, Layout, *Upload, *Readback),
                "every mip level and layer keeps its contents");

  const Rc<SwvkImageView> View = Image->createView(
    fullView(*Image, viewType, VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT));
  checkDescriptor(checker, real, View, viewType);
}

void checkTextures(test::Checker& checker, const RealDevice& real) {
  constexpr VkFormat kFormat   = VK_FORMAT_B8G8R8A8_UNORM;
  usize              supported = 0U;

  for (const VkFormat Format : kTextureFormats) {
    if (const SwvkImageCreateInfo Info = textureInfo(Format); isSupported(real, Info)) {
      checkTexture(checker, real, Info, VK_IMAGE_VIEW_TYPE_2D);
      supported += 1U;
    }
  }

  // R4G4 is missing on some drivers; D3D9 then does not offer the format
  checker.check(supported + 1U >= kTextureFormats.size(), "D3D9 texture formats are supported");

  SwvkImageCreateInfo cube = textureInfo(kFormat, kTextureCube);
  cube.flags               = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
  cube.numLayers           = kCubeFaces;
  checkTexture(checker, real, cube, VK_IMAGE_VIEW_TYPE_CUBE);

  SwvkImageCreateInfo volume = textureInfo(kFormat, kTexture3D);
  volume.type                = VK_IMAGE_TYPE_3D;
  checkTexture(checker, real, volume, VK_IMAGE_VIEW_TYPE_3D);

  volume.format = VK_FORMAT_BC3_UNORM_BLOCK;
  checkTexture(checker, real, volume, VK_IMAGE_VIEW_TYPE_3D);
}

/// @brief Textures that are created, used and dropped as if an image was being presented
///
/// They are bound to their memory when they are first used, and destroyed after the present.
void checkDeferredTextures(test::Checker& checker, const RealDevice& real) {
  SwvkMemoryAllocator& allocator = real.device()->objects().memoryManager();

  allocator.setPresenting(true);
  checkTextures(checker, real);
  allocator.setPresenting(false);
  allocator.performTimedTasks();
}

/// @brief Views that differ from the image in type, format, range or swizzle
void checkViews(test::Checker& checker, const RealDevice& real) {
  constexpr dakt::array kFormats = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB};

  SwvkImageCreateInfo   info     = textureInfo(kFormats[0U], kTextureCube);
  info.flags        = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
  info.usage       |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  info.numLayers    = kCubeFaces;
  info.viewFormats  = kFormats;

  const Rc<SwvkImage> Image = real.device()->createImage(info, kVidmem);

  for (const VkFormat Format : kFormats) {
    SwvkImageViewKey sampled = fullView(
      *Image, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    sampled.format        = Format;
    sampled.packedSwizzle = SwvkImageViewKey::packSwizzle({.r = VK_COMPONENT_SWIZZLE_R,
                                                           .g = VK_COMPONENT_SWIZZLE_G,
                                                           .b = VK_COMPONENT_SWIZZLE_B,
                                                           .a = VK_COMPONENT_SWIZZLE_ONE});

    const Rc<SwvkImageView> Sampled = Image->createView(sampled);

    for (const VkImageViewType Type : {VK_IMAGE_VIEW_TYPE_CUBE,
                                       VK_IMAGE_VIEW_TYPE_CUBE_ARRAY,
                                       VK_IMAGE_VIEW_TYPE_2D,
                                       VK_IMAGE_VIEW_TYPE_2D_ARRAY}) {
      checkDescriptor(checker, real, Sampled, Type);
    }

    checker.check(Sampled->getDescriptor(VK_IMAGE_VIEW_TYPE_3D) == nullptr,
                  "a 2D image has no 3D view");

    // One face and mip level as a render target, with a swizzle that Vulkan does not allow there
    SwvkImageViewKey target = sampled;
    target.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    target.usage            = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    target.mipIndex         = 1U;
    target.mipCount         = 1U;
    target.layerIndex       = 3U;
    target.layerCount       = 1U;
    checkDescriptor(checker, real, Image->createView(target), VK_IMAGE_VIEW_TYPE_2D);
  }
}

/// @brief Render targets that are sampled while they are bound, which D3D9 allows
void checkFeedbackLoops(test::Checker& checker, const RealDevice& real) {
  constexpr VkImageLayout kLayout  = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;

  SwvkImageCreateInfo     color    = targetInfo(VK_FORMAT_B8G8R8A8_UNORM, VK_SAMPLE_COUNT_1_BIT);
  color.usage                     |= VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
  color.layout                     = kLayout;

  SwvkImageCreateInfo depth        = textureInfo(VK_FORMAT_D32_SFLOAT);
  depth.mipLevels                  = 1U;
  depth.usage |=
    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
  depth.layout = kLayout;

  for (const SwvkImageCreateInfo& info : {color, depth}) {
    if (!isSupported(real, info)) {
      dakt::cout << "  feedback loops are not supported\n";
      return;
    }

    const Rc<SwvkImage>      Image      = real.device()->createImage(info, kVidmem);
    const VkImageAspectFlags Aspects    = Image->formatInfo()->aspectMask;
    const VkImageUsageFlags  Attachment = Aspects == VK_IMAGE_ASPECT_COLOR_BIT
                                            ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                                            : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

    test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
      transition(
        vkd, cmd, *Image, Image->handle(), VK_IMAGE_LAYOUT_UNDEFINED, Image->pickLayout(kLayout));
    });

    const Rc<SwvkImageView> Bound =
      Image->createView(fullView(*Image, VK_IMAGE_VIEW_TYPE_2D, Attachment, Aspects));
    checker.check(Bound->handle() != VK_NULL_HANDLE, "a view to render to");
    checkDescriptor(checker,
                    real,
                    Image->createView(
                      fullView(*Image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT, Aspects)),
                    VK_IMAGE_VIEW_TYPE_2D);
  }
}

/// @brief Images that the frontend converts a D3D9 format into with a compute shader
void checkStorageImages(test::Checker& checker, const RealDevice& real) {
  for (const VkFormat Format : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT}) {
    SwvkImageCreateInfo info  = textureInfo(Format);
    info.usage               |= VK_IMAGE_USAGE_STORAGE_BIT;
    info.stages              |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    info.access              |= VK_ACCESS_SHADER_WRITE_BIT;
    info.layout               = VK_IMAGE_LAYOUT_GENERAL;

    checker.check(isSupported(real, info), "storage images are supported");

    const Rc<SwvkImage> Image = real.device()->createImage(info, kVidmem);
    SwvkImageViewKey    key   = fullView(
      *Image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_STORAGE_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    key.mipCount = 1U;
    checkDescriptor(checker, real, Image->createView(key), VK_IMAGE_VIEW_TYPE_2D);
  }
}

/// @brief Wraps an image that belongs to somebody else, as the presenter does
void checkImport(test::Checker& checker, const RealDevice& real) {
  // Stands in for the swap chain that owns the image
  const Rc<SwvkImage> Owner = real.device()->createImage(
    targetInfo(VK_FORMAT_B8G8R8A8_UNORM, VK_SAMPLE_COUNT_1_BIT), kVidmem);

  for (uint32t round = 0U; round < 2U; round++) {
    const Rc<SwvkImage> Imported =
      real.device()->importImage(Owner->info(), Owner->handle(), kVidmem);
    checker.check(Imported->handle() == Owner->handle() && !Imported->canRelocate(),
                  "an imported image");
    checkDescriptor(checker,
                    real,
                    Imported->createView(fullView(*Imported,
                                                  VK_IMAGE_VIEW_TYPE_2D,
                                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                                  VK_IMAGE_ASPECT_COLOR_BIT)),
                    VK_IMAGE_VIEW_TYPE_2D);
  }

  checker.check(Owner
                    ->createView(fullView(*Owner,
                                          VK_IMAGE_VIEW_TYPE_2D,
                                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                          VK_IMAGE_ASPECT_COLOR_BIT))
                    ->handle()
                  != VK_NULL_HANDLE,
                "the image outlives its wrappers");
}

/// @brief Clears an image, resolves it if it is multisampled, and checks the color
void checkTarget(test::Checker& checker, const RealDevice& real, const SwvkImageCreateInfo& info) {
  constexpr VkClearColorValue kColor = {
   .float32 = {1.0F, 0.0F, 1.0F, 0.0F}
  };
  // The channels in memory order are blue, green, red and alpha
  constexpr uint32t   kTexel = 0x00FF00FFU;

  const Rc<SwvkImage> Target = real.device()->createImage(info, kVidmem);
  const Rc<SwvkImage> Resolved =
    real.device()->createImage(targetInfo(info.format, VK_SAMPLE_COUNT_1_BIT), kVidmem);

  const VkImageSubresourceRange Range = Target->getAvailableSubresources();
  const VkImageLayout           Src   = Target->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  const VkImageLayout           Dst   = Target->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  const bool                    bMultisampled = info.sampleCount != VK_SAMPLE_COUNT_1_BIT;

  test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
    transition(vkd, cmd, *Target, Target->handle(), VK_IMAGE_LAYOUT_UNDEFINED, Dst);
    vkd.vkCmdClearColorImage(cmd, Target->handle(), Dst, &kColor, 1U, &Range);
    transition(vkd, cmd, *Target, Target->handle(), Dst, Src);

    if (bMultisampled) {
      const VkImageSubresourceLayers Layers = vk::pickSubresourceLayers(Range, 0U);
      const VkImageResolve           Region = {
       .srcSubresource = Layers,
       .srcOffset      = {},
       .dstSubresource = Layers,
       .dstOffset      = {},
       .extent         = info.extent,
      };

      transition(vkd, cmd, *Resolved, Resolved->handle(), VK_IMAGE_LAYOUT_UNDEFINED, Dst);
      vkd.vkCmdResolveImage(cmd, Target->handle(), Src, Resolved->handle(), Dst, 1U, &Region);
      transition(vkd, cmd, *Resolved, Resolved->handle(), Dst, Src);
    }
  });

  const SwvkImage&     result   = bMultisampled ? *Resolved : *Target;
  const CopyLayout     Layout   = makeCopyLayout(result, VK_IMAGE_ASPECT_COLOR_BIT, sizeof(kTexel));
  const Rc<SwvkBuffer> Readback = stagingBuffer(real, Layout.size);

  download(real, result, Layout, *Readback);
  checker.check(dakt::ranges::all_of(contents<uint32t>(*Readback),
                                     [](uint32t texel) -> bool { return texel == kTexel; }),
                "a cleared render target");

  for (const VkImageUsageFlags Usage : dakt::to_array<VkImageUsageFlags>(
         {VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_USAGE_SAMPLED_BIT})) {
    checkDescriptor(checker,
                    real,
                    Target->createView(
                      fullView(*Target, VK_IMAGE_VIEW_TYPE_2D, Usage, VK_IMAGE_ASPECT_COLOR_BIT)),
                    VK_IMAGE_VIEW_TYPE_2D);
  }
}

void checkDepthStencil(test::Checker&        checker,
                       const RealDevice&     real,
                       VkFormat              format,
                       VkSampleCountFlagBits samples) {
  constexpr VkClearDepthStencilValue kValue = {.depth = 1.0F, .stencil = 0U};

  SwvkImageCreateInfo                info   = textureInfo(format);
  info.mipLevels                            = 1U;
  info.sampleCount                          = samples;
  info.stages |=
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  info.access |=
    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  info.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

  if (!isSupported(real, info)) {
    dakt::cout << "  depth-stencil format not supported: " << static_cast<int>(format) << '\n';
    return;
  }

  const Rc<SwvkImage>           Image = real.device()->createImage(info, kVidmem);
  const VkImageSubresourceRange Range = Image->getAvailableSubresources();
  const VkImageLayout           Src   = Image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  const VkImageLayout           Dst   = Image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

  checker.check((Image->info().usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U,
                "depth-stencil images are attachments");

  test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
    transition(vkd, cmd, *Image, Image->handle(), VK_IMAGE_LAYOUT_UNDEFINED, Dst);
    vkd.vkCmdClearDepthStencilImage(cmd, Image->handle(), Dst, &kValue, 1U, &Range);
    transition(vkd, cmd, *Image, Image->handle(), Dst, Src);
  });

  const bool bFloat = format == VK_FORMAT_D32_SFLOAT || format == VK_FORMAT_D32_SFLOAT_S8_UINT;

  if (bFloat && samples == VK_SAMPLE_COUNT_1_BIT) {
    const CopyLayout     Layout = makeCopyLayout(*Image, VK_IMAGE_ASPECT_DEPTH_BIT, sizeof(float));
    const Rc<SwvkBuffer> Readback = stagingBuffer(real, Layout.size);

    download(real, *Image, Layout, *Readback);
    checker.check(dakt::ranges::all_of(contents<float>(*Readback),
                                       [](float depth) -> bool { return depth == 1.0F; }),
                  "a cleared depth buffer");
  }

  checkDescriptor(checker,
                  real,
                  Image->createView(fullView(*Image,
                                             VK_IMAGE_VIEW_TYPE_2D,
                                             VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                             Range.aspectMask)),
                  VK_IMAGE_VIEW_TYPE_2D);

  // Shaders read one aspect
  for (const VkImageAspectFlagBits Aspect :
       {VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT}) {
    if ((Range.aspectMask & kDepthStencil & Aspect) != 0U) {
      checkDescriptor(checker,
                      real,
                      Image->createView(fullView(*Image,
                                                 VK_IMAGE_VIEW_TYPE_2D,
                                                 VK_IMAGE_USAGE_SAMPLED_BIT,
                                                 static_cast<VkImageAspectFlags>(Aspect))),
                      VK_IMAGE_VIEW_TYPE_2D);
    }
  }
}

void checkAttachments(test::Checker& checker, const RealDevice& real) {
  constexpr dakt::array kSampleCounts = {
   VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_2_BIT, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_8_BIT};

  for (const VkSampleCountFlagBits Samples : kSampleCounts) {
    const SwvkImageCreateInfo Info = targetInfo(VK_FORMAT_B8G8R8A8_UNORM, Samples);
    checker.check(isSupported(real, Info), "multisampled render targets are supported");
    checkTarget(checker, real, Info);

    for (const VkFormat Format : kDepthFormats) {
      checkDepthStencil(checker, real, Format, Samples);
    }
  }
}

/// @brief Moves an image the way the context does it for defragmentation
void checkRelocation(test::Checker& checker, const RealDevice& real) {
  const Rc<SwvkImage> Image =
    real.device()->createImage(textureInfo(VK_FORMAT_BC3_UNORM_BLOCK), kVidmem);
  const Rc<SwvkImageView> View = Image->createView(
    fullView(*Image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT));

  const CopyLayout Layout =
    makeCopyLayout(*Image, VK_IMAGE_ASPECT_COLOR_BIT, Image->formatInfo()->elementSize);
  const Rc<SwvkBuffer> Upload   = stagingBuffer(real, Layout.size);
  const Rc<SwvkBuffer> Readback = stagingBuffer(real, Layout.size);

  fill(*Upload);
  upload(real, *Image, Layout, *Upload);

  for (const SwvkAllocationModes Mode : {SwvkAllocationModes(),
                                         SwvkAllocationModes(SwvkAllocationMode::kNoDeviceMemory),
                                         SwvkAllocationModes(SwvkAllocationMode::kNoFallback)}) {
    const SwvkDescriptor*      pBefore = View->getDescriptor();
    Rc<SwvkResourceAllocation> storage = Image->relocateStorage(Mode);

    checker.check(storage != nullptr, "new storage");

    if (storage == nullptr) {
      continue;
    }

    checker.check(((storage->getMemoryProperties() & kVidmem) != 0U)
                    != Mode.test(SwvkAllocationMode::kNoDeviceMemory),
                  "the storage is where it was asked for");

    const VkImage             NewImage = storage->getImageInfo().image;
    const VkImageLayout       Src      = Image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    const VkImageLayout       Dst      = Image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

    dakt::vector<VkImageCopy> regions;
    regions.reserve(Layout.regions.size());

    for (const VkBufferImageCopy& region : Layout.regions) {
      regions.push_back({
       .srcSubresource = region.imageSubresource,
       .srcOffset      = {},
       .dstSubresource = region.imageSubresource,
       .dstOffset      = {},
       .extent         = region.imageExtent,
      });
    }

    test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
      transition(vkd, cmd, *Image, NewImage, VK_IMAGE_LAYOUT_UNDEFINED, Dst);
      vkd.vkCmdCopyImage(cmd,
                         Image->handle(),
                         Src,
                         NewImage,
                         Dst,
                         static_cast<uint32t>(regions.size()),
                         regions.data());
      transition(vkd, cmd, *Image, NewImage, Dst, Src);
    });

    const Rc<SwvkResourceAllocation> Old = Image->assignStorage(dakt::move(storage));
    checker.check(
      Old != Image->storage() && Image->handle() == NewImage && View->getDescriptor() != pBefore,
      "views follow the new storage");
  }

  download(real, *Image, Layout, *Readback);
  checker.check(equalTexels(*Image, Layout, *Upload, *Readback), "contents survive the moves");
}

/// @brief Adds usage to an image after its creation, as the context does it
void checkAddedUsage(test::Checker& checker, const RealDevice& real) {
  constexpr dakt::array kFormats = {VK_FORMAT_R8G8B8A8_SRGB};

  SwvkImageCreateInfo   info     = textureInfo(VK_FORMAT_R8G8B8A8_UNORM);
  info.flags                     = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  info.viewFormats               = {&info.format, 1U};

  const Rc<SwvkImage> Image      = real.device()->createImage(info, kVidmem);

  SwvkImageUsageInfo  usage;
  usage.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  usage.stages      = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  usage.access      = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  usage.viewFormats = kFormats;

  Image->assignStorageWithUsage(Image->allocateStorageWithUsage(usage, {}), usage);
  checker.check(Image->isViewCompatible(VK_FORMAT_R8G8B8A8_SRGB), "a view format was added");

  SwvkImageViewKey key = fullView(
    *Image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
  key.format   = VK_FORMAT_R8G8B8A8_SRGB;
  key.mipCount = 1U;
  checkDescriptor(checker, real, Image->createView(key), VK_IMAGE_VIEW_TYPE_2D);
}

void checkDebugNames(test::Checker& checker) {
  RealDevice real(checker, {.debug = "capture"});

  {
    const Rc<SwvkImage> Image =
      real.device()->createImage(textureInfo(VK_FORMAT_B8G8R8A8_UNORM), kVidmem);
    checker.check(dakt::string_view(Image->getDebugName()).starts_with("Real image ("),
                  "name from the create info");

    Image->setDebugName("Other");
    checker.check(dakt::string_view(Image->getDebugName()).starts_with("Other ("), "new name");
  }

  real.finish();
}

void run(test::Checker& checker) {
  // The backend keeps images in the general layout if the driver supports that well
  for (const char* szConfig :
       {"swvk.enableUnifiedImageLayouts = True", "swvk.enableUnifiedImageLayouts = False"}) {
    test::real::forEachModel(checker,
                             [&checker](const RealDevice& real) -> void {
                               checkTextures(checker, real);
                               checkDeferredTextures(checker, real);
                               checkViews(checker, real);
                               checkAttachments(checker, real);
                               checkRelocation(checker, real);
                               checkAddedUsage(checker, real);
                               checkFeedbackLoops(checker, real);
                               checkStorageImages(checker, real);
                               checkImport(checker, real);
                             },
                             {.config = szConfig});
  }

  checkDebugNames(checker);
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
