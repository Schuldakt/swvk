/// @file context_copy_image_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks copies of the context between images on the driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_samples.hxx>
#include <support/real_images.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/stats.hxx>
#include <swtor-vk/util.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using namespace test::images;
using test::real::RealDevice;
using test::samples::Color;
using test::samples::Contents;
using test::samples::patternAt;
using test::samples::Position;
using test::samples::SampleIo;

constexpr VkImageUsageFlags kColorTarget = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
constexpr VkImageUsageFlags kDepthTarget = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

/// @brief One side of a copy, in blocks
struct Side {
    uint32t    mip   = 0U;
    uint32t    layer = 0U;
    VkOffset3D pos   = {};
};

/// @brief A copy between two images, in blocks
struct Copy {
    Side               dst;
    Side               src;
    VkExtent3D         blocks     = {};
    uint32t            layerCount = 1U;
    VkImageAspectFlags aspects    = 0U;
};

auto blocksOf(const SwvkImage& image, uint32t mip) -> VkExtent3D {
  return util::computeBlockCount(image.mipLevelExtent(mip), image.formatInfo()->blockSize);
}

/// @returns Whether a mip level consists of whole blocks
auto isAligned(const SwvkImage& image, uint32t mip) -> bool {
  const VkExtent3D Block  = image.formatInfo()->blockSize;
  const VkExtent3D Extent = image.mipLevelExtent(mip);
  return Extent.width % Block.width == 0U && Extent.height % Block.height == 0U;
}

/// @returns Whether two ranges of the same length overlap
auto overlaps(int64t a, int64t b, uint32t length) -> bool {
  return dakt::max(a, b) - dakt::min(a, b) < int64t{length};
}

/// @returns Whether source and destination overlap in the same image, which is not allowed
auto overlapsItself(const Copy& copy) -> bool {
  return copy.dst.mip
         == copy.src.mip
         && overlaps(copy.dst.layer, copy.src.layer, copy.layerCount)
         && overlaps(copy.dst.pos.x, copy.src.pos.x, copy.blocks.width)
         && overlaps(copy.dst.pos.y, copy.src.pos.y, copy.blocks.height)
         && overlaps(copy.dst.pos.z, copy.src.pos.z, copy.blocks.depth);
}

/// @returns A random number up to and including @p max
auto upTo(Sequence& random, uint32t max) -> uint32t {
  return random.next(max + 1U);
}

auto pickAspects(Sequence& random, VkImageAspectFlags available) -> VkImageAspectFlags {
  if (available != kDepthStencil) {
    return available;
  }

  constexpr dakt::array kChoices = {kDepthStencil, kDepthStencil, kDepthAspect, kStencilAspect};
  return kChoices[random.next(static_cast<uint32t>(kChoices.size()))];
}

auto pickCopy(Sequence& random, const SwvkImage& dst, const SwvkImage& src) -> Copy {
  Copy copy;
  copy.aspects            = pickAspects(random, dst.formatInfo()->aspectMask);
  copy.dst.mip            = random.next(dst.info().mipLevels);
  copy.src.mip            = random.next(src.info().mipLevels);

  const uint32t MinLayers = dakt::min(dst.info().numLayers, src.info().numLayers);
  const bool    bWhole    = random.next(4U) == 0U;

  if (bWhole || !isAligned(dst, copy.dst.mip) || !isAligned(src, copy.src.mip)) {
    // Blocks at the edge of an image can only go to an edge
    copy.src.mip    = copy.dst.mip;
    copy.blocks     = blocksOf(dst, copy.dst.mip);
    copy.layerCount = MinLayers;
    return copy;
  }

  const VkExtent3D DstSize = blocksOf(dst, copy.dst.mip);
  const VkExtent3D SrcSize = blocksOf(src, copy.src.mip);

  const auto       Pick =
    [&](uint32t dstSize, uint32t srcSize, int32t& dstPos, int32t& srcPos) -> uint32t {
    const uint32t Size = 1U + random.next(dakt::min(dstSize, srcSize));
    dstPos             = static_cast<int32t>(upTo(random, dstSize - Size));
    srcPos             = static_cast<int32t>(upTo(random, srcSize - Size));
    return Size;
  };

  copy.blocks.width  = Pick(DstSize.width, SrcSize.width, copy.dst.pos.x, copy.src.pos.x);
  copy.blocks.height = Pick(DstSize.height, SrcSize.height, copy.dst.pos.y, copy.src.pos.y);
  copy.blocks.depth  = Pick(DstSize.depth, SrcSize.depth, copy.dst.pos.z, copy.src.pos.z);
  copy.layerCount    = 1U + random.next(MinLayers);
  copy.dst.layer     = upTo(random, dst.info().numLayers - copy.layerCount);
  copy.src.layer     = upTo(random, src.info().numLayers - copy.layerCount);
  return copy;
}

