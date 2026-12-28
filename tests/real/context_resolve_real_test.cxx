/// @file context_resolve_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the resolves of the context on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/context_samples.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/implicit_resolve.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::context {

struct ResolveTestTracker {
    using Type = SwvkImplicitResolveTracker SwvkContext::*;
    friend auto                             memberOf(ResolveTestTracker tag) noexcept -> Type;
};

struct ResolveTestFlush {
    using Type = void (SwvkContext::*)();
    friend auto       memberOf(ResolveTestFlush tag) noexcept -> Type;
};

struct ResolveTestListId {
    using Type = uint64t SwvkContext::*;
    friend auto          memberOf(ResolveTestListId tag) noexcept -> Type;
};

template struct Expose<ResolveTestTracker, &SwvkContext::m_implicit_resolves>;
template struct Expose<ResolveTestFlush, &SwvkContext::flushImplicitResolves>;
template struct Expose<ResolveTestListId, &SwvkContext::m_tracking_id>;

} // namespace test::context

namespace {

using test::real::RealDevice;
using namespace test::samples;
using Access = test::context::Access;
using test::context::ResolveTestFlush;
using test::context::ResolveTestListId;
using test::context::ResolveTestTracker;

constexpr auto kNone             = VK_RESOLVE_MODE_NONE;
constexpr auto kZero             = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
constexpr auto kAverage          = VK_RESOLVE_MODE_AVERAGE_BIT;
constexpr auto kMin              = VK_RESOLVE_MODE_MIN_BIT;
constexpr auto kMax              = VK_RESOLVE_MODE_MAX_BIT;

constexpr auto kFour             = VK_SAMPLE_COUNT_4_BIT;

/// Of an average that is stored with 8 bits, which hardware may round either way
constexpr float kAverageError    = 1.1F / kMaxCode;
/// The same if it was encoded and decoded as sRGB, where steps are larger
constexpr float      kSrgbError  = 0.012F;

constexpr VkExtent3D kFullExtent = {.width = 32U, .height = 16U, .depth = 1U};

[[nodiscard]] auto   isSrgb(VkFormat format) noexcept -> bool {
  return lookupFormatInfo(format)->flags.test(SwvkFormatFlag::kColorSpaceSrgb);
}

/// @returns The first sample of a texel, the smallest, the largest, or the average
[[nodiscard]] auto
reduce(const Contents& source, VkImageAspectFlags aspect, Position at, VkResolveModeFlagBits mode)
  -> Color {
  at.sample    = 0U;
  Color result = source.at(aspect, at);

  if (mode == kZero) {
    return result;
  }

  for (at.sample = 1U; at.sample < source.samples(); at.sample++) {
    const Color& value = source.at(aspect, at);

    for (usize i = 0U; i < result.size(); i++) {
      if (mode == kMin) {
        result[i] = dakt::min(result[i], value[i]);
      } else if (mode == kMax) {
        result[i] = dakt::max(result[i], value[i]);
      } else {
        result[i] += value[i];
      }
    }
  }

  if (mode == kAverage) {
    for (float& component : result) {
      component /= static_cast<float>(source.samples());
    }
  }

  return result;
}

/// @brief How to resolve
struct Modes {
    VkResolveModeFlagBits        color   = kAverage;
    VkResolveModeFlagBits        stencil = kNone;

