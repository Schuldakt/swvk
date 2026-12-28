/// @file context_blit_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks blits and mip map generation of the context on the driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <span>
#include <string_view>
#include <utility>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_samples.hxx>
#include <support/real_images.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/util.hxx>
#include <vulkan/loader.hxx>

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
using Offsets                             = dakt::array<VkOffset3D, 2U>;
using Point                               = dakt::array<double, 3U>;
using Texel                               = dakt::array<double, 4U>;

constexpr VkImageUsageFlags  kColorTarget = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
constexpr VkImageUsageFlags  kDepthTarget = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
constexpr VkImageAspectFlags kColorAspect = VK_IMAGE_ASPECT_COLOR_BIT;
constexpr double             kMaxValue    = 255.0;

/// What an X8R8G8B8 surface is seen with
constexpr VkComponentMapping kOpaque      = {
 .r = VK_COMPONENT_SWIZZLE_R,
 .g = VK_COMPONENT_SWIZZLE_G,
 .b = VK_COMPONENT_SWIZZLE_B,
 .a = VK_COMPONENT_SWIZZLE_ONE,
};

auto toLinear(double value) -> double {
  constexpr double kLimit  = 0.04045;
  constexpr double kSlope  = 12.92;
  constexpr double kOffset = 0.055;
  constexpr double kGamma  = 2.4;

  return value <= kLimit ? value / kSlope : dakt::pow((value + kOffset) / (1.0 + kOffset), kGamma);
}

auto toSrgb(double value) -> double {
  constexpr double kLimit  = 0.0031308;
  constexpr double kSlope  = 12.92;
  constexpr double kOffset = 0.055;
  constexpr double kGamma  = 2.4;

  return value <= kLimit ? value * kSlope
                         : ((1.0 + kOffset) * dakt::pow(value, 1.0 / kGamma)) - kOffset;
}

/// @brief One mip level of an image with four 8-bit components, as a sampler sees it
class Level {

  public:
    Level(const HostImage& host, uint32t mip, uint32t layer, bool isSrgb)
        : m_host(&host)
        , m_part(&host.part(kColorAspect, mip, layer))
        , m_srgb(isSrgb) {}

    [[nodiscard]] auto extent() const noexcept -> VkExtent3D { return m_part->extent; }

    /// @returns A texel, with coordinates clamped to the edge
    [[nodiscard]] auto load(double x, double y, double z) const -> Texel {
      const auto Clamp = [](double value, uint32t size) -> uint32t {
        return static_cast<uint32t>(dakt::clamp(value, 0.0, static_cast<double>(size - 1U)));
      };

      const VkExtent3D Size = m_part->extent;
      const auto       Source =
        m_host->at(*m_part, Clamp(x, Size.width), Clamp(y, Size.height), Clamp(z, Size.depth));

      Texel result = {};

      for (usize i = 0U; i < result.size(); i++) {
        result[i] = static_cast<double>(Source[i]) / kMaxValue;

        if (m_srgb && i < 3U) {
          result[i] = toLinear(result[i]);
        }
      }

      return result;
    }

    /// @returns The interpolated value at a position
    [[nodiscard]] auto sample(const Point& pos) const -> Texel {
      constexpr double kHalf    = 0.5;
      constexpr usize  kCorners = 8U;

      Texel            result   = {};

      for (usize corner = 0U; corner < kCorners; corner++) {
        Point  texel  = {};
        double weight = 1.0;

        for (usize axis = 0U; axis < pos.size(); axis++) {
          const double dBase      = dakt::floor(pos[axis] - kHalf);
          const double dFraction  = pos[axis] - kHalf - dBase;
          const bool   bNext      = ((corner >> axis) & 1U) != 0U;
          texel[axis]             = bNext ? dBase + 1.0 : dBase;
          weight                 *= bNext ? dFraction : 1.0 - dFraction;
        }

        const Texel Value = load(texel[0], texel[1], texel[2]);

        for (usize i = 0U; i < result.size(); i++) {
          result[i] += Value[i] * weight;
        }
      }

      return result;
    }

  private:
    const HostImage* m_host = nullptr;
    const Part*      m_part = nullptr;
    bool             m_srgb = false;
};

/// @returns Position in the source for the center of a texel of the destination
auto mapPosition(int32t pixel, int32t dst0, int32t dst1, int32t src0, int32t src1) -> double {
  constexpr double kHalf  = 0.5;
  const double     dScale = static_cast<double>(src1 - src0) / static_cast<double>(dst1 - dst0);
  return static_cast<double>(src0) + ((static_cast<double>(pixel - dst0) + kHalf) * dScale);
}