/// @brief Repeats a copy on the host
/// @param dstAspect Aspect of the destination
/// @param srcAspect Aspect of the source
void applyAspect(HostImage&         dst,
                 const HostImage&   src,
                 const Copy&        copy,
                 VkImageAspectFlags dstAspect,
                 VkImageAspectFlags srcAspect) {
  for (uint32t layer = 0U; layer < copy.layerCount; layer++) {
    const Part& dstPart = dst.part(dstAspect, copy.dst.mip, copy.dst.layer + layer);
    const Part& srcPart = src.part(srcAspect, copy.src.mip, copy.src.layer + layer);

    for (uint32t i = 0U; i < util::flattenImageExtent(copy.blocks); i++) {
      const uint32t X  = i % copy.blocks.width;
      const uint32t Y  = i / copy.blocks.width % copy.blocks.height;
      const uint32t Z  = i / copy.blocks.width / copy.blocks.height;

      const auto    At = [&](VkOffset3D pos) -> dakt::array<uint32t, 3U> {
        return {static_cast<uint32t>(pos.x) + X,
                static_cast<uint32t>(pos.y) + Y,
                static_cast<uint32t>(pos.z) + Z};
      };

      const auto DstPos = At(copy.dst.pos);
      const auto SrcPos = At(copy.src.pos);

      dakt::ranges::copy(src.at(srcPart, SrcPos[0], SrcPos[1], SrcPos[2]),
                         dst.at(dstPart, DstPos[0], DstPos[1], DstPos[2]).begin());
    }
  }
}

void apply(HostImage& dst, const HostImage& src, const Copy& copy) {
  // Both may be the same image. The regions do not overlap.
  for (const VkImageAspectFlags Aspect :
       {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT}) {
    if ((copy.aspects & Aspect) != 0U) {
      applyAspect(dst, src, copy, Aspect, Aspect);
    }
  }
}

auto layersOf(const Side& side, uint32t count, VkImageAspectFlags aspects)
  -> VkImageSubresourceLayers {
  return {
   .aspectMask     = aspects,
   .mipLevel       = side.mip,
   .baseArrayLayer = side.layer,
   .layerCount     = count,
  };
}

auto offsetOf(const Side& side, const SwvkImage& image) -> VkOffset3D {
  const VkExtent3D Block = image.formatInfo()->blockSize;
  return {
   .x = side.pos.x * static_cast<int32t>(Block.width),
   .y = side.pos.y * static_cast<int32t>(Block.height),
   .z = side.pos.z * static_cast<int32t>(Block.depth),
  };
}

/// @brief Records a copy
/// @param srcAspects Aspects of the source, if they are not those of the destination
void record(const Recording&     context,
            const Rc<SwvkImage>& dst,
            const Rc<SwvkImage>& src,
            const Copy&          copy,
            VkImageAspectFlags   srcAspects = 0U) {
  const VkOffset3D SrcOffset = offsetOf(copy.src, *src);
  const VkExtent3D Level     = src->mipLevelExtent(copy.src.mip);
  const VkExtent3D Extent    = util::computeBlockExtent(copy.blocks, src->formatInfo()->blockSize);

  context->copyImage(
    dst,
    layersOf(copy.dst, copy.layerCount, copy.aspects),
    offsetOf(copy.dst, *dst),
    src,
    layersOf(copy.src, copy.layerCount, srcAspects != 0U ? srcAspects : copy.aspects),
    SrcOffset,
    util::minExtent3D(Extent, Level));
}