    [[nodiscard]] constexpr auto of(VkImageAspectFlags aspect) const noexcept
      -> VkResolveModeFlagBits {
      return aspect == kStencil ? stencil : color;
    }
};

/// What the game asks for when it resolves its depth buffer
constexpr Modes    kDepthModes = {.color = kAverage, .stencil = kZero};

[[nodiscard]] auto wholeRegion(const Subject& dst, const Subject& src) -> VkImageResolve {
  return {
   .srcSubresource = {.aspectMask     = src.model.aspects(),
                      .mipLevel       = 0U,
                      .baseArrayLayer = 0U,
                      .layerCount     = src.image->info().numLayers},
   .srcOffset      = {},
   .dstSubresource = {.aspectMask     = dst.model.aspects(),
                      .mipLevel       = 0U,
                      .baseArrayLayer = 0U,
                      .layerCount     = src.image->info().numLayers},
   .dstOffset      = {},
   .extent         = src.image->info().extent,
  };
}

/// @brief Repeats a resolve on the host
void resolveModel(Subject& dst, const Subject& src, const VkImageResolve& region, Modes modes) {
  const VkImageAspectFlags Aspects =
    region.srcSubresource.aspectMask & region.dstSubresource.aspectMask;

  for (const VkImageAspectFlagBits Aspect : kAspects) {
    if ((Aspects & Aspect) == 0U || modes.of(Aspect) == kNone) {
      continue;
    }

    const uint32t Texels = region.extent.width * region.extent.height;

    for (uint32t i = 0U; i < Texels * region.srcSubresource.layerCount; i++) {
      const uint32t  X         = i % region.extent.width;
      const uint32t  Y         = (i % Texels) / region.extent.width;
      const uint32t  Layer     = i / Texels;

      const Position From      = {.x     = static_cast<uint32t>(region.srcOffset.x) + X,
                                  .y     = static_cast<uint32t>(region.srcOffset.y) + Y,
                                  .layer = region.srcSubresource.baseArrayLayer + Layer,
                                  .mip   = region.srcSubresource.mipLevel};
      const Position To        = {.x     = static_cast<uint32t>(region.dstOffset.x) + X,
                                  .y     = static_cast<uint32t>(region.dstOffset.y) + Y,
                                  .layer = region.dstSubresource.baseArrayLayer + Layer,
                                  .mip   = region.dstSubresource.mipLevel};

      dst.model.at(Aspect, To) = reduce(src.model, Aspect, From, modes.of(Aspect));
    }
  }
}

/// @brief Resolves with the context, and on the host
void resolve(const Recording&      context,
             Subject&              dst,
             const Subject&        src,
             const VkImageResolve& region,
             Modes                 modes) {
  context->resolveImage(
    dst.image, src.image, region, dst.image->info().format, modes.color, modes.stencil);
  resolveModel(dst, src, region, modes);
}

[[nodiscard]] auto toleranceOf(VkFormat format) noexcept -> float {
  return isSrgb(format) ? kSrgbError : kAverageError;
}

/// @brief Regions that are resolved, from an image with 2 layers to one with 3 layers and 2 mips
constexpr auto kPartOffset = VkOffset3D{.x = 7, .y = 1, .z = 0};

/// @brief Resolves all kinds of regions between images of one format
void checkRegions(test::Checker&        checker,
                  const RealDevice&     real,
                  SampleIo&             io,
                  VkFormat              format,
                  VkSampleCountFlagBits samples,
                  Modes                 modes) {
  constexpr VkExtent3D kLarge = {.width = 64U, .height = 32U, .depth = 1U};

  Recording            context(real.device());
  const Subject        Src =
    createFilled(io, context, {.format = format, .layers = 2U, .samples = samples});
  Subject same = createFilled(io, context, {.format = format, .layers = 2U});
  Subject larger =
    createFilled(io, context, {.format = format, .extent = kLarge, .layers = 3U, .mips = 2U});

  // Everything
  resolve(context, same, Src, wholeRegion(same, Src), modes);

  // To a mip level, and other layers
  VkImageResolve region                = wholeRegion(larger, Src);
  region.dstSubresource.mipLevel       = 1U;
  region.dstSubresource.baseArrayLayer = 1U;
  resolve(context, larger, Src, region, modes);

  // One layer
  region.srcSubresource.baseArrayLayer = 1U;
  region.srcSubresource.layerCount     = 1U;
  region.dstSubresource.baseArrayLayer = 0U;
  region.dstSubresource.layerCount     = 1U;
  resolve(context, larger, Src, region, modes);

  // A part, to another place
  region.dstSubresource.mipLevel = 0U;
  region.srcOffset               = kPartOffset;
  region.dstOffset               = {.x = kPart.offset.x, .y = kPart.offset.y, .z = 0};
  region.extent = {.width = kPart.extent.width, .height = kPart.extent.height, .depth = 1U};
  resolve(context, larger, Src, region, modes);

  compare(checker, io, context, {&same, &larger, &Src}, "a resolved image", toleranceOf(format));
}

constexpr auto kColorFormats      = dakt::to_array<VkFormat>({
 VK_FORMAT_B8G8R8A8_UNORM,
 VK_FORMAT_R8G8B8A8_UNORM,
 VK_FORMAT_B8G8R8A8_SRGB,
 VK_FORMAT_A2R10G10B10_UNORM_PACK32,
 VK_FORMAT_R16_SFLOAT,
 VK_FORMAT_R16G16B16A16_SFLOAT,
 VK_FORMAT_R32_SFLOAT,
});

/// With and without support by resolve attachments
constexpr auto kDepthStencilModes = dakt::to_array<Modes>({
 kDepthModes,
 {   .color = kZero, .stencil = kZero},
 {.color = kAverage, .stencil = kNone},
 {   .color = kNone, .stencil = kZero},
 {    .color = kMin,  .stencil = kMax},
 {    .color = kMax,  .stencil = kMin},
});

void           checkFormats(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  for (const VkFormat Format : kColorFormats) {
    for (const auto Samples : {VK_SAMPLE_COUNT_2_BIT, kFour, VK_SAMPLE_COUNT_8_BIT}) {
      checkRegions(checker, real, io, Format, Samples, {.color = kAverage});
    }

    for (const VkResolveModeFlagBits Mode : {kZero, kMin, kMax}) {
      checkRegions(checker, real, io, Format, kFour, {.color = Mode});
    }
  }

  for (const Modes& modes : kDepthStencilModes) {
    checkRegions(checker, real, io, kD24S8, kFour, modes);
    checkRegions(checker, real, io, VK_FORMAT_D32_SFLOAT_S8_UINT, kFour, modes);
  }

  for (const auto Samples : {VK_SAMPLE_COUNT_2_BIT, VK_SAMPLE_COUNT_8_BIT}) {
    checkRegions(checker, real, io, kD24S8, Samples, kDepthModes);
  }

  for (const VkFormat Format : {VK_FORMAT_D16_UNORM, VK_FORMAT_D32_SFLOAT}) {
    checkRegions(checker, real, io, Format, kFour, {.color = kAverage});
    checkRegions(checker, real, io, Format, kFour, {.color = kZero});
  }
}

/// @brief Resolves one aspect of images that have two, and does nothing without a mode
void checkAspects(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Recording      context(real.device());
  const Subject  Src     = createFilled(io, context, {.format = kD24S8, .samples = kFour});
  Subject        depth   = createFilled(io, context, {.format = kD24S8});
  Subject        stencil = createFilled(io, context, {.format = kD24S8});
  Subject        none    = createFilled(io, context, {.format = kD24S8});

  VkImageResolve region  = wholeRegion(depth, Src);
  region.srcSubresource.aspectMask = kDepthAspect;
  region.dstSubresource.aspectMask = kDepthAspect;
  resolve(context, depth, Src, region, kDepthModes);
  // There is no stencil in the region
  resolve(context, none, Src, region, {.color = kNone, .stencil = kZero});

  region.srcSubresource.aspectMask = kStencil;
  region.dstSubresource.aspectMask = kStencil;
  resolve(context, stencil, Src, region, {.color = kNone, .stencil = kZero});

  compare(checker, io, context, {&depth, &stencil, &none, &Src}, "one aspect", kAverageError);
}

/// @brief Resolves images whose regular use is another one, such as depth textures
void checkLayouts(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  for (const VkFormat Format : {kD24S8, VK_FORMAT_R8G8B8A8_UNORM}) {
    const bool bDepth = isDepthFormat(Format);

    for (const auto Layout : {bDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                     : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_IMAGE_LAYOUT_GENERAL}) {
      Recording     context(real.device());
      const Subject Src =
        createFilled(io, context, {.format = Format, .samples = kFour, .layout = Layout});
      Subject        dst    = createFilled(io, context, {.format = Format, .layout = Layout});
      Subject        part   = createFilled(io, context, {.format = Format, .layout = Layout});

      VkImageResolve region = wholeRegion(dst, Src);
      resolve(context, dst, Src, region, bDepth ? kDepthModes : Modes{});

      region.extent = {.width = kPart.extent.width, .height = kPart.extent.height, .depth = 1U};
      resolve(context, part, Src, region, bDepth ? kDepthModes : Modes{});

      compare(checker, io, context, {&dst, &part, &Src}, "images for shaders", kAverageError);
    }
  }
}

[[nodiscard]] auto toLinear(float value) -> float {
  constexpr float kLimit  = 0.04045F;
  constexpr float kLinear = 12.92F;
  constexpr float kOffset = 0.055F;
  constexpr float kPower  = 2.4F;

  return value <= kLimit ? value / kLinear
                         : dakt::pow((value + kOffset) / (1.0F + kOffset), kPower);
}

/// @brief Changes the color space of the components that are not alpha
template <typename Fn> void convert(Contents& contents, const Fn& fn) {
  contents.forEach(
    [&fn](VkImageAspectFlags /*aspect*/, const Position& /*at*/, Color& value) -> void {
      for (float& component : dakt::span(value).first(3U)) {
        component = fn(component);
      }
    });
}

/// @brief Resolves images in the sRGB variant of their format, and the other way round
///
/// Comes back to the format of the image at the end. Nvidia's driver 621.47 averages linear light
/// there after a resolve attachment that has asked for it.
void checkColorSpace(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  constexpr dakt::array kFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
  constexpr float       kError   = 0.02F;

  constexpr auto        kCases   = dakt::to_array<dakt::pair<VkFormat, VkFormat>>({
   {kFormats[0U], kFormats[1U]},
   {kFormats[1U], kFormats[0U]},
   {kFormats[0U], kFormats[0U]},
   {kFormats[1U], kFormats[1U]},
  });

  for (const auto& [ImageFormat, ResolveFormat] : kCases) {
    Recording context(real.device());
    Subject   src = createFilled(io, context, {.format = ImageFormat, .samples = kFour}, kFormats);
    Subject   dst = createFilled(io, context, {.format = ImageFormat}, kFormats);
    const VkImageResolve Region = wholeRegion(dst, src);

    context->resolveImage(dst.image, src.image, Region, ResolveFormat, kAverage, kNone);

    // The average is computed with the values that the resolve format gives
    const auto Encode = [](float value) -> float { return encodeSrgb(value); };

    if (ImageFormat == ResolveFormat) {
      resolveModel(dst, src, Region, {});
    } else if (isSrgb(ImageFormat)) {
      convert(src.model, Encode);
      resolveModel(dst, src, Region, {});
      convert(dst.model, toLinear);
    } else {
      convert(src.model, toLinear);
      resolveModel(dst, src, Region, {});
      convert(dst.model, Encode);
    }

    compare(checker, io, context, {&dst}, "a resolve in another color space", kError);
  }
}

/// @brief Resolves to images that cannot be rendered to yet, or never
void checkUsage(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Recording     context(real.device());
  const Subject Src =
    createFilled(io,
                 context,
                 {.samples = kFour,
                  .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT});
  const Subject SrcSrgb =
    createFilled(io,
                 context,
                 {.format  = VK_FORMAT_R8G8B8A8_SRGB,
                  .samples = kFour,
                  .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT});

  const auto Create = [&context](VkFormat format) -> Subject {
    const Rc<SwvkImage> Image =
      createImage(context.device(),
                  {.format = format,
                   .usage  = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                   .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    return {.image = Image, .model = Contents(*Image)};
  };

  Subject texture = Create(kRgba);
  Subject fixed   = Create(kRgba);
  Subject srgb    = Create(VK_FORMAT_R8G8B8A8_SRGB);

  // Gets new storage that can be rendered to
  resolve(context, texture, Src, wholeRegion(texture, Src), {});

  // Those have to keep theirs, so it takes a transfer command
  SwvkImageUsageInfo usage;
  usage.stableGpuAddress = VK_TRUE;
  checker.check(context->ensureImageCompatibility(fixed.image, usage)
                  && context->ensureImageCompatibility(srgb.image, usage),
                "images that stay in their place");

  resolve(context, fixed, Src, wholeRegion(fixed, Src), {});
  resolve(context, srgb, SrcSrgb, wholeRegion(srgb, SrcSrgb), {});

  checker.check((texture.image->info().usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
                  != 0U
                  && (fixed.image->info().usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
                  == 0U,
                "only what can be moved gets more usage");
  compare(checker, io, context, {&texture, &fixed}, "images without the usage", kAverageError);
  compare(checker, io, context, {&srgb}, "an sRGB image without the usage", kSrgbError);
}

/// @brief Clears a whole view on the driver and on the host
void clearWhole(const Recording&   context,
                Subject&           subject,
                const Range&       range,
                VkImageAspectFlags aspects,
                const Value&       value) {
  clearTarget(context, createView(*subject.image, range), aspects, value);
  subject.clear(range, aspects, subject.whole(range), value);
}

/// @brief Resolves images that are about to be cleared
void checkClears(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Sequence       random;
  Recording      context(real.device());
  const Access   Private(*context);

  Subject        color    = createFilled(io, context, {.layers = 2U, .samples = kFour});
  Subject        depth    = createFilled(io, context, {.format = kD24S8, .samples = kFour});
  Subject        other    = createFilled(io, context, {});
  Subject        colorDst = createFilled(io, context, {.layers = 3U, .mips = 2U});
  Subject        depthDst = createFilled(io, context, {.format = kD24S8});

  VkImageResolve region   = wholeRegion(colorDst, color);
  region.srcSubresource.baseArrayLayer = 1U;
  region.srcSubresource.layerCount     = 1U;
  region.dstSubresource.baseArrayLayer = 2U;
  region.dstSubresource.layerCount     = 1U;

  // Three clears wait, one of them for another part of the destination. The resolve becomes a
  // clear with the value of the second one.
  clearWhole(context, colorDst, {.mip = 1U}, kColorAspect, randomValue(random));
  clearWhole(context, color, {.layers = 2U}, kColorAspect, randomValue(random));
  clearWhole(context, other, {}, kColorAspect, randomValue(random));
  resolve(context, colorDst, color, region, {});
  checker.check(Private.clears().size() == 4U, "a resolve of a clear is a clear");
  compare(checker, io, context, {&color, &colorDst, &other}, "a resolved clear");

  // Both aspects, then only the one that is cleared, and then one that is not
  clearWhole(context, depth, {}, kDepthStencil, randomValue(random));
  resolve(context, depthDst, depth, wholeRegion(depthDst, depth), kDepthModes);
  checker.check(Private.clears().size() == 2U, "a resolve of a depth-stencil clear is a clear");
  compare(checker, io, context, {&depth, &depthDst}, "a resolved depth-stencil clear");

  io.refill(*context, depth.image, depth.model);
  clearWhole(context, depth, {}, kDepthAspect, randomValue(random));
  resolve(context, depthDst, depth, wholeRegion(depthDst, depth), kDepthModes);
  compare(
    checker, io, context, {&depth, &depthDst}, "a cleared aspect and another one", kAverageError);

  // Not if only a part is resolved
  const Value Part = randomValue(random);
  io.refill(*context, color.image, color.model);
  clearWhole(context, color, {.layer = 1U}, kColorAspect, Part);
  region.srcOffset = kPartOffset;
  region.dstOffset = {.x = 1, .y = 2, .z = 0};
  region.extent    = {.width = kPart.extent.width, .height = kPart.extent.height, .depth = 1U};
  resolve(context, colorDst, color, region, {});
  checker.check(Private.clears().empty(), "the clear is executed before a partial resolve");
  compare(checker, io, context, {&color, &colorDst}, "a part of a clear", kAverageError);
}

/// @brief Resolves an image that is about to be cleared in another color space
void checkClearFormat(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  constexpr dakt::array kFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};

  Sequence              random;
  Recording             context(real.device());

  Subject src = createFilled(io, context, {.format = kFormats[0U], .samples = kFour}, kFormats);
  Subject dst = createFilled(io, context, {.format = kFormats[0U]}, kFormats);

  SwvkImageViewKey key = createView(*src.image)->info();
  key.format           = kFormats[1U];

  const Value Clear    = randomValue(random);
  clearTarget(context, src.image->createView(key), kColorAspect, Clear);
  src.clear({}, kColorAspect, src.whole({}), Clear);
  convert(src.model, [](float value) -> float { return encodeSrgb(value); });

  resolve(context, dst, src, wholeRegion(dst, src), {});
  compare(checker, io, context, {&src, &dst}, "a clear in another format", kAverageError);
}

/// @brief Resolves what shaders read as an image with one sample
void checkImplicit(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Sequence random;

  for (const VkFormat Format : {VK_FORMAT_R8G8B8A8_UNORM, kD24S8, VK_FORMAT_R16_SFLOAT}) {
    Recording    context(real.device());
    SwvkContext& target  = *context;
    auto&        tracker = target.*memberOf(ResolveTestTracker{});

    Subject src = createFilled(io, context, {.format = Format, .layers = 2U, .samples = kFour});

    SwvkImageViewKey key            = createView(*src.image, {.layer = 1U})->info();
    key.usage                       = VK_IMAGE_USAGE_SAMPLED_BIT;
    key.layout                      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    key.aspects                     = isDepthFormat(Format) ? kDepthAspect : kColorAspect;
    const Rc<SwvkImageView> View    = src.image->createView(key);

    const auto              Resolve = [&]() -> Subject {
      const Rc<SwvkImageView> Resolved =
        tracker.getResolveView(*View, target.*memberOf(ResolveTestListId{}));
      (target.*memberOf(ResolveTestFlush{}))();

      const Rc<SwvkImage> Image(Resolved->image());
      Subject             result           = {.image = Image, .model = Contents(*Image)};

      VkImageResolve      region           = wholeRegion(result, src);
      region.srcSubresource.baseArrayLayer = 1U;
      region.srcSubresource.layerCount     = 1U;
      region.dstSubresource.layerCount     = 1U;
      resolveModel(result, src, region, {.color = kZero, .stencil = kZero});
      return result;
    };

    const Subject First = Resolve();
    checker.check(!tracker.hasPendingResolves(), "nothing is left to resolve");
    compare(checker, io, context, {&First, &src}, "an implicit resolve");

    // Is up to date until the image is written
    checker.check(tracker.getResolveView(*View, target.*memberOf(ResolveTestListId{}))->image()
                    == First.image.ptr()
                    && !tracker.hasPendingResolves(),
                  "not resolved again");

    clearWhole(context, src, {.layers = 2U}, src.model.aspects(), randomValue(random));
    const Subject Second = Resolve();
    compare(checker, io, context, {&Second, &src}, "an implicit resolve after a clear");
  }
}

/// @brief Resolves as the game does in a frame, between draws to a back buffer with 4 samples
///
/// Clears of parts of the targets stand for the draws.
void checkFrame(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  constexpr uint32t kFrames = 3U;
  constexpr uint32t kDraws  = 3U;

  Sequence          random;
  Recording         context(real.device());

  Subject back  = createFilled(io, context, {.format = VK_FORMAT_B8G8R8A8_UNORM, .samples = kFour});
  Subject depth = createFilled(io, context, {.format = kD24S8, .samples = kFour});
  Subject sceneColor = createFilled(
    io,
    context,
    {.format = VK_FORMAT_B8G8R8A8_UNORM, .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
  Subject sceneDepth = createFilled(
    io, context, {.format = kD24S8, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL});
  Subject    present = createFilled(io, context, {.format = VK_FORMAT_B8G8R8A8_UNORM});

  const auto Back    = createView(*back.image);
  const auto Depth   = createView(*depth.image);

  const auto Draw    = [&]() -> void {
    bindTargets(context, Back, Depth);

    for (uint32t i = 0U; i < kDraws; i++) {
      const VkRect2D Rect = {
       .offset = {.x = static_cast<int32t>(random.next(kFullExtent.width)),
                  .y = static_cast<int32t>(random.next(kFullExtent.height / 2U))                             },
       .extent = {                                             .width = 1U, .height = kFullExtent.height / 2U}
      };
      const Value Clear = randomValue(random);

      clearPart(context, Back, kColorAspect, Rect, Clear);
      back.clear({}, kColorAspect, Rect, Clear);
      clearPart(context, Depth, kDepthStencil, Rect, Clear);
      depth.clear({}, kDepthStencil, Rect, Clear);
    }
  };

  for (uint32t frame = 0U; frame < kFrames; frame++) {
    clearWhole(context, back, {}, kColorAspect, randomValue(random));
    clearWhole(context, depth, {}, kDepthStencil, randomValue(random));

    // In the scene
    Draw();
    resolve(context, sceneColor, back, wholeRegion(sceneColor, back), {});
    Draw();
    compare(checker, io, context, {&sceneColor}, "the color of the scene", kAverageError);

    // Depth, and then color
    Draw();
    resolve(context, sceneDepth, depth, wholeRegion(sceneDepth, depth), kDepthModes);
    resolve(context, sceneColor, back, wholeRegion(sceneColor, back), {});
    Draw();
    resolve(context, present, back, wholeRegion(present, back), {});
    context->endFrame();

    compare(checker,
            io,
            context,
            {&sceneColor, &sceneDepth, &present, &back, &depth},
            "a frame",
            kAverageError);
  }
}

/// @brief Checks which resolves are left to the end of the render pass
void checkFolding(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  Sequence     random;
  Recording    context(real.device());
  const Access Private(*context);

  const auto&  properties = context.device().properties().vk12;

  Subject      color      = createFilled(io, context, {.layers = 2U, .samples = kFour});
  Subject     depth = createFilled(io, context, {.format = kD24S8, .layers = 2U, .samples = kFour});
  Subject     colorDst = createFilled(io, context, {.layers = 3U});
  Subject     second   = createFilled(io, context, {.layers = 2U});
  Subject     depthDst = createFilled(io, context, {.format = kD24S8, .layers = 2U});

  const Range Both     = {.layers = 2U};

  const auto  Draw     = [&]() -> void {
    const Value Clear = randomValue(random);
    clearPart(context, createView(*color.image, Both), kColorAspect, kPart, Clear);
    color.clear(Both, kColorAspect, kPart, Clear);
    clearPart(context, createView(*depth.image, Both), kDepthStencil, kPart, Clear);
    depth.clear(Both, kDepthStencil, kPart, Clear);
  };

  // Color targets come first
  const auto IsDeferred = [&Private](uint32t attachment, uint32t layerMask) -> bool {
    return Private.isActive()
           && Private.resolve(attachment).imageView
           != nullptr
           && Private.resolve(attachment).layerMask
           == layerMask;
  };

  bindTargets(context, createView(*color.image, Both), createView(*depth.image, Both));

  // All layers at once
  Draw();
  resolve(context, second, color, wholeRegion(second, color), {});
  checker.check(IsDeferred(0U, 3U), "all layers of a color target");
  Draw();
  checker.check(Private.resolve(0U).imageView == nullptr, "resolved before the next draw");
  compare(checker, io, context, {&color, &second}, "a resolve at the end of a pass", kAverageError);

  // One layer after the other, to another place
  VkImageResolve region                = wholeRegion(colorDst, color);
  region.srcSubresource.layerCount     = 1U;
  region.dstSubresource.layerCount     = 1U;
  region.dstSubresource.baseArrayLayer = 1U;
  Draw();
  resolve(context, colorDst, color, region, {});
  checker.check(IsDeferred(0U, 1U), "the first layer");
  region.srcSubresource.baseArrayLayer = 1U;
  region.dstSubresource.baseArrayLayer = 2U;
  resolve(context, colorDst, color, region, {});
  checker.check(IsDeferred(0U, 3U), "the second layer");

  // Not to two images
  resolve(context, second, color, wholeRegion(second, color), {});
  checker.check(!Private.isActive(), "a second destination ends the pass");
  compare(checker, io, context, {&color, &colorDst, &second}, "single layers", kAverageError);

  // Only one layer, which cannot be a part of the pass
  Draw();
  resolve(context, colorDst, color, region, {});
  checker.check(IsDeferred(0U, 2U), "only the second layer");
  compare(checker, io, context, {&color, &colorDst}, "one of two layers", kAverageError);

  // Not if the layers cannot be mapped
  Draw();
  region.dstSubresource.baseArrayLayer = 0U;
  resolve(context, colorDst, color, region, {});
  checker.check(!Private.isActive(), "layers in another order");
  compare(checker, io, context, {&color, &colorDst}, "layers in another order", kAverageError);

  // A clear that waits is executed before
  Draw();
  const Value Clear = randomValue(random);
  clearWhole(context, depth, Both, kStencil, Clear);
  resolve(context, depthDst, depth, wholeRegion(depthDst, depth), kDepthModes);
  compare(checker, io, context, {&depth, &depthDst}, "a clear and a resolve", kAverageError);

  // The render pass covers only a part of a target that is larger than another one
  constexpr VkExtent3D kLarge = {.width = 64U, .height = 32U, .depth = 1U};
  Subject              large =
    createFilled(io, context, {.format = kD24S8, .extent = kLarge, .layers = 2U, .samples = kFour});
  Subject largeDst  = createFilled(io, context, {.format = kD24S8, .extent = kLarge, .layers = 2U});
  const Value Small = randomValue(random);
  bindTargets(context, createView(*color.image, Both), createView(*large.image, Both));
  clearPart(context, createView(*color.image, Both), kColorAspect, kPart, Small);
  color.clear(Both, kColorAspect, kPart, Small);
  resolve(context, largeDst, large, wholeRegion(largeDst, large), kDepthModes);
  checker.check(!Private.isActive(), "a target that is larger than the pass");
  compare(checker, io, context, {&color, &large, &largeDst}, "a larger target", kAverageError);
  bindTargets(context, createView(*color.image, Both), createView(*depth.image, Both));

  // Depth and stencil, one after the other
  if (properties.independentResolveNone != VK_FALSE) {
    Draw();
    resolve(context,
            depthDst,
            depth,
            wholeRegion(depthDst, depth),
            {.color = kAverage, .stencil = kNone});
    resolve(
      context, depthDst, depth, wholeRegion(depthDst, depth), {.color = kNone, .stencil = kZero});
    checker.check(IsDeferred(1U, 3U), "a depth target");
    compare(checker, io, context, {&depth, &depthDst}, "one aspect after the other", kAverageError);
  }
}

/// @brief Resolves random layers of an image, sometimes only a part of them
void resolveRandom(const Recording& context, Sequence& random, Subject& dst, const Subject& src) {
  Modes          modes  = {.color = random.once(4U) ? kZero : kAverage};
  VkImageResolve region = wholeRegion(dst, src);

  if (isDepthFormat(src.image->info().format)) {
    modes = kDepthStencilModes[random.next(static_cast<uint32t>(kDepthStencilModes.size()))];
  }

  if (random.once(2U)) {
    region.srcSubresource.baseArrayLayer = random.next(2U);
    region.srcSubresource.layerCount     = 1U;
    region.dstSubresource.layerCount     = 1U;
    region.dstSubresource.baseArrayLayer = random.next(3U);
  } else {
    region.dstSubresource.baseArrayLayer = random.next(2U);
  }

  if (random.once(4U)) {
    region.srcOffset = {.x = static_cast<int32t>(random.next(kPart.extent.height)), .y = 1, .z = 0};
    region.dstOffset = {.x = 1, .y = static_cast<int32t>(random.next(3U)), .z = 0};
    region.extent    = {.width = kPart.extent.width, .height = kPart.extent.height, .depth = 1U};
  }

  resolve(context, dst, src, region, modes);
}

/// @brief Clears and resolves random images and repeats it on the host
void checkRandom(test::Checker& checker, const RealDevice& real, SampleIo& io) {
  constexpr uint32t kRounds  = 8U;
  constexpr uint32t kSteps   = 60U;
  constexpr uint32t kActions = 8U;
  constexpr uint32t kImages  = 2U;

  Sequence          random;
  Recording         context(real.device());

  // Color and depth, in turns
  dakt::vector<Subject> sources;
  dakt::vector<Subject> results;

  for (uint32t i = 0U; i < kImages * 2U; i++) {
    const VkFormat Format = i % 2U == 0U ? kRgba : kD24S8;
    sources.push_back(
      createFilled(io, context, {.format = Format, .layers = 2U, .samples = kFour}));
    results.push_back(createFilled(io, context, {.format = Format, .layers = 3U}));
  }

  for (uint32t round = 0U; round < kRounds; round++) {
    for (uint32t step = 0U; step < kSteps; step++) {
      const uint32t            Action = random.next(kActions);
      const uint32t            Kind   = random.next(2U);
      const VkImageAspectFlags Aspects =
        Kind == 0U
          ? kColorAspect
          : kDepthStencilSubsets[random.next(static_cast<uint32t>(kDepthStencilSubsets.size()))];
      const Value   Clear   = randomValue(random);
      const uint32t First   = random.next(kImages) * 2U;
      Subject&      subject = random.once(4U) ? results[First + Kind] : sources[First + Kind];
      const uint32t Layers  = 1U + random.next(2U);
      const Range   Used    = {.layer = random.next(3U - Layers), .layers = Layers};

      if (Action == 0U) {
        clearWhole(context, subject, Used, Aspects, Clear);
      } else if (Action <= 2U) {
        clearPart(context, createView(*subject.image, Used), Aspects, kPart, Clear);
        subject.clear(Used, Aspects, kPart, Clear);
      } else if (Action == 3U) {
        bindTargets(context,
                    createView(*sources[First].image, Used),
                    createView(*sources[First + 1U].image, Used));
      } else {
        resolveRandom(context,
                      random,
                      results[(random.next(kImages) * 2U) + Kind],
                      sources[(random.next(kImages) * 2U) + Kind]);
      }
    }

    dakt::vector<const Subject*> all;

    for (uint32t i = 0U; i < sources.size(); i++) {
      all.insert(all.end(), {&sources[i], &results[i]});
    }

    compare(checker, io, context, all, "contents after random resolves", kAverageError);
  }
}

void checkAll(test::Checker& checker, const RealDevice& real) {

  SampleIo io(real.device());

  checkFormats(checker, real, io);
  checkAspects(checker, real, io);
  checkLayouts(checker, real, io);
  checkColorSpace(checker, real, io);
  checkUsage(checker, real, io);
  checkClears(checker, real, io);
  checkClearFormat(checker, real, io);
  checkImplicit(checker, real, io);
  checkFrame(checker, real, io);
  checkRandom(checker, real, io);

  if (real.device()->perfHints().preferRenderPassOps) {
    checkFolding(checker, real, io);
  }
}

void run(test::Checker& checker) {
  const auto CheckAll = [&checker](const RealDevice& real) -> void { checkAll(checker, real); };

  // Every access is checked against the barriers of the context
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  test::real::forEachModel(checker, CheckAll);
  // With layout transitions, which drivers with unified layouts do not need
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.enableUnifiedImageLayouts = False"});
  // With render passes that can still change until they end
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.tilerMode = True"});
  test::real::forEachModel(
    checker, CheckAll, {.config = "swvk.tilerMode = True;swvk.enableUnifiedImageLayouts = False"});
  // With debug labels
  test::real::forEachModel(checker, CheckAll, {.debug = "capture"});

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