/// @returns Difference of the largest component, in units of an 8-bit component
auto difference(dakt::span<const uint8t> found, const Texel& expected, bool isSrgb) -> double {
  double result = 0.0;

  for (usize i = 0U; i < expected.size(); i++) {
    const double dValue = isSrgb && i < 3U ? toSrgb(expected[i]) : expected[i];
    result = dakt::max(result, dakt::abs(static_cast<double>(found[i]) - (dValue * kMaxValue)));
  }

  return result;
}

/// @brief Compares a texel with what a filter gives at a position
/// @param tolerance Allowed difference for linear filtering, in units of an 8-bit component
auto isFiltered(dakt::span<const uint8t> found,
                const Level&             source,
                const Point&             pos,
                VkFilter                 filter,
                bool                     isSrgb,
                bool                     isOpaque,
                double                   tolerance) -> bool {
  // Drivers may decode sRGB with a small error
  constexpr double kRounding = 0.6;
  /// Closer than this to the border between two texels, either one is right
  constexpr double kBorder   = 1.0e-3;

  const auto       Check     = [&](Texel expected, double limit) -> bool {
    if (isOpaque) {
      expected[3] = 1.0;
    }

    return difference(found, expected, isSrgb) <= limit;
  };

  if (filter == VK_FILTER_LINEAR) {
    return Check(source.sample(pos), tolerance);
  }

  constexpr usize kCorners = 8U;

  for (usize corner = 0U; corner < kCorners; corner++) {
    const auto At = [&](usize axis) -> double {
      return dakt::floor(pos[axis] + (((corner >> axis) & 1U) != 0U ? kBorder : -kBorder));
    };

    if (Check(source.load(At(0U), At(1U), At(2U)), kRounding)) {
      return true;
    }
  }

  return false;
}

/// @brief A blit between two images
struct Blit {
    dakt::string_view  name;
    VkFormat           dstView    = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormat           srcView    = VK_FORMAT_R8G8B8A8_UNORM;
    VkFilter           filter     = VK_FILTER_NEAREST;
    VkComponentMapping srcSwizzle = {};
    bool               isVolume   = false;
};

auto isSrgbFormat(VkFormat format) -> bool {
  return format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_B8G8R8A8_SRGB;
}

/// @returns A view as the frontend passes it to a blit, for some layers or for a whole volume
auto createBlitView(const Rc<SwvkImage>& image,
                    VkImageUsageFlagBits usage,
                    VkFormat             format,
                    VkImageViewType      type,
                    uint32t              mip,
                    uint32t              firstLayer,
                    uint32t              layerCount,
                    VkComponentMapping   swizzle = {}) -> Rc<SwvkImageView> {
  SwvkImageViewKey key;
  key.viewType      = type;
  key.usage         = usage;
  key.format        = format;
  key.aspects       = image->formatInfo()->aspectMask;
  key.mipIndex      = static_cast<uint8t>(mip);
  key.mipCount      = 1U;
  key.layerIndex    = static_cast<uint16t>(firstLayer);
  key.layerCount    = static_cast<uint16t>(layerCount);
  key.packedSwizzle = SwvkImageViewKey::packSwizzle(swizzle);
  return image->createView(key);
}

/// @returns A range within a size, which is mirrored in half of the cases
auto pickRange(Sequence& random, uint32t size) -> dakt::array<int32t, 2U> {
  const uint32t           Length = 1U + random.next(size);
  const uint32t           Start  = random.next(size - Length + 1U);

  dakt::array<int32t, 2U> result = {static_cast<int32t>(Start),
                                    static_cast<int32t>(Start + Length)};

  if (random.next(2U) == 0U) {
    dakt::swap(result[0], result[1]);
  }

  return result;
}

auto pickOffsets(Sequence& random, VkExtent3D extent, bool wholeDepth) -> Offsets {
  const auto X = pickRange(random, extent.width);
  const auto Y = pickRange(random, extent.height);
  auto       z = dakt::array{0, static_cast<int32t>(extent.depth)};

  if (!wholeDepth) {
    z = pickRange(random, extent.depth);
  } else if (extent.depth > 1U && random.next(2U) == 0U) {
    dakt::swap(z[0], z[1]);
  }

  return {
   VkOffset3D{.x = X[0], .y = Y[0], .z = z[0]},
   VkOffset3D{.x = X[1], .y = Y[1], .z = z[1]},
  };
}

auto isBetween(int32t value, int32t a, int32t b) -> bool {
  return value >= dakt::min(a, b) && value < dakt::max(a, b);
}