/// @brief Runs random copies between and within images, and repeats them on the host
/// @param blockExtent Size of the compressed images
void runRandomCopies(test::Checker& checker, const RealDevice& real, VkExtent3D blockExtent) {
  constexpr uint32t    kSteps   = 1'200U;
  constexpr uint32t    kActions = 32U;
  constexpr uint32t    kPerKind = 3U;
  constexpr VkExtent3D kSquare  = {.width = 16U, .height = 16U, .depth = 1U};
  constexpr VkExtent3D kWide    = {.width = 24U, .height = 10U, .depth = 1U};
  constexpr VkExtent3D kVolume  = {.width = 12U, .height = 8U, .depth = 6U};

  Recording            context(real.device());
  Sequence             random;

  // Each kind has some images that can be copied to each other
  dakt::vector<TestImage> images;

  for (const dakt::array<ImageDesc, kPerKind>& kind : {
        // Images with one subresource can be written before the other commands
        dakt::array{      ImageDesc{.format = VK_FORMAT_B8G8R8A8_UNORM, .extent = kSquare},
                    ImageDesc{.format = VK_FORMAT_R8G8B8A8_UNORM, .extent = kWide},
                    ImageDesc{.format = VK_FORMAT_B8G8R8A8_UNORM,
                    .extent = kSquare,
                    .layers = 4U,
                    .mips   = 3U,
                    .usage  = kColorTarget}                                                               },
        dakt::array{
                    ImageDesc{.format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK, .extent = blockExtent},
                    ImageDesc{.format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
                    .extent = blockExtent,
                    .layers = 6U,
                    .mips   = 5U},
                    ImageDesc{.format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK, .extent = blockExtent, .mips = 5U}},
        dakt::array{
                    ImageDesc{.format = VK_FORMAT_BC3_UNORM_BLOCK, .extent = blockExtent},
                    ImageDesc{.format = VK_FORMAT_BC3_UNORM_BLOCK, .extent = blockExtent, .mips = 3U},
                    ImageDesc{.format = VK_FORMAT_BC3_UNORM_BLOCK, .extent = blockExtent}                 },
        dakt::array{                                 ImageDesc{.format = VK_FORMAT_R16G16B16A16_SFLOAT,
                                 .extent = kVolume,
                                 .type   = VK_IMAGE_TYPE_3D},
                    ImageDesc{.format = VK_FORMAT_R16G16B16A16_SFLOAT,
                    .extent = kVolume,
                    .mips   = 3U,
                    .type   = VK_IMAGE_TYPE_3D},
                    ImageDesc{.format = VK_FORMAT_R16G16B16A16_SFLOAT,
                    .extent = kVolume,
                    .type   = VK_IMAGE_TYPE_3D,
                    .usage  = kColorTarget,
                    .flags  = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT}                                    },
        dakt::array{
                    ImageDesc{.format = VK_FORMAT_D24_UNORM_S8_UINT, .extent = kSquare, .usage = kDepthTarget},
                    ImageDesc{.format = VK_FORMAT_D24_UNORM_S8_UINT,
                    .extent = kWide,
                    .layers = 3U,
                    .mips   = 2U,
                    .usage  = kDepthTarget},
                    ImageDesc{.format = VK_FORMAT_D24_UNORM_S8_UINT, .extent = kSquare}                   },
        dakt::array{
                    ImageDesc{
                    .format = VK_FORMAT_D32_SFLOAT_S8_UINT, .extent = kSquare, .usage = kDepthTarget},
                    ImageDesc{.format = VK_FORMAT_D32_SFLOAT_S8_UINT,
                    .extent = kWide,
                    .layers = 3U,
                    .usage  = kDepthTarget},
                    ImageDesc{
                    .format = VK_FORMAT_D32_SFLOAT_S8_UINT, .extent = kSquare, .usage = kDepthTarget}     },
  }) {
    for (const ImageDesc& desc : kind) {
      images.push_back(createRandom(context, random, desc));
    }
  }

  const auto Kinds = static_cast<uint32t>(images.size() / kPerKind);

  for (uint32t step = 0U; step < kSteps; step++) {
    if (random.next(kActions) == 0U) {
      context->flushCommandList(nullptr, 0U);
    }

    const uint32t Kind = random.next(Kinds) * kPerKind;
    TestImage&    dst  = images[Kind + random.next(kPerKind)];
    TestImage&    src  = images[Kind + random.next(kPerKind)];
    const Copy    Next = pickCopy(random, *dst.image, *src.image);

    // Whole levels only fit if the images have the same size
    if (blocksOf(*src.image, 0U)
        != blocksOf(*dst.image, 0U)
        && Next.blocks
        == blocksOf(*dst.image, Next.dst.mip)) {
      continue;
    }

    if (Next.src.mip
        >= src.image->info().mipLevels
        || (dst.image == src.image && overlapsItself(Next))) {
      continue;
    }

    apply(dst.host, src.host, Next);
    record(context, dst.image, src.image, Next);
  }

  Comparison comparison;

  for (const TestImage& image : images) {
    comparison.add(context, image, "an image after random copies");
  }

  context.finish();
  comparison.check(checker);
}

/// @brief Copies between depth and color, with the transfer commands and with draws
void checkDepthToColor(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kExtent  = {.width = 24U, .height = 10U, .depth = 1U};
  constexpr uint32t    kLayers  = 3U;
  constexpr uint32t    kRepeats = 4U;

  struct Case {
      VkFormat depth = VK_FORMAT_UNDEFINED;
      VkFormat color = VK_FORMAT_UNDEFINED;
      /// Format of the views, if the color format is none that can be copied directly
      VkFormat view  = VK_FORMAT_UNDEFINED;
  };

  Recording  context(real.device());
  Sequence   random;
  Comparison comparison;

  for (const Case& formats : {
        Case{.depth = VK_FORMAT_D16_UNORM, .color = VK_FORMAT_R16_UNORM},
        Case{.depth = VK_FORMAT_D32_SFLOAT, .color = VK_FORMAT_R32_SFLOAT},
        Case{
             .depth = VK_FORMAT_D16_UNORM, .color = VK_FORMAT_R16_SINT, .view = VK_FORMAT_R16_UNORM},
        Case{
             .depth = VK_FORMAT_D32_SFLOAT, .color = VK_FORMAT_R32_SINT, .view = VK_FORMAT_R32_SFLOAT},
  }) {
    const VkImageCreateFlags Flags =
      formats.view != VK_FORMAT_UNDEFINED ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0U;

    TestImage depth = createRandom(context,
                                   random,
                                   {.format = formats.depth,
                                    .extent = kExtent,
                                    .layers = kLayers,
                                    .mips   = 2U,
                                    .usage  = kDepthTarget});
    TestImage color = createRandom(context,
                                   random,
                                   {.format     = formats.color,
                                    .extent     = kExtent,
                                    .layers     = kLayers,
                                    .mips       = 2U,
                                    .usage      = kColorTarget,
                                    .flags      = Flags,
                                    .viewFormat = formats.view});

    for (uint32t i = 0U; i < kRepeats; i++) {
      Copy copy    = pickCopy(random, *color.image, *depth.image);
      copy.aspects = VK_IMAGE_ASPECT_COLOR_BIT;
      applyAspect(color.host, depth.host, copy, copy.aspects, kDepthAspect);
      record(context, color.image, depth.image, copy, kDepthAspect);
      comparison.add(context, color, "depth in a color image");

      copy         = pickCopy(random, *depth.image, *color.image);
      copy.aspects = kDepthAspect;
      applyAspect(depth.host, color.host, copy, kDepthAspect, VK_IMAGE_ASPECT_COLOR_BIT);
      record(context, depth.image, color.image, copy, VK_IMAGE_ASPECT_COLOR_BIT);
      comparison.add(context, depth, "color in a depth image");
    }
  }

  context.finish();
  comparison.check(checker);
}