/// @brief Where a blit reads and writes
struct BlitArea {
    Offsets dst        = {};
    Offsets src        = {};
    uint32t dstMip     = 0U;
    uint32t srcMip     = 0U;
    uint32t dstLayer   = 0U;
    uint32t srcLayer   = 0U;
    uint32t layerCount = 1U;
};

/// @brief Checks an image after a blit, including what must not have changed
/// @param found Contents after the blit
/// @param before Contents before the blit
/// @returns Whether everything is right. Prints the first difference.
auto checkBlitResult(const HostImage& found,
                     const HostImage& before,
                     const HostImage& src,
                     const Blit&      blit,
                     const BlitArea&  area) -> bool {
  // Filters have weights of 8 bits
  constexpr double kTolerance = 2.0;

  const bool       bOpaque    = blit.srcSwizzle.a == VK_COMPONENT_SWIZZLE_ONE;

  for (const Part& part : found.parts()) {
    const uint32t Layer   = part.subresource.arrayLayer - area.dstLayer;
    const bool    bTarget = part.subresource.mipLevel == area.dstMip && Layer < area.layerCount;
    const Level   Source(src,
                         area.srcMip,
                         bTarget ? area.srcLayer + Layer : area.srcLayer,
                         isSrgbFormat(blit.srcView));

    for (uint32t i = 0U; i < util::flattenImageExtent(part.extent); i++) {
      const uint32t X       = i % part.extent.width;
      const uint32t Y       = i / part.extent.width % part.extent.height;
      const uint32t Z       = i / part.extent.width / part.extent.height;
      const auto    PosX    = static_cast<int32t>(X);
      const auto    PosY    = static_cast<int32t>(Y);
      const auto    PosZ    = static_cast<int32t>(Z);

      const auto    Now     = found.at(part, X, Y, Z);
      bool          correct = false;

      if (bTarget
          && isBetween(PosX, area.dst[0].x, area.dst[1].x)
          && isBetween(PosY, area.dst[0].y, area.dst[1].y)
          && isBetween(PosZ, area.dst[0].z, area.dst[1].z)) {
        const Point Position = {
         mapPosition(PosX, area.dst[0].x, area.dst[1].x, area.src[0].x, area.src[1].x),
         mapPosition(PosY, area.dst[0].y, area.dst[1].y, area.src[0].y, area.src[1].y),
         mapPosition(PosZ, area.dst[0].z, area.dst[1].z, area.src[0].z, area.src[1].z),
        };

        correct = isFiltered(
          Now, Source, Position, blit.filter, isSrgbFormat(blit.dstView), bOpaque, kTolerance);
      } else {
        correct = dakt::ranges::equal(Now, before.at(part, X, Y, Z));
      }

      if (!correct) {
        dakt::cout
          << "  first difference of \""
          << blit.name
          << "\" at "
          << X
          << ", "
          << Y
          << ", "
          << Z
          << ", level "
          << part.subresource.mipLevel
          << ", layer "
          << part.subresource.arrayLayer
          << (bTarget ? "\n" : ", which is not a target\n");
        return false;
      }
    }
  }

  return true;
}

/// @brief Records a blit between random parts of two images
/// @returns What the blit does
auto recordRandomBlit(const Recording& context,
                      Sequence&        random,
                      const Blit&      blit,
                      const TestImage& dst,
                      const TestImage& src) -> BlitArea {
  const bool bDrawn = blit.name.starts_with("drawn");

  BlitArea   area;
  area.dstMip               = random.next(dst.image->info().mipLevels);
  area.srcMip               = random.next(src.image->info().mipLevels);

  const VkExtent3D DstLevel = dst.image->mipLevelExtent(area.dstMip);
  const VkExtent3D SrcLevel = src.image->mipLevelExtent(area.srcMip);

  // Slices that are drawn to are layers of the view
  area.dst                  = pickOffsets(random, DstLevel, !blit.isVolume || bDrawn);
  area.src                  = pickOffsets(random, SrcLevel, !blit.isVolume);

  VkImageViewType srcType   = VK_IMAGE_VIEW_TYPE_3D;
  VkImageViewType dstType   = bDrawn ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_3D;
  uint32t         dstLayers = bDrawn ? DstLevel.depth : 1U;

  if (!blit.isVolume) {
    area.layerCount = 1U + random.next(2U);
    area.dstLayer   = random.next(dst.image->info().numLayers - area.layerCount + 1U);
    area.srcLayer   = random.next(src.image->info().numLayers - area.layerCount + 1U);
    dstLayers       = area.layerCount;
    dstType         = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    srcType         = area.layerCount > 1U ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
  }

  context->blitImageView(createBlitView(dst.image,
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                        blit.dstView,
                                        dstType,
                                        area.dstMip,
                                        area.dstLayer,
                                        dstLayers),
                         area.dst,
                         createBlitView(src.image,
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                        blit.srcView,
                                        srcType,
                                        area.srcMip,
                                        area.srcLayer,
                                        area.layerCount,
                                        blit.srcSwizzle),
                         area.src,
                         blit.filter);
  return area;
}