/// @brief Copies a part of a multisampled image, sample by sample
void checkMultisampled(test::Checker& checker, const RealDevice& real) {
  constexpr float kTolerance = 1.0e-4F;
  constexpr Copy  kCopy      = {
   .dst        = {  .mip = 0U,  .layer = 0U, .pos = {.x = 5, .y = 2, .z = 0}},
   .src        = {  .mip = 0U,  .layer = 0U, .pos = {.x = 1, .y = 4, .z = 0}},
   .blocks     = {.width = 9U, .height = 8U,                     .depth = 1U},
   .layerCount = 2U,
   .aspects    = 0U,
  };

  Recording context(real.device());
  SampleIo  io(real.device());

  for (const VkFormat Format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_D24_UNORM_S8_UINT}) {
    const bool          bDepth = Format == VK_FORMAT_D24_UNORM_S8_UINT;
    const ImageDesc     Desc   = {.format  = Format,
                                  .layers  = kCopy.layerCount,
                                  .samples = VK_SAMPLE_COUNT_4_BIT,
                                  .usage   = bDepth ? kDepthTarget : kColorTarget};
    const Rc<SwvkImage> Dst    = createImage(context.device(), Desc);
    const Rc<SwvkImage> Src    = createImage(context.device(), Desc);
    io.fill(*context, Dst);
    io.fill(*context, Src);

    Copy copy    = kCopy;
    copy.aspects = Dst->formatInfo()->aspectMask;
    record(context, Dst, Src, copy);

    const SampleIo::Pending Result = io.read(*context, Dst);
    context.finish();
    Contents found = Result.get();

    for (const VkImageAspectFlagBits Aspect : test::samples::kAspects) {
      if ((found.aspects() & Aspect) == 0U) {
        continue;
      }

      checker.check(matches(found,
                            Aspect,
                            Format,
                            kTolerance,
                            [&copy, Aspect](Position at) -> Color {
                              const uint32t X = at.x - static_cast<uint32t>(copy.dst.pos.x);
                              const uint32t Y = at.y - static_cast<uint32t>(copy.dst.pos.y);

                              if (X < copy.blocks.width && Y < copy.blocks.height) {
                                at.x = X + static_cast<uint32t>(copy.src.pos.x);
                                at.y = Y + static_cast<uint32t>(copy.src.pos.y);
                              }

                              return patternAt(Aspect, at);
                            }),
                    "samples of a multisampled image");
    }
  }
}

/// @returns A view that some layers of an image are rendered to with
auto createTarget(const SwvkImage& image, VkFormat format, uint32t firstLayer, uint32t layerCount)
  -> SwvkImageViewKey {
  SwvkImageViewKey key;
  key.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  key.usage  = (image.formatInfo()->aspectMask & kDepthStencil) != 0U ? kDepthTarget : kColorTarget;
  key.format = format;
  key.aspects    = image.formatInfo()->aspectMask;
  key.mipCount   = 1U;
  key.layerIndex = static_cast<uint16t>(firstLayer);
  key.layerCount = static_cast<uint16t>(layerCount);
  return key;
}

template <typename T> auto makeClearValue(const T& value) -> VkClearValue {
  VkClearValue result = {};
  dakt::memcpy(&result, &value, sizeof(value));
  return result;
}

/// @brief Writes the same bytes to every texel of a region
void fillHost(HostImage&               host,
              VkImageAspectFlags       aspect,
              uint32t                  layer,
              const VkRect2D&          area,
              dakt::span<const uint8t> texel) {
  const Part& part = host.part(aspect, 0U, layer);

  for (uint32t y = 0U; y < area.extent.height; y++) {
    for (uint32t x = 0U; x < area.extent.width; x++) {
      dakt::ranges::copy(texel,
                         host
                           .at(part,
                               static_cast<uint32t>(area.offset.x) + x,
                               static_cast<uint32t>(area.offset.y) + y,
                               0U)
                           .begin());
    }
  }
}

/// @brief Copies images that have a clear which was not executed yet
void checkPendingClears(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D             kExtent  = {.width = 16U, .height = 16U, .depth = 1U};
  constexpr VkExtent3D             kSmall   = {.width = 7U, .height = 5U, .depth = 1U};
  constexpr dakt::array<uint8t, 4> kTexel   = {0xFFU, 0U, 0xFFU, 0U};
  constexpr dakt::array<uint8t, 4> kDepth   = {0U, 0U, 0U, 0U};
  constexpr dakt::array<uint8t, 1> kStencil = {0x5AU};
  constexpr uint32t                kLayers  = 2U;

  Recording                        context(real.device());
  Sequence                         random;
  Comparison                       comparison;

  // Two clears, so that there is more than one that is pending
  for (const VkFormat Format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_D24_UNORM_S8_UINT}) {
    const bool               bDepth  = Format == VK_FORMAT_D24_UNORM_S8_UINT;
    const VkImageAspectFlags Aspects = lookupFormatInfo(Format)->aspectMask;
    const ImageDesc          Desc    = {.format = Format,
                                        .extent = kExtent,
                                        .layers = kLayers,
                                        .usage  = bDepth ? kDepthTarget : kColorTarget};

    const VkClearValue       Value =
      bDepth ? makeClearValue(VkClearDepthStencilValue{
                .depth = 0.0F, .stencil = kStencil[0]
    })
             : makeClearValue(VkClearColorValue{.float32 = {1.0F, 0.0F, 1.0F, 0.0F}});

    for (const VkExtent3D Extent : {kExtent, kSmall}) {
      TestImage      dst = createRandom(context, random, Desc);
      TestImage      src = createRandom(context, random, Desc);

      SwvkAttachment target;
      target.view = src.image->createView(createTarget(*src.image, Format, 1U, 1U));
      context->clearRenderTarget(target, Aspects, Value, 0U);

      // From the cleared layer to the first one
      const Copy Cleared = {
       .dst        = {},
       .src        = {.mip = 0U, .layer = 1U, .pos = {}},
       .blocks     = Extent,
       .layerCount = 1U,
       .aspects    = Aspects
      };
      record(context, dst.image, src.image, Cleared);

      const VkRect2D Whole = {
       .offset = {},
         .extent = {.width = kExtent.width, .height = kExtent.height}
      };

      if (bDepth) {
        fillHost(src.host, kDepthAspect, 1U, Whole, kDepth);
        fillHost(src.host, kStencilAspect, 1U, Whole, kStencil);
      } else {
        fillHost(src.host, Aspects, 1U, Whole, kTexel);
      }

      apply(dst.host, src.host, Cleared);
      comparison.add(context, dst, "a copy of a pending clear");
      comparison.add(context, src, "the source of such a copy");
    }
  }

  context.finish();
  comparison.check(checker);
}

/// @returns Whether the driver can copy from an attachment without ending the render pass
auto canCopyInline(const SwvkDevice& device, const SwvkImage& src, const SwvkImage& dst) -> bool {
  const SwvkDeviceFeatures& features = device.features();
  return features.khrDynamicRenderingLocalRead.dynamicRenderingLocalRead
         != VK_FALSE
         && features.khrMaintenance10.maintenance10
         != VK_FALSE
         && src.hasUnifiedLayout()
         && dst.hasUnifiedLayout();
}

/// @returns Number of render passes so far
auto countPasses(const Recording& context) -> uint64t {
  context->flushCommandList(nullptr, 0U);
  context.device().waitForIdle();
  return context.device().getStatCounters().getCtr(SwvkStatCounter::kCmdRenderPassCount);
}