/// @brief Scales and mirrors random parts of images
void checkBlits(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kDstExtent = {.width = 40U, .height = 26U, .depth = 1U};
  constexpr VkExtent3D kSrcExtent = {.width = 32U, .height = 20U, .depth = 1U};
  constexpr VkExtent3D kDstVolume = {.width = 20U, .height = 14U, .depth = 7U};
  constexpr VkExtent3D kSrcVolume = {.width = 16U, .height = 12U, .depth = 6U};
  constexpr uint32t    kLayers    = 3U;
  constexpr uint32t    kRepeats   = 5U;

  constexpr auto       kBlits     = dakt::to_array<Blit>({
   {.name = "transfer, nearest"},
   {.name = "transfer, linear", .filter = VK_FILTER_LINEAR},
   {.name = "drawn, without alpha", .srcSwizzle = kOpaque},
   {.name = "drawn, without alpha, linear", .filter = VK_FILTER_LINEAR, .srcSwizzle = kOpaque},
   {.name    = "drawn, sRGB to sRGB",
    .dstView = VK_FORMAT_R8G8B8A8_SRGB,
    .srcView = VK_FORMAT_R8G8B8A8_SRGB},
   {.name = "drawn, sRGB to linear", .srcView = VK_FORMAT_R8G8B8A8_SRGB},
   {.name = "transfer, volume", .isVolume = true},
   {.name = "transfer, volume, linear", .filter = VK_FILTER_LINEAR, .isVolume = true},
   {.name = "drawn, volume", .srcSwizzle = kOpaque, .isVolume = true},
   {.name       = "drawn, volume, linear",
    .filter     = VK_FILTER_LINEAR,
    .srcSwizzle = kOpaque,
    .isVolume   = true},
  });

  Recording            context(real.device());
  Sequence             random;

  for (const Blit& blit : kBlits) {
    const VkImageType        Type  = blit.isVolume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    const VkImageCreateFlags Flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

    const TestImage          Src = createRandom(context,
                                                random,
                                                {.format = VK_FORMAT_R8G8B8A8_UNORM,
                                                 .extent = blit.isVolume ? kSrcVolume : kSrcExtent,
                                                 .layers = blit.isVolume ? 1U : kLayers,
                                                 .mips   = 2U,
                                                 .type   = Type,
                                                 .flags  = Flags,
                                                 .viewFormat = VK_FORMAT_R8G8B8A8_SRGB});

    for (uint32t i = 0U; i < kRepeats; i++) {
      // Without the usage and the flags to draw to it, which the context has to add
      const TestImage      Dst    = createRandom(context,
                                                 random,
                                                 {.format = VK_FORMAT_R8G8B8A8_UNORM,
                                                  .extent = blit.isVolume ? kDstVolume : kDstExtent,
                                                  .layers = blit.isVolume ? 1U : kLayers,
                                                  .mips   = 2U,
                                                  .type   = Type,
                                                  .usage  = blit.isVolume ? kColorTarget : 0U});

      const BlitArea       Area   = recordRandomBlit(context, random, blit, Dst, Src);

      const Rc<SwvkBuffer> Result = readImage(context, Dst.image, Dst.host);
      context.finish();

      HostImage found(*Dst.image);
      found.assign(*Result);
      checker.check(checkBlitResult(found, Dst.host, Src.host, blit, Area), blit.name);
    }
  }
}