/// @brief Copies from a bound render target
///
/// Partial clears stand in for draws: they begin a render pass, and go on with it if it is active.
/// The first copies prepare the images and end the pass. After that, copies do not end it any more
/// if the driver supports that.
void checkBoundTarget(test::Checker&    checker,
                      const RealDevice& real,
                      VkFormat          targetFormat,
                      const ImageDesc&  dstDesc) {
  constexpr VkExtent3D kExtent  = {.width = 32U, .height = 32U, .depth = 1U};
  constexpr uint32t    kLayers  = 3U;
  constexpr uint32t    kRounds  = 12U;
  constexpr uint32t    kWarmUp  = 4U;
  constexpr uint32t    kMaxByte = 0xFFU;
  constexpr uint32t    kMaxSize = kExtent.width / 2U;

  Recording            context(real.device());
  Sequence             random;
  Comparison           comparison;

  const uint32t        FirstLayer = dstDesc.layers > 1U ? 1U : 0U;
  const uint32t        LayerCount = dstDesc.layers > 1U ? 2U : 1U;

  TestImage            src        = createRandom(context,
                                                 random,
                                                 {.format     = getLinearFormat(targetFormat),
                                                  .extent     = kExtent,
                                                  .layers     = kLayers,
                                                  .usage      = kColorTarget,
                                                  .flags      = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                                                  .viewFormat = targetFormat});
  TestImage            dst        = createRandom(context, random, dstDesc);

  SwvkRenderTargets    targets;
  targets.color[1].view =
    src.image->createView(createTarget(*src.image, targetFormat, FirstLayer, LayerCount));
  const Rc<SwvkImageView> View = targets.color[1].view;

  // Not written, but the pipeline that copies has to know about it
  const TestImage Depth        = createRandom(context,
                                              random,
                                              {.format = VK_FORMAT_D24_UNORM_S8_UINT,
                                               .extent = kExtent,
                                               .layers = kLayers,
                                               .usage  = kDepthTarget});
  targets.depth.view           = Depth.image->createView(
    createTarget(*Depth.image, VK_FORMAT_D24_UNORM_S8_UINT, FirstLayer, LayerCount));
  context->bindRenderTargets(dakt::move(targets), 0U);

  uint64t passes = 0U;

  for (uint32t round = 0U; round < kRounds; round++) {
    if (round == kWarmUp) {
      passes = countPasses(context);
    }

    // Components are 0 or 1, which sRGB does not change
    const uint32t Bits    = 1U + random.next(7U);
    const auto    Channel = [Bits](uint32t i) -> uint32t { return (Bits >> i) & 1U; };

    VkRect2D      area    = {
     .offset = {.x = static_cast<int32t>(random.next(kMaxSize)),
                .y = static_cast<int32t>(random.next(kMaxSize))                                      },
     .extent = {            .width = 1U + random.next(kMaxSize), .height = 1U + random.next(kMaxSize)},
    };

    const VkClearColorValue Value = {
     .float32 = {static_cast<float>(Channel(0U)),
                 static_cast<float>(Channel(1U)),
                 static_cast<float>(Channel(2U)),
                 1.0F},
    };
    const dakt::array<uint8t, 4> Texel = {static_cast<uint8t>(Channel(0U) * kMaxByte),
                                          static_cast<uint8t>(Channel(1U) * kMaxByte),
                                          static_cast<uint8t>(Channel(2U) * kMaxByte),
                                          static_cast<uint8t>(kMaxByte)};

    context->clearImageView(View,
                            {.x = area.offset.x, .y = area.offset.y, .z = 0},
                            {.width = area.extent.width, .height = area.extent.height, .depth = 1U},
                            VK_IMAGE_ASPECT_COLOR_BIT,
                            makeClearValue(Value));

    for (uint32t layer = 0U; layer < LayerCount; layer++) {
      fillHost(src.host, VK_IMAGE_ASPECT_COLOR_BIT, FirstLayer + layer, area, Texel);
    }

    // Always to another place, since the second write to one has to wait
    Copy copy       = pickCopy(random, *dst.image, *src.image);
    copy.src.layer  = FirstLayer;
    copy.dst.layer  = FirstLayer;
    copy.layerCount = LayerCount;

    apply(dst.host, src.host, copy);
    record(context, dst.image, src.image, copy);

    if (round < kWarmUp) {
      context->flushCommandList(nullptr, 0U);
    }
  }

  passes = countPasses(context) - passes;

  comparison.add(context, src, "a render target after copies from it");
  comparison.add(context, dst, "copies of a render target");
  comparison.add(context, Depth, "the depth buffer of the same render pass");
  context->bindRenderTargets(SwvkRenderTargets(), 0U);
  context.finish();
  comparison.check(checker);

  const bool bCanCopyInline = canCopyInline(context.device(), *src.image, *dst.image);
  checker.check(!bCanCopyInline || passes < kRounds - kWarmUp, "render passes go on after a copy");
}

/// @brief Checks that a copy within a render pass counts as a write
///
/// A second copy to the same place has to wait for the first one, which ends the render pass. One
/// to another place does not.
void checkInlineHazards(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kExtent = {.width = 32U, .height = 32U, .depth = 1U};
  constexpr uint32t    kWarmUp = 3U;

  Recording            context(real.device());
  const Rc<SwvkImage>  Src =
    createImage(context.device(), {.extent = kExtent, .usage = kColorTarget});
  const Rc<SwvkImage> Dst = createImage(context.device(), {.extent = kExtent});

  if (!canCopyInline(context.device(), *Src, *Dst)) {
    return;
  }

  SwvkRenderTargets targets;
  targets.color[0].view = Src->createView(createTarget(*Src, VK_FORMAT_R8G8B8A8_UNORM, 0U, 1U));
  const Rc<SwvkImageView> View = targets.color[0].view;
  context->bindRenderTargets(dakt::move(targets), 0U);

  const auto Clear = [&] -> void {
    context->clearImageView(View,
                            {
    },
                            {.width = 1U, .height = 1U, .depth = 1U},
                            VK_IMAGE_ASPECT_COLOR_BIT,
                            makeClearValue(VkClearColorValue{.float32 = {1.0F, 1.0F, 1.0F, 1.0F}}));
  };

  const auto CopyTo = [&](int32t x) -> void {
    record(context,
           Dst,
           Src,
           {
            .dst        = {.mip = 0U, .layer = 0U, .pos = {.x = x, .y = 0, .z = 0}},
            .src        = {},
            .blocks     = {.width = 4U, .height = 4U, .depth = 1U},
            .layerCount = 1U,
            .aspects    = VK_IMAGE_ASPECT_COLOR_BIT
    });
  };

  for (uint32t i = 0U; i < kWarmUp; i++) {
    Clear();
    CopyTo(0);
    context->flushCommandList(nullptr, 0U);
  }

  const auto Count = [&](int32t second) -> uint64t {
    const uint64t Before = countPasses(context);
    Clear();
    CopyTo(0);
    CopyTo(second);
    Clear();
    return countPasses(context) - Before;
  };

  checker.check(Count(4) == 1U, "copies to different places in one render pass");
  checker.check(Count(0) == 2U, "a copy to the same place waits for the first one");

  context->bindRenderTargets(SwvkRenderTargets(), 0U);
}

void checkBoundTargets(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kExtent = {.width = 32U, .height = 32U, .depth = 1U};

  checkInlineHazards(checker, real);

  for (const VkFormat Format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB}) {
    checkBoundTarget(
      checker, real, Format, {.format = VK_FORMAT_R8G8B8A8_UNORM, .extent = kExtent});
    checkBoundTarget(
      checker, real, Format, {.format = VK_FORMAT_R8G8B8A8_UNORM, .extent = kExtent, .layers = 3U});
  }
}

void checkAll(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kBlockExtent = {.width = 32U, .height = 16U, .depth = 1U};

  // No levels with a part of a block, because of a problem of the layer that
  // tests/real/context_copy_buffer_real_test.cxx describes
  runRandomCopies(checker, real, kBlockExtent);
  checkDepthToColor(checker, real);
  checkMultisampled(checker, real);
  checkPendingClears(checker, real);
  checkBoundTargets(checker, real);
}

void run(test::Checker& checker) {
  constexpr VkExtent3D kBlockExtent = {.width = 28U, .height = 12U, .depth = 1U};

  const auto CheckAll = [&checker](const RealDevice& real) -> void { checkAll(checker, real); };
  const auto CheckPartialBlocks = [&](const RealDevice& real) -> void {
    runRandomCopies(checker, real, kBlockExtent);
  };

  // Every access is checked against the barriers of the context
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  test::real::forEachModel(checker, CheckAll);
  // With layout transitions, which drivers with unified layouts do not need
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.enableUnifiedImageLayouts = False"});
  // With render passes in secondary command buffers
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.tilerMode = True"});
  // With debug names and labels
  test::real::forEachModel(checker, CheckAll, {.debug = "capture"});

  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", nullptr);
  test::real::forEachModel(checker, CheckPartialBlocks);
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