/// @brief Blits to and from multisampled images
void checkMultisampled(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kExtent = {.width = 16U, .height = 16U, .depth = 1U};
  constexpr Offsets    kWhole  = {
   VkOffset3D{},
   VkOffset3D{.x = 16, .y = 16, .z = 1}
  };
  constexpr Offsets kFlipped = {
   VkOffset3D{ .x = 0, .y = 16, .z = 0},
   VkOffset3D{.x = 16,  .y = 0, .z = 1}
  };
  constexpr uint32t kSamples   = 4U;
  constexpr float   kTolerance = 1.1F / test::samples::kMaxCode;
  constexpr auto    kRgba      = VK_FORMAT_R8G8B8A8_UNORM;

  Recording         context(real.device());
  SampleIo          io(real.device());

  const auto        Create = [&](VkFormat format, VkSampleCountFlagBits samples) -> Rc<SwvkImage> {
    const bool bDepth = format != VK_FORMAT_R8G8B8A8_UNORM;
    return createImage(context.device(),
                       {.format  = format,
                        .extent  = kExtent,
                        .samples = samples,
                        .usage   = bDepth ? kDepthTarget : kColorTarget});
  };

  const auto Run =
    [&](const Rc<SwvkImage>& dst, const Rc<SwvkImage>& src, const Offsets& srcOffsets) -> void {
    const auto View = [](const Rc<SwvkImage>& image, VkImageUsageFlagBits usage) -> auto {
      return createBlitView(image, usage, image->info().format, VK_IMAGE_VIEW_TYPE_2D, 0U, 0U, 1U);
    };

    context->blitImageView(View(dst, VK_IMAGE_USAGE_TRANSFER_DST_BIT),
                           kWhole,
                           View(src, VK_IMAGE_USAGE_TRANSFER_SRC_BIT),
                           srcOffsets,
                           VK_FILTER_NEAREST);
  };

  // Every sample gets the color of the pixel
  const Rc<SwvkImage> Single = Create(VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT);
  const Rc<SwvkImage> Multi  = Create(VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_4_BIT);
  io.fill(*context, Single);
  Run(Multi, Single, kFlipped);

  // The pattern of the first sample, upside down
  const auto Flipped = [](VkImageAspectFlags aspect, const Position& at) -> Color {
    return patternAt(aspect, {.x = at.x, .y = kExtent.height - 1U - at.y});
  };

  const SampleIo::Pending Spread = io.read(*context, Multi);
  context.finish();
  Contents found = Spread.get();
  checker.check(
    matches(found,
            kColorAspect,
            kRgba,
            kTolerance,
            [&Flipped](const Position& at) -> Color { return Flipped(kColorAspect, at); }),
    "a multisampled target");

  // Pixels of the same size get the average of all samples
  io.fill(*context, Multi);
  Run(Single, Multi, kFlipped);

  const SampleIo::Pending Average = io.read(*context, Single);
  context.finish();
  found = Average.get();
  checker.check(matches(found,
                        kColorAspect,
                        kRgba,
                        kTolerance,
                        [](const Position& at) -> Color {
                          Color result = {};

                          for (uint32t i = 0U; i < kSamples; i++) {
                            const Color Sample =
                              patternAt(kColorAspect,
                                        {.x = at.x, .y = kExtent.height - 1U - at.y, .sample = i});

                            for (usize c = 0U; c < result.size(); c++) {
                              result[c] += Sample[c] / static_cast<float>(kSamples);
                            }
                          }

                          return result;
                        }),
                "the average of a multisampled source");

  // What StretchRect does with a depth buffer that is copied to a multisampled one
  for (const VkFormat Format : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D16_UNORM}) {
    const Rc<SwvkImage> Src = Create(Format, VK_SAMPLE_COUNT_1_BIT);
    const Rc<SwvkImage> Dst = Create(Format, VK_SAMPLE_COUNT_4_BIT);
    io.fill(*context, Src);
    io.fill(*context, Dst);
    Run(Dst, Src, kFlipped);

    const SampleIo::Pending Result = io.read(*context, Dst);
    context.finish();
    found = Result.get();

    for (const VkImageAspectFlagBits Aspect : test::samples::kAspects) {
      if ((found.aspects() & Aspect) != 0U) {
        const bool bStencil = Aspect == VK_IMAGE_ASPECT_STENCIL_BIT;
        checker.check(matches(found,
                              Aspect,
                              Format,
                              kTolerance,
                              [&](const Position& at) -> Color {
                                return bStencil ? Color{} : Flipped(Aspect, at);
                              }),
                      bStencil ? "stencil is reset" : "depth of a multisampled target");
      }
    }
  }
}

/// @brief Which mip maps to generate, and how
struct MipCase {
    dakt::string_view name;
    VkFormat          format = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormat          view   = VK_FORMAT_R8G8B8A8_UNORM;
    VkFilter          filter = VK_FILTER_LINEAR;
    VkExtent3D        extent = {.width = 64U, .height = 64U, .depth = 1U};
    uint32t           layers = 3U;
    /// First level of the view, whose levels below it are generated
    uint32t firstMip         = 0U;
    /// Number of levels that the view leaves out at the end
    uint32t skippedMips      = 0U;
    uint32t firstLayer       = 0U;
    /// Allowed difference, in units of an 8-bit component
    double tolerance         = 1.0;
};

/// @brief Checks the levels of an image after some of them were generated
auto checkLevels(const HostImage& found, const HostImage& before, const MipCase& test, uint32t mips)
  -> bool {
  const bool bSrgb = isSrgbFormat(test.view);

  for (const Part& part : found.parts()) {
    const uint32t Mip        = part.subresource.mipLevel;
    const uint32t Layer      = part.subresource.arrayLayer;
    const bool    bGenerated = Mip > test.firstMip && Mip < mips && Layer >= test.firstLayer;

    // Each level against the one above it, which was checked before
    const Level Source(found, bGenerated ? Mip - 1U : Mip, Layer, bSrgb);

    for (uint32t i = 0U; i < util::flattenImageExtent(part.extent); i++) {
      const uint32t X   = i % part.extent.width;
      const uint32t Y   = i / part.extent.width % part.extent.height;
      const uint32t Z   = i / part.extent.width / part.extent.height;

      const auto    Map = [](uint32t pixel, uint32t dst, uint32t src) -> double {
        return mapPosition(
          static_cast<int32t>(pixel), 0, static_cast<int32t>(dst), 0, static_cast<int32t>(src));
      };

      const Point Position = {
       Map(X, part.extent.width, Source.extent().width),
       Map(Y, part.extent.height, Source.extent().height),
       Map(Z, part.extent.depth, Source.extent().depth),
      };

      const bool bCorrect =
        bGenerated
          ? isFiltered(
              found.at(part, X, Y, Z), Source, Position, test.filter, bSrgb, false, test.tolerance)
          : dakt::ranges::equal(found.at(part, X, Y, Z), before.at(part, X, Y, Z));

      if (!bCorrect) {
        dakt::cout
          << "  first difference of \""
          << test.name
          << "\" at "
          << X
          << ", "
          << Y
          << ", "
          << Z
          << ", level "
          << Mip
          << ", layer "
          << Layer
          << (bGenerated ? "\n" : ", which is not a target\n");
        return false;
      }
    }
  }

  return true;
}

void checkMipCase(test::Checker& checker,
                  Recording&     context,
                  Sequence&      random,
                  const MipCase& test) {
  const bool    bVolume = test.extent.depth > 1U;
  const uint32t Mips    = util::computeMipLevelCount(test.extent);
  const uint32t Last    = Mips - test.skippedMips;

  // Slices of volumes can only be drawn to with another flag, which the context has to add
  const VkImageCreateFlags Flags =
    test.view != test.format ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0U;

  const TestImage Image =
    createRandom(context,
                 random,
                 {.format     = test.format,
                  .extent     = test.extent,
                  .layers     = test.layers,
                  .mips       = Mips,
                  .type       = bVolume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
                  .flags      = Flags,
                  .viewFormat = test.view != test.format ? test.view : VK_FORMAT_UNDEFINED});

  SwvkImageViewKey key;
  key.viewType   = bVolume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  key.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
  key.format     = test.view;
  key.aspects    = kColorAspect;
  key.mipIndex   = static_cast<uint8t>(test.firstMip);
  key.mipCount   = static_cast<uint8t>(Last - test.firstMip);
  key.layerIndex = static_cast<uint16t>(test.firstLayer);
  key.layerCount = static_cast<uint16t>(test.layers - test.firstLayer);

  context->generateMipmaps(Image.image->createView(key), test.filter);

  const Rc<SwvkBuffer> Result = readImage(context, Image.image, Image.host);
  context.finish();

  HostImage found(*Image.image);
  found.assign(*Result);
  checker.check(checkLevels(found, Image.host, test, Last), test.name);
}

void checkMipMaps(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kLong   = {.width = 8'192U, .height = 32U, .depth = 1U};
  constexpr VkExtent3D kSquare = {.width = 256U, .height = 256U, .depth = 1U};
  constexpr VkExtent3D kOdd    = {.width = 45U, .height = 27U, .depth = 1U};
  constexpr VkExtent3D kVolume = {.width = 16U, .height = 16U, .depth = 8U};

  // The compute shader does not round its input to 8 bits between the levels
  constexpr double kComputed   = 2.0;
  // Weights of 8 bits
  constexpr double kFiltered   = 2.0;

  Recording        context(real.device());
  Sequence         random;

  for (const MipCase& test : {
        MipCase{.name = "computed", .tolerance = kComputed},
        MipCase{.name        = "computed, some levels and layers",
                .format      = VK_FORMAT_B8G8R8A8_UNORM,
                .view        = VK_FORMAT_B8G8R8A8_UNORM,
                .firstMip    = 2U,
                .skippedMips = 1U,
                .firstLayer  = 1U,
                .tolerance   = kComputed},
        MipCase{.name      = "computed, more levels than one step has",
                .extent    = kSquare,
                .tolerance = kComputed},
        MipCase{
                .name = "computed, two passes", .extent = kLong, .layers = 2U, .tolerance = kComputed},
        MipCase{.name = "transfer, nearest", .filter = VK_FILTER_NEAREST, .extent = kOdd},
        MipCase{.name        = "transfer, some levels and layers",
                .filter      = VK_FILTER_NEAREST,
                .firstMip    = 1U,
                .skippedMips = 2U,
                .firstLayer  = 2U},
        MipCase{
                .name = "transfer, volume", .extent = kVolume, .layers = 1U, .tolerance = kFiltered},
        MipCase{.name = "drawn", .view = VK_FORMAT_R8G8B8A8_SRGB, .tolerance = kFiltered},
        MipCase{.name        = "drawn, some levels and layers",
                .view        = VK_FORMAT_R8G8B8A8_SRGB,
                .extent      = kOdd,
                .firstMip    = 1U,
                .skippedMips = 1U,
                .firstLayer  = 1U,
                .tolerance   = kFiltered},
        MipCase{.name      = "drawn, volume",
                .view      = VK_FORMAT_R8G8B8A8_SRGB,
                .extent    = kVolume,
                .layers    = 1U,
                .tolerance = kFiltered},
  }) {
    checkMipCase(checker, context, random, test);
  }
}

/// @brief Generates mip maps of an image that takes two passes, with several workgroups in the
/// second
///
/// Each quarter of the image has one value, up to the level of 4x2 texels. The last levels are
/// their average, and only right if they are generated after all workgroups are done.
void checkLargeImage(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D              kExtent     = {.width = 16'384U, .height = 8'192U, .depth = 1U};
  constexpr uint32t                 kMips       = 15U;
  constexpr uint32t                 kFirstCheck = 6U;
  constexpr dakt::array<uint8t, 4U> kValues     = {10U, 60U, 120U, 250U};

  // Levels with one row have the average of each half, and the last one that of all values
  constexpr dakt::array<uint8t, 2U> kHalves     = {65U, 155U};
  constexpr uint8t                  kAverage    = 110U;

  const auto                        Expected    = [&](VkExtent3D size) -> Bytes {
    if (size.width == 1U) {
      return {kAverage};
    }

    const usize Half = size.width / 2U;
    Bytes       result(usize{size.width} * size.height);

    for (usize row = 0U; row < size.height; row++) {
      for (usize column = 0U; column < 2U; column++) {
        const usize  Lower = row < size.height / 2U ? 0U : 2U;
        const uint8t Value = size.height == 1U ? kHalves[column] : kValues[Lower + column];
        dakt::ranges::fill(dakt::span(result).subspan(((2U * row) + column) * Half, Half), Value);
      }
    }

    return result;
  };

  Recording           context(real.device());

  const Rc<SwvkImage> Image = createImage(context.device(),
                                          {.format = VK_FORMAT_R8_UNORM,
                                           .extent = kExtent,
                                           .mips   = kMips,
                                           .usage  = VK_IMAGE_USAGE_STORAGE_BIT});

  // The levels below are zero before
  context->initImage(Image, VK_IMAGE_LAYOUT_UNDEFINED);
  context->copyBufferToImage(
    Image,
    {.aspectMask = kColorAspect, .mipLevel = 0U, .baseArrayLayer = 0U, .layerCount = 1U},
    {},
    kExtent,
    createStaging(context.device(), Expected(kExtent)),
    0U,
    0U,
    0U,
    VK_FORMAT_UNDEFINED);

  SwvkImageViewKey key;
  key.viewType   = VK_IMAGE_VIEW_TYPE_2D;
  key.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
  key.format     = VK_FORMAT_R8_UNORM;
  key.aspects    = kColorAspect;
  key.mipCount   = kMips;
  key.layerCount = 1U;
  context->generateMipmaps(Image->createView(key), VK_FILTER_LINEAR);

  dakt::array<Rc<SwvkBuffer>, kMips> results;

  for (uint32t mip = kFirstCheck; mip < kMips; mip++) {
    const VkExtent3D Extent = Image->mipLevelExtent(mip);
    results[mip] = createBuffer(context.device(), util::flattenImageExtent(Extent), kSysmem);
    context->copyImageToBuffer(
      results[mip],
      0U,
      0U,
      0U,
      VK_FORMAT_UNDEFINED,
      Image,
      {.aspectMask = kColorAspect, .mipLevel = mip, .baseArrayLayer = 0U, .layerCount = 1U},
      {},
      Extent);
  }

  context.finish();

  for (uint32t mip = kFirstCheck; mip < kMips; mip++) {
    checker.check(readBytes(*results[mip]) == Expected(Image->mipLevelExtent(mip)),
                  "a level of a large image");
  }
}

/// @brief Generates mip maps of thousands of layers, one after the other
///
/// Each one takes a counter in the scratch memory, which is used up within a single command list.
/// The last level is only written if the counter started at zero, and was not used by another one.
void checkScratchMemory(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D kExtent    = {.width = 128U, .height = 128U, .depth = 1U};
  constexpr uint32t    kMips      = 8U;
  constexpr uint32t    kLayers    = 2'048U;
  constexpr uint32t    kRounds    = 2U;
  constexpr uint32t    kMaxValue8 = 251U;

  const auto           ValueOf    = [](uint32t layer) -> uint8t {
    return static_cast<uint8t>(1U + (layer % kMaxValue8));
  };

  const usize LayerSize = util::flattenImageExtent(kExtent);
  Bytes       base(LayerSize * kLayers);
  Bytes       expected(kLayers);

  for (uint32t layer = 0U; layer < kLayers; layer++) {
    dakt::ranges::fill(dakt::span(base).subspan(layer * LayerSize, LayerSize), ValueOf(layer));
    expected[layer] = ValueOf(layer);
  }

  Recording                       context(real.device());
  const Rc<SwvkBuffer>            Staging = createStaging(context.device(), base);
  dakt::array<Rc<SwvkImage>, 3U>  images;
  dakt::array<Rc<SwvkBuffer>, 3U> results;

  for (uint32t round = 0U; round < kRounds; round++) {
    for (Rc<SwvkImage>& image : images) {
      image = createImage(context.device(),
                          {.format = VK_FORMAT_R8_UNORM,
                           .extent = kExtent,
                           .layers = kLayers,
                           .mips   = kMips,
                           .usage  = VK_IMAGE_USAGE_STORAGE_BIT});

      // The levels below are zero before
      context->initImage(image, VK_IMAGE_LAYOUT_UNDEFINED);
      context->copyBufferToImage(
        image,
        {.aspectMask = kColorAspect, .mipLevel = 0U, .baseArrayLayer = 0U, .layerCount = kLayers},
        {},
        kExtent,
        Staging,
        0U,
        0U,
        0U,
        VK_FORMAT_UNDEFINED);
    }

    for (uint32t i = 0U; i < images.size(); i++) {
      SwvkImageViewKey key;
      key.viewType   = VK_IMAGE_VIEW_TYPE_2D;
      key.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
      key.format     = VK_FORMAT_R8_UNORM;
      key.aspects    = kColorAspect;
      key.mipCount   = kMips;
      key.layerCount = 1U;

      for (uint32t layer = 0U; layer < kLayers; layer++) {
        key.layerIndex = static_cast<uint16t>(layer);
        context->generateMipmaps(images[i]->createView(key), VK_FILTER_LINEAR);
      }

      results[i] = createBuffer(context.device(), kLayers, kSysmem);
      context->copyImageToBuffer(results[i],
                                 0U,
                                 0U,
                                 0U,
                                 VK_FORMAT_UNDEFINED,
                                 images[i],
                                 {.aspectMask     = kColorAspect,
                                  .mipLevel       = kMips - 1U,
                                  .baseArrayLayer = 0U,
                                  .layerCount     = kLayers},
                                 {},
                                 {.width = 1U, .height = 1U, .depth = 1U});
    }

    context.finish();

    for (const Rc<SwvkBuffer>& result : results) {
      checker.check(readBytes(*result) == expected, "the last level of many layers");
    }
  }
}

void checkAll(test::Checker& checker, const RealDevice& real) {
  checkBlits(checker, real);
  checkMultisampled(checker, real);
  checkMipMaps(checker, real);
}

void run(test::Checker& checker) {
  const auto CheckAll = [&checker](const RealDevice& real) -> void { checkAll(checker, real); };

  // Every access is checked against the barriers of the context
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  test::real::forEachModel(checker, CheckAll);
  // With layout transitions, which drivers with unified layouts do not need
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.enableUnifiedImageLayouts = False"});
  // With debug names and labels
  test::real::forEachModel(checker, CheckAll, {.debug = "capture"});

  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", nullptr);

  // Once, since the images take 180 MiB
  RealDevice real(checker);
  checkScratchMemory(checker, real);
  checkLargeImage(checker, real);
  real.finish();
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
