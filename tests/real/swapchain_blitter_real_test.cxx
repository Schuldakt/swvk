/// @file swapchain_blitter_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Presents images with HUD and cursor on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <hud/hud.hxx>
#include <hud/hud_item.hxx>
#include <hud/hud_memory_details.hxx>
#include <hud/hud_renderer.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_recording.hxx>
#include <support/context_samples.hxx>
#include <support/hidden_window.hxx>
#include <support/present_model.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/swapchain_blitter.hxx>
#include <sync/signal.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operators)
#include <wsi/window.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace present = test::present;
namespace samples = test::samples;

using present::Color;
using present::Pixels;
using samples::SampleIo;
using test::context::Recording;
using test::real::RealDevice;

constexpr VkColorSpaceKHR kSrgb = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
constexpr VkFormat        kBgra = VK_FORMAT_B8G8R8A8_UNORM;

/// @returns Largest value of each component of a format, or 0 if it has none
auto getMaxCodes(VkFormat format) -> Color {
  constexpr float kMax2  = 3.0F;
  constexpr float kMax5  = 31.0F;
  constexpr float kMax6  = 63.0F;
  constexpr float kMax8  = 255.0F;
  constexpr float kMax10 = 1'023.0F;

  switch (format) {
    case VK_FORMAT_R5G6B5_UNORM_PACK16     : return {kMax5, kMax6, kMax5, 0.0F};
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16   : return {kMax5, kMax5, kMax5, 1.0F};
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return {kMax10, kMax10, kMax10, kMax2};
    default                                : return {kMax8, kMax8, kMax8, kMax8};
  }
}

auto isSrgbFormat(VkFormat format) -> bool {
  return lookupFormatInfo(format)->flags.test(SwvkFormatFlag::kColorSpaceSrgb);
}

/// @brief What a swap chain image or back buffer may differ in
struct ImageDesc {
    VkFormat              format     = kBgra;
    VkExtent2D            extent     = {};
    VkSampleCountFlagBits samples    = VK_SAMPLE_COUNT_1_BIT;
    VkColorSpaceKHR       colorSpace = kSrgb;
    /// Whether it can also be cleared and copied outside of render passes
    bool transfer                    = false;
};

/// @brief Creates an image with the usage of a back buffer, which stands in for that of the swap
/// chain too
auto createImage(SwvkDevice& device, const ImageDesc& desc) -> Rc<SwvkImage> {
  SwvkImageCreateInfo info;
  info.format      = desc.format;
  info.sampleCount = desc.samples;
  info.extent      = {.width = desc.extent.width, .height = desc.extent.height, .depth = 1U};
  info.numLayers   = 1U;
  info.mipLevels   = 1U;
  info.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.stages      = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                     | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                     | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  info.access      = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                     | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                     | VK_ACCESS_SHADER_READ_BIT;
  info.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  info.colorSpace  = desc.colorSpace;

  if (desc.transfer) {
    info.usage  |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    info.access |= VK_ACCESS_TRANSFER_WRITE_BIT;
  }

  info.debugName = "Test image";
  return device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

auto createView(SwvkImage& image, VkImageUsageFlagBits usage) -> Rc<SwvkImageView> {
  SwvkImageViewKey key;
  key.viewType   = VK_IMAGE_VIEW_TYPE_2D;
  key.usage      = usage;
  key.format     = image.info().format;
  key.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
  key.mipCount   = 1U;
  key.layerCount = 1U;
  return image.createView(key);
}

auto toPixels(const samples::Contents& contents) -> Pixels {
  const VkExtent3D Extent = contents.extent(0U);
  Pixels           result({.width = Extent.width, .height = Extent.height}, contents.samples());

  for (uint32t y = 0U; y < Extent.height; y++) {
    for (uint32t x = 0U; x < Extent.width; x++) {
      for (uint32t sample = 0U; sample < contents.samples(); sample++) {
        result.at(x, y, sample) =
          contents.at(VK_IMAGE_ASPECT_COLOR_BIT, {.x = x, .y = y, .sample = sample});
      }
    }
  }

  return result;
}

/// @brief Compares an image with the model
/// @param found What was read
/// @param expected What was computed, before it is converted to the format
/// @param format Format of the image
/// @param tolerance Allowed difference, in steps of the format
/// @returns The largest difference, in steps of the format
auto compare(test::Checker&    checker,
             const Pixels&     found,
             const Pixels&     expected,
             VkFormat          format,
             float             tolerance,
             dakt::string_view what) -> float {
  Color      codes     = getMaxCodes(format);
  const bool bSrgb     = isSrgbFormat(format);
  const bool bFloat    = format == VK_FORMAT_R16G16B16A16_SFLOAT;
  float      largest   = 0.0F;
  bool       isPrinted = false;

  for (uint32t y = 0U; y < found.extent().height; y++) {
    for (uint32t x = 0U; x < found.extent().width; x++) {
      Color a = found.at(x, y);
      Color b = expected.at(x, y);

      if (dakt::isnan(b[0U])) {
        continue;
      }

      if (bSrgb) {
        a = present::mapRgb(a, present::toSrgb);
        b = present::mapRgb(b, present::toSrgb);
      }

      for (usize c = 0U; c < a.size(); c++) {
        if (bFloat) {
          // Half precision, so the steps depend on the value
          constexpr float kStepsPerPower = 1'024.0F;
          constexpr float kSmallest      = 0.25F;
          codes[c]                       = kStepsPerPower / dakt::max(b[c], kSmallest);
        }

        const float fExpected   = bFloat ? b[c] : dakt::clamp(b[c], 0.0F, 1.0F);
        const float fDifference = dakt::abs(a[c] - fExpected) * codes[c];
        largest                 = dakt::max(largest, fDifference);

        if (!(fDifference <= tolerance) && !isPrinted) {
          isPrinted = true;
          dakt::cout
            << "  "
            << what
            << ": first difference at "
            << x
            << ", "
            << y
            << ", component "
            << c
            << ": "
            << a[c]
            * codes[c]
            << " instead of "
            << fExpected
            * codes[c]
            << '\n';
        }
      }
    }
  }

  checker.check(!isPrinted, what);
  return largest;
}

/// @brief Source images, a blitter and what is needed to look at the results
class Stage {

  public:
    Stage(test::Checker& checker, const Rc<SwvkDevice>& device)
        : m_checker(&checker)
        , m_device(device)
        , m_io(device)
        , m_blitter(makeRc<SwvkSwapchainBlitter>(device)) {}

    /// The blitter destroys its pipelines
    ~Stage() { m_device->waitForIdle(); }

    Stage(const Stage&)                                  = delete;
    Stage(Stage&&)                                       = delete;
    auto               operator=(const Stage&) -> Stage& = delete;
    auto               operator=(Stage&&) -> Stage&      = delete;

    [[nodiscard]] auto checker() const noexcept -> test::Checker& { return *m_checker; }

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return *m_device; }

    [[nodiscard]] auto blitter() const noexcept -> SwvkSwapchainBlitter& { return *m_blitter; }

    /// @brief Creates the image to present, with a different value in every sample
    void setSource(const ImageDesc& desc) {
      Recording recording(m_device);
      m_source           = createImage(*m_device, desc);
      const auto Pattern = m_io.fill(*recording, m_source);
      const auto Pending = m_io.read(*recording, m_source);
      recording.finish();

      m_source_pixels = toPixels(Pending.get());

      if (desc.format == kBgra) {
        // The others round the pattern
        constexpr float kExact = 0.01F;
        static_cast<void>(compareSamples(m_source_pixels, toPixels(Pattern), kExact));
      }
    }

    /// @returns A frame for the current source and a destination of the given kind
    [[nodiscard]] auto makeFrame(const ImageDesc& dst) const -> present::Frame {
      present::Frame frame;
      frame.source    = m_source_pixels;
      frame.srcRect   = {.offset = {}, .extent = m_source_pixels.extent()};
      frame.srcIsSrgb = isSrgbFormat(m_source->info().format);
      frame.dstExtent = dst.extent;
      frame.dstRect   = {.offset = {}, .extent = dst.extent};
      frame.dstIsSrgb = isSrgbFormat(dst.format);
      frame.dstSpace  = dst.colorSpace;
      return frame;
    }

    /// @brief Presents the source once and reads the result
    [[nodiscard]] auto present(const ImageDesc&      dst,
                               const present::Frame& frame,
                               const Rc<hud::Hud>&   hud = nullptr) -> Pixels {
      Recording           recording(m_device);
      const Rc<SwvkImage> Target = createImage(*m_device, dst);

      record(*recording, Target, frame, hud);

      const auto Pending = m_io.read(*recording, Target);
      recording.finish();
      return toPixels(Pending.get());
    }

    /// @brief Records the present of the source to an image
    void record(SwvkContext&          context,
                const Rc<SwvkImage>&  target,
                const present::Frame& frame,
                const Rc<hud::Hud>&   hud) {
      const auto Clear = dakt::bit_cast<VkClearColorValue>(frame.background);

      m_blitter->present(context.beginExternalRendering(),
                         hud,
                         Clear,
                         createView(*target, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT),
                         frame.dstRect,
                         createView(*m_source, VK_IMAGE_USAGE_SAMPLED_BIT),
                         frame.srcRect);

      // Nobody looks at the layout of swap chain images, so the blitter does not track it
      target->trackLayout(target->getAvailableSubresources(), target->info().layout);
    }

  private:
    test::Checker*           m_checker = nullptr;
    Rc<SwvkDevice>           m_device;
    SampleIo                 m_io;
    Rc<SwvkSwapchainBlitter> m_blitter;

    Rc<SwvkImage>            m_source;
    Pixels                   m_source_pixels;

    [[nodiscard]] auto
    compareSamples(const Pixels& found, const Pixels& expected, float tolerance) const -> bool {
      bool isEqual = true;

      for (uint32t y = 0U; y < found.extent().height; y++) {
        for (uint32t x = 0U; x < found.extent().width; x++) {
          for (uint32t sample = 0U; sample < found.samples(); sample++) {
            for (usize c = 0U; c < 4U; c++) {
              isEqual = isEqual
                        && dakt::abs(found.at(x, y, sample)[c] - expected.at(x, y, sample)[c])
                        <= tolerance;
            }
          }
        }
      }

      m_checker->check(isEqual, "the source has the pattern");
      return isEqual;
    }
};

constexpr VkExtent2D kSourceExtent = {.width = 48U, .height = 32U};

/// Rounding to the format, and the inaccuracy of the shader and the conversion to sRGB
constexpr float kTolerance         = 1.0F;

/// @brief Largest differences, for the output of the test
struct Errors {
    dakt::string_view name;
    float             value = 0.0F;
};

void print(const Errors& errors) {
  dakt::cout << "  " << errors.name << ": off by at most " << errors.value << " steps\n";
}

/// @brief All back buffer formats and sample counts, to all swap chain formats, in the same size
void checkFormats(Stage& stage) {
  constexpr auto kSources = dakt::to_array<VkFormat>({
   kBgra,
   VK_FORMAT_R8G8B8A8_UNORM,
   VK_FORMAT_B8G8R8A8_SRGB,
   VK_FORMAT_A2R10G10B10_UNORM_PACK32,
   VK_FORMAT_A2B10G10R10_UNORM_PACK32,
   VK_FORMAT_A1R5G5B5_UNORM_PACK16,
   VK_FORMAT_R5G6B5_UNORM_PACK16,
  });

  constexpr auto kTargets = dakt::to_array<ImageDesc>({
   {.format = kBgra, .extent = kSourceExtent},
   {.format = VK_FORMAT_R8G8B8A8_UNORM, .extent = kSourceExtent},
   {.format = VK_FORMAT_B8G8R8A8_SRGB, .extent = kSourceExtent},
   {.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32, .extent = kSourceExtent},
   {.format     = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
    .extent     = kSourceExtent,
    .colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT},
   {.format     = VK_FORMAT_R16G16B16A16_SFLOAT,
    .extent     = kSourceExtent,
    .colorSpace = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT},
  });

  Errors         errors   = {.name = "formats"};

  for (const VkFormat Format : kSources) {
    for (const VkSampleCountFlagBits Samples : {VK_SAMPLE_COUNT_1_BIT,
                                                VK_SAMPLE_COUNT_2_BIT,
                                                VK_SAMPLE_COUNT_4_BIT,
                                                VK_SAMPLE_COUNT_8_BIT}) {
      stage.setSource({.format = Format, .extent = kSourceExtent, .samples = Samples});

      for (const ImageDesc& target : kTargets) {
        const present::Frame Frame = stage.makeFrame(target);
        errors.value               = dakt::max(
          errors.value,
          compare(
            stage.checker(),
            stage.present(target, Frame),
            present::drawFrame(Frame),
            target.format,
            kTolerance,
            str::format(
              "present ", Format, " x", static_cast<uint32t>(Samples), " as ", target.format)));
      }
    }
  }

  print(errors);
}

/// @brief Different sizes and rectangles
void checkRects(Stage& stage) {
  struct Case {
      dakt::string_view name;
      VkExtent2D        extent;
      VkRect2D          src;
      VkRect2D          dst;
  };

  constexpr auto  kCases      = dakt::to_array<Case>({
   {                 .name = "twice the size",.extent = {.width = 96U, .height = 64U},.src = {},.dst = {}                                                                                                                                  },
   {                .name = "slightly larger", .extent = {.width = 61U, .height = 43U},                                 .src = {},                                 .dst = {}},
   {               .name = "slightly smaller", .extent = {.width = 37U, .height = 25U},                                 .src = {},                                 .dst = {}},
   {                        .name = "a third", .extent = {.width = 16U, .height = 11U},                                 .src = {},                                 .dst = {}},
   {                          .name = "wider", .extent = {.width = 67U, .height = 32U},                                 .src = {},                                 .dst = {}},
   {                         .name = "taller", .extent = {.width = 48U, .height = 45U},                                 .src = {},                                 .dst = {}},
   {      .name   = "a part at another place",
    .extent = {.width = 64U, .height = 40U},
    .src    = {.offset = {.x = 5, .y = 7}, .extent = {.width = 20U, .height = 12U}},
    .dst    = {.offset = {.x = 30, .y = 3}, .extent = {.width = 20U, .height = 12U}}                                                                                        },
   {.name   = "a larger part that is clipped",
    .extent = {.width = 40U, .height = 30U},
    .src    = {.offset = {.x = 4, .y = 2}, .extent = {.width = 24U, .height = 16U}},
    .dst    = {.offset = {.x = -9, .y = 11}, .extent = {.width = 71U, .height = 37U}}                                                                                       },
   {              .name   = "nothing visible",
    .extent = {.width = 40U, .height = 30U},
    .src    = {.offset = {}, .extent = {.width = 8U, .height = 8U}},
    .dst    = {.offset = {.x = 40, .y = 0}, .extent = {.width = 8U, .height = 8U}}                                                                                          },
  });

  constexpr Color kBackground = {0.2F, 0.4F, 0.6F, 1.0F};
  Errors          errors      = {.name = "rectangles"};

  for (const VkSampleCountFlagBits Samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
    stage.setSource({.extent = kSourceExtent, .samples = Samples});

    for (const Case& entry : kCases) {
      const ImageDesc Target = {.extent = entry.extent};
      present::Frame  frame  = stage.makeFrame(Target);
      frame.background       = kBackground;

      if (entry.src.extent.width != 0U) {
        frame.srcRect = entry.src;
        frame.dstRect = entry.dst;
      }

      errors.value =
        dakt::max(errors.value,
                  compare(stage.checker(),
                          stage.present(Target, frame),
                          present::drawFrame(frame),
                          Target.format,
                          kTolerance,
                          str::format(entry.name, " x", static_cast<uint32t>(Samples))));
    }
  }

  // Without an area, the rectangles stand for the whole images
  const ImageDesc Target   = {.extent = kSourceExtent};
  const auto      Expected = present::drawFrame(stage.makeFrame(Target));
  present::Frame  frame    = stage.makeFrame(Target);
  frame.srcRect            = {
   .offset = {.x = 3, .y = 3},
     .extent = {}
  };
  frame.dstRect = {
   .offset = {.x = 3, .y = 3},
     .extent = {}
  };
  static_cast<void>(compare(stage.checker(),
                            stage.present(Target, frame),
                            Expected,
                            Target.format,
                            kTolerance,
                            "empty rectangles"));

  print(errors);
}

constexpr usize kControlPoints = 256U;

/// @returns Gamma ramps for the blitter, and as the model wants them
auto makeRamp(float red, float green, float blue, usize count = kControlPoints)
  -> dakt::pair<dakt::vector<SwvkGammaCp>, dakt::vector<Color>> {
  constexpr float                                            kMaxWord = 65'535.0F;
  dakt::pair<dakt::vector<SwvkGammaCp>, dakt::vector<Color>> result;

  for (usize i = 0U; i < count; i++) {
    const float fInput = static_cast<float>(i) / static_cast<float>(count - 1U);
    const auto  Word   = [fInput](float power) -> uint16t {
      return static_cast<uint16t>(dakt::pow(fInput, power) * kMaxWord);
    };

    const SwvkGammaCp Point = {.r = Word(red), .g = Word(green), .b = Word(blue), .a = 0U};
    result.first.push_back(Point);
    result.second.push_back({static_cast<float>(Point.r) / kMaxWord,
                             static_cast<float>(Point.g) / kMaxWord,
                             static_cast<float>(Point.b) / kMaxWord,
                             0.0F});
  }

  return result;
}

void checkGamma(Stage& stage) {
  struct Curve {
      dakt::string_view      name;
      dakt::array<float, 3U> powers = {};
  };

  constexpr auto kCurves = dakt::to_array<Curve>({
   {.name = "identity", .powers = {1.0F, 1.0F, 1.0F}},
   {   .name = "curve", .powers = {0.6F, 1.4F, 2.2F}},
  });

  constexpr auto kTargets =
    dakt::to_array<VkFormat>({kBgra, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_A2B10G10R10_UNORM_PACK32});

  // The sampler interpolates with 8 bits, and curves can be steep in the beginning
  constexpr float kGammaTolerance = 1.25F;
  Errors          errors          = {.name = "gamma ramps"};

  for (const VkSampleCountFlagBits Samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
    stage.setSource({.extent = kSourceExtent, .samples = Samples});

    for (const Curve& curve : kCurves) {
      const auto [Points, Model] = makeRamp(curve.powers[0U], curve.powers[1U], curve.powers[2U]);
      stage.blitter().setGammaRamp(Points);

      for (const VkFormat Format : kTargets) {
        const ImageDesc Target = {.format = Format, .extent = kSourceExtent};
        present::Frame  frame  = stage.makeFrame(Target);
        frame.gamma            = Model;

        const Pixels Found     = stage.present(Target, frame);
        errors.value = dakt::max(errors.value,
                                 compare(stage.checker(),
                                         Found,
                                         present::drawFrame(frame),
                                         Format,
                                         kGammaTolerance,
                                         str::format("gamma ramp, ", curve.name, " to ", Format)));

        if (curve.name == "identity" && Format == kBgra && Samples == VK_SAMPLE_COUNT_1_BIT) {
          // The shader does not look at the centers of the control points, so it is only close
          static_cast<void>(compare(
            stage.checker(), Found, frame.source, Format, kGammaTolerance, "identity ramp"));
        }
      }
    }
  }

  // Another number of control points right after that
  constexpr usize kFewPoints = 5U;
  const auto [Points, Model] = makeRamp(2.0F, 1.0F, present::kHalf, kFewPoints);
  const ImageDesc Target     = {.extent = kSourceExtent};
  present::Frame  frame      = stage.makeFrame(Target);
  frame.gamma                = Model;
  stage.blitter().setGammaRamp(Points);
  static_cast<void>(compare(stage.checker(),
                            stage.present(Target, frame),
                            present::drawFrame(frame),
                            kBgra,
                            kGammaTolerance,
                            "short gamma ramp"));

  stage.blitter().setGammaRamp({});

  const present::Frame Frame = stage.makeFrame(Target);
  static_cast<void>(compare(stage.checker(),
                            stage.present(Target, Frame),
                            present::drawFrame(Frame),
                            kBgra,
                            kTolerance,
                            "removed gamma ramp"));

  print(errors);
}

/// @brief A cursor image for the blitter, and as the model wants it
struct CursorImage {
    dakt::vector<dakt::array<uint8t, 4U>> texels;
    Pixels                                pixels;
};

auto makeCursor(VkExtent2D extent) -> CursorImage {
  constexpr uint32t kStepBlue  = 37U;
  constexpr uint32t kStepGreen = 91U;
  constexpr uint32t kStepRed   = 53U;
  constexpr uint32t kStepAlpha = 29U;
  constexpr uint32t kByteMask  = 0xFFU;

  CursorImage       result     = {.texels = {}, .pixels = Pixels(extent, 1U)};

  for (uint32t y = 0U; y < extent.height; y++) {
    for (uint32t x = 0U; x < extent.width; x++) {
      const uint32t Index = (y * extent.width) + x;
      const auto    Byte  = [Index](uint32t step) -> uint8t {
        return static_cast<uint8t>((Index * step) & kByteMask);
      };
      const auto Linear = [](uint8t value) -> float {
        return present::fromSrgb(static_cast<float>(value) / present::kMaxByte);
      };

      const dakt::array<uint8t, 4U> Texel = {
       Byte(kStepBlue), Byte(kStepGreen), Byte(kStepRed), Byte(kStepAlpha)};

      result.texels.push_back(Texel);
      result.pixels.at(x, y) = {Linear(Texel[2U]),
                                Linear(Texel[1U]),
                                Linear(Texel[0U]),
                                static_cast<float>(Texel[3U]) / present::kMaxByte};
    }
  }

  return result;
}

void checkCursor(Stage& stage) {
  struct Case {
      dakt::string_view name;
      VkRect2D          rect;
  };

  // Sizes for which positions in the texture cannot be represented exactly
  constexpr VkExtent2D kCursorExtent    = {.width = 13U, .height = 11U};

  constexpr auto       kCases           = dakt::to_array<Case>({
   {                    .name = "inside",.rect = {.offset = {.x = 7, .y = 9}, .extent = kCursorExtent}                                         },
   {.name = "beyond the top left corner",
    .rect = {.offset = {.x = -4, .y = -6}, .extent = kCursorExtent}                                     },
   {     .name = "beyond the right edge",
    .rect = {.offset = {.x = 41, .y = 12}, .extent = kCursorExtent}                                     },
   { .name = "beyond the left edge only",
    .rect = {.offset = {.x = -5, .y = 14}, .extent = kCursorExtent}                                     },
   {                   .name = "outside", .rect = {.offset = {.x = 60, .y = 9}, .extent = kCursorExtent}},
   {           .name = "without an area",             .rect = {.offset = {.x = 7, .y = 9}, .extent = {}}},
   {                  .name = "enlarged",
    .rect = {.offset = {.x = 3, .y = 2}, .extent = {.width = 29U, .height = 23U}}                       },
  });

  constexpr float      kFilterTolerance = 4.0F;
  // The blend unit has its own precision, and the model rounds its input
  constexpr float   kBlendTolerance     = 2.5F;

  const CursorImage Image               = makeCursor(kCursorExtent);
  Errors            errors              = {.name = "cursor"};
  Errors            scaled              = {.name = "scaled cursor"};

  stage.blitter().setCursorTexture(
    kCursorExtent, VK_FORMAT_B8G8R8A8_SRGB, dakt::as_bytes(dakt::span(Image.texels)));

  for (const VkSampleCountFlagBits Samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
    stage.setSource({.extent = kSourceExtent, .samples = Samples});

    for (const VkFormat Format : {kBgra, VK_FORMAT_B8G8R8A8_SRGB}) {
      for (const Case& entry : kCases) {
        stage.blitter().setCursorPos(entry.rect);

        const ImageDesc       Target = {.format = Format, .extent = kSourceExtent};
        const present::Cursor Cursor = {.texture = Image.pixels, .rect = entry.rect};
        present::Frame        frame  = stage.makeFrame(Target);
        frame.cursor                 = Cursor;

        Pixels     expected          = present::drawFrame(frame);
        const bool bBlended          = !present::needsComposition(frame);

        if (bBlended) {
          present::drawCursor(expected, Cursor);
        }

        const bool bScaled   = entry.rect.extent.width != 0U && Cursor.isScaled();
        Errors&    group     = bScaled ? scaled : errors;
        float      tolerance = bBlended ? kBlendTolerance : kTolerance;

        if (bScaled) {
          tolerance = kFilterTolerance;
        }

        group.value = dakt::max(group.value,
                                compare(stage.checker(),
                                        stage.present(Target, frame),
                                        expected,
                                        Format,
                                        tolerance,
                                        str::format("cursor ", entry.name, " on ", Format)));
      }
    }
  }

  // Not enough data for the texture, so there is none
  stage.blitter().setCursorPos(kCases[0U].rect);
  stage.blitter().setCursorTexture(
    kCursorExtent, VK_FORMAT_B8G8R8A8_SRGB, dakt::as_bytes(dakt::span(Image.texels)).subspan(1U));

  const ImageDesc      Target = {.extent = kSourceExtent};
  const present::Frame Frame  = stage.makeFrame(Target);
  static_cast<void>(compare(stage.checker(),
                            stage.present(Target, Frame),
                            present::drawFrame(Frame),
                            kBgra,
                            kTolerance,
                            "removed cursor"));

  print(errors);
  print(scaled);
}

/// @brief HUD item that draws the text of the test
class TextItem : public hud::HudItem {

  public:
    explicit TextItem(dakt::vector<present::Text> texts)
        : m_texts(dakt::move(texts)) {}

    [[nodiscard]] auto render(const Rc<SwvkCommandList>& /*cmd*/,
                              const hud::HudPipelineKey& /*key*/,
                              hud::HudRenderer& renderer,
                              hud::HudPos       position) -> hud::HudPos override {
      for (const present::Text& text : m_texts) {
        renderer.drawText(text.size, text.pos, text.color, text.text);
      }

      return position;
    }

  private:
    dakt::vector<present::Text> m_texts;
};

/// @brief A HUD with the items of a configuration
auto makeHud(SwvkDevice& device, const char* config) -> Rc<hud::Hud> {
  ::SetEnvironmentVariableA("SWVK_HUD", config);
  Rc<hud::Hud> result = makeRc<hud::Hud>(Rc<SwvkDevice>(&device));
  ::SetEnvironmentVariableA("SWVK_HUD", nullptr);
  return result;
}

constexpr VkExtent2D kHudExtent = {.width = 640U, .height = 360U};

/// @brief Presents the source with text on top
/// @returns The largest difference to the model
auto checkHudFrame(Stage&                          stage,
                   const Rc<hud::Hud>&             hud,
                   dakt::span<const present::Text> texts,
                   VkFormat                        format) -> float {
  // Weights of a linear filter have 8 bits, and the edges are steep
  constexpr float kHudTolerance = 12.0F;

  const ImageDesc Target        = {.format = format, .extent = kHudExtent};
  present::Frame  frame         = stage.makeFrame(Target);

  // Without the HUD
  Pixels others                 = present::drawFrame(frame);
  Pixels covered(kHudExtent, 1U);
  Pixels expected;

  if (present::needsComposition(frame)) {
    frame.hud.emplace(kHudExtent, 1U);
    present::drawText(*frame.hud, hud->options(), texts, &covered);
    expected = present::drawFrame(frame);
  } else {
    expected = others;

    for (uint32t i = 0U; i < kHudExtent.width * kHudExtent.height; i++) {
      Color& pixel = expected.at(i % kHudExtent.width, i / kHudExtent.width);
      pixel        = present::storeSrgb8(pixel);
    }

    present::drawText(expected, hud->options(), texts, &covered);
  }

  // Nothing else may change
  for (uint32t i = 0U; i < kHudExtent.width * kHudExtent.height; i++) {
    const uint32t X = i % kHudExtent.width;
    const uint32t Y = i / kHudExtent.width;
    others.at(X, Y) =
      covered.at(X, Y) != present::kTransparent ? present::kAnything : others.at(X, Y);
  }

  const Pixels Found = stage.present(Target, frame, hud);
  static_cast<void>(
    compare(stage.checker(), Found, others, format, kTolerance, "pixels around the HUD text"));

  return compare(
    stage.checker(), Found, expected, format, kHudTolerance, str::format("HUD text on ", format));
}

void checkHudText(Stage& stage) {
  constexpr auto kTexts = dakt::to_array<present::Text>({
   {.pos = {.x = 8, .y = 24}, .text = "SWVK 0123456789 !\"#$%&'()*+,-./"},
   {.size  = 12U,
    .pos   = {.x = 20, .y = 60},
    .color = 0xFF4040FFU,
    .text  = "abcdefghijklmnopqrstuvwxyz{|}~"},
   {.size  = 14U,
    .pos   = {.x = -300, .y = -20},
    .color = 0x8040FF40U,
    .text  = "ABCDEFGHIJKLMNOPQRSTUVWXYZ[]"},
   {.size = 48U, .pos = {.x = 100, .y = -100}, .color = 0xFFFF8040U, .text = ":;<=>?@^_`"},
  });

  Errors         errors = {.name = "HUD text"};

  for (const char* szConfig : {"text", "text,scale=1.5,opacity=0.5"}) {
    const Rc<hud::Hud> Hud = makeHud(stage.device(), szConfig);
    Hud->addItem<TextItem>("text", -1, dakt::vector<present::Text>(kTexts.begin(), kTexts.end()));

    for (const VkSampleCountFlagBits Samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
      stage.setSource({.extent = kHudExtent, .samples = Samples});

      for (const VkFormat Format : {kBgra, VK_FORMAT_B8G8R8A8_SRGB}) {
        errors.value = dakt::max(errors.value, checkHudFrame(stage, Hud, kTexts, Format));
      }
    }

    stage.device().waitForIdle();
  }

  print(errors);
}

/// @brief A presenter that never presents, for HUD items that ask for the time of a frame
auto makeIdlePresenter(SwvkDevice& device) -> Rc<Presenter> {
  return makeRc<Presenter>(
    Rc<SwvkDevice>(&device),
    Rc<sync::Signal>(),
    PresenterDesc{.deferSurfaceCreation = true},
    [](VkSurfaceKHR* /*surface*/) -> VkResult { return VK_ERROR_INITIALIZATION_FAILED; });
}

/// @returns The part of a line between two colors where a color is, or a negative number if it is
///          not on the line
auto findMix(const Color& found, const dakt::function<Color(float)>& colorAt, float tolerance)
  -> float {
  constexpr int32t kSteps = 128;
  float            result = -1.0F;
  float            best   = tolerance;

  for (int32t i = 0; i <= kSteps; i++) {
    const float fFactor = static_cast<float>(i) / static_cast<float>(kSteps);
    const Color Right   = colorAt(fFactor);
    float       error   = 0.0F;

    for (usize c = 0U; c < 3U; c++) {
      error = dakt::max(error, dakt::abs(found[c] - Right[c]) * present::kMaxByte);
    }

    if (error < best) {
      best   = error;
      result = fFactor;
    }
  }

  return result;
}

/// @brief The graph of the frame times: where it is, and that it only has its two colors
void checkFrameTimes(Stage& stage) {
  constexpr uint32t   kFrames      = 5U;
  constexpr uint32t   kGraphLeft   = 8U;
  constexpr uint32t   kGraphRight  = kGraphLeft + 420U;
  constexpr uint32t   kGraphTop    = kHudExtent.height - 120U;
  constexpr uint32t   kGraphBottom = kGraphTop + 80U;
  constexpr uint32t   kTextTop     = kGraphTop - 24U;
  constexpr float     kMixError    = 3.0F;

  constexpr Color     kLine        = {0.776F, 0.812F, 0.882F, 1.0F};
  constexpr Color     kGround      = {0.0F, 0.0F, 0.0F, 0.75F};

  const Rc<hud::Hud>  Hud          = makeHud(stage.device(), "frametimes");
  const Rc<Presenter> Idle         = makeIdlePresenter(stage.device());

  stage.setSource({.extent = kHudExtent, .samples = VK_SAMPLE_COUNT_4_BIT});

  const ImageDesc      Target = {.extent = kHudExtent};
  const present::Frame Frame  = stage.makeFrame(Target);
  const Pixels         Plain  = present::drawFrame(Frame);
  Pixels               found;

  for (uint32t i = 0U; i < kFrames; i++) {
    Hud->update(*Idle);
    found = stage.present(Target, Frame, Hud);
  }

  Pixels others    = Plain;
  bool   isGraph   = true;
  usize  lineCount = 0U;
  usize  textCount = 0U;

  for (uint32t y = 0U; y < kHudExtent.height; y++) {
    for (uint32t x = 0U; x < kHudExtent.width; x++) {
      if (x >= kGraphLeft && x < kGraphRight && y >= kGraphTop && y < kGraphBottom) {
        // Blended like the HUD image, which has colors that are multiplied with alpha
        const float fMix = findMix(
          found.at(x, y),
          [&](float factor) -> Color {
            const Color Hue    = present::mix(kGround, kLine, factor);
            const Color Stored = present::storeSrgb8(
              {Hue[0U] * Hue[3U], Hue[1U] * Hue[3U], Hue[2U] * Hue[3U], Hue[3U]});
            return present::mapRgb(
              present::mix(present::mapRgb(Plain.at(x, y), present::fromSrgb), Stored, Stored[3U]),
              present::toSrgb);
          },
          kMixError);

        isGraph          = isGraph && fMix >= 0.0F;
        lineCount       += fMix > present::kHalf ? 1U : 0U;
        others.at(x, y)  = present::kAnything;
      } else if (x < kGraphRight && y >= kTextTop && y < kGraphTop) {
        const float fError  = dakt::abs(found.at(x, y)[0U] - Plain.at(x, y)[0U]);
        textCount          += fError * present::kMaxByte > kMixError ? 1U : 0U;
        others.at(x, y)     = present::kAnything;
      }
    }
  }

  stage.checker().check(isGraph, "the graph consists of its line and its background");
  stage.checker().check(lineCount != 0U, "the graph has a line");
  stage.checker().check(textCount != 0U, "there are numbers above the graph");
  static_cast<void>(
    compare(stage.checker(), found, others, kBgra, kTolerance, "pixels around the graph"));
  stage.device().waitForIdle();
}

/// @brief The picture of the memory chunks
void checkAllocations(Stage& stage) {
  using Item                          = hud::HudMemoryDetailsItem;

  constexpr VkExtent2D  kExtent       = {.width = 800U, .height = 600U};
  constexpr hud::HudPos kOrigin       = {.x = -564, .y = -20};
  constexpr uint32t     kFontSize     = 14U;
  constexpr int32t      kHeadlineGap  = 24;
  constexpr int32t      kRowOffset    = 8;
  constexpr int32t      kTextHeight   = 14;
  constexpr float       kHudTolerance = 16.0F;

  const Rc<hud::Hud>    Hud           = makeHud(stage.device(), "allocations");
  const Rc<Presenter>   Idle          = makeIdlePresenter(stage.device());

  stage.setSource({.extent = kExtent});

  // Nothing is allocated in between, so both see the same
  SwvkMemoryAllocationStats            stats;
  const SwvkSharedAllocationCacheStats Cache = stage.device().getMemoryAllocationStats(stats);
  Hud->update(*Idle);

  Pixels                      image(kExtent, 1U);
  dakt::vector<dakt::string>  strings;
  dakt::vector<present::Text> texts;
  hud::HudPos                 pos    = kOrigin;
  usize                       chunks = 0U;

  // The cache line only shows up if the cache was used, which nothing here does
  stage.checker().check(Cache.requestCount == 0U, "nothing uses the allocation cache");

  for (usize i = stats.memoryTypes.size(); i != 0U; i--) {
    const SwvkMemoryTypeStats& type = stats.memoryTypes[i - 1U];

    if (type.chunkCount != 0U) {
      const auto Chunks  = dakt::span(stats.chunks).subspan(type.chunkIndex, type.chunkCount);
      const auto Layout  = Item::arrangeChunks(Chunks, pos.x);
      pos.y             -= Layout.height;

      for (usize j = 0U; j < Chunks.size(); j++) {
        const SwvkMemoryChunkStats& chunk = Chunks[j];
        present::drawChunk(
          image,
          {
           .pos    = {.x = pos.x + Layout.positions[j].x,
                      .y = pos.y + kRowOffset + Layout.positions[j].y},
           .color  = Item::getChunkColor(type.properties.propertyFlags, chunk.mapped),
           .pages  = chunk.pageCount,
           .active = chunk.active,
           .masks  = dakt::span(stats.pageMasks).subspan(chunk.pageMaskOffset)
        });
      }

      strings.push_back(Item::formatHeadline(i - 1U, type, Chunks));
      texts.push_back({.size = kFontSize, .pos = pos, .color = hud::kHudWhite, .text = {}});
      pos.y  -= kHeadlineGap;
      chunks += Chunks.size();
    }
  }

  for (usize i = 0U; i < texts.size(); i++) {
    texts[i].text = strings[i];
  }

  present::drawText(image, Hud->options(), texts, nullptr);

  const ImageDesc Target = {.extent = kExtent};
  present::Frame  frame  = stage.makeFrame(Target);
  frame.hud              = dakt::move(image);

  Errors errors          = {.name = "memory chunks"};
  errors.value           = compare(stage.checker(),
                                   stage.present(Target, frame, Hud),
                                   present::drawFrame(frame),
                                   kBgra,
                                   kHudTolerance,
                                   "picture of the memory chunks");

  stage.checker().check(chunks != 0U && pos.y + kTextHeight < kOrigin.y, "there are chunks");
  stage.device().waitForIdle();
  print(errors);
}

/// @brief Everything at once, with all items, while sizes and settings change between frames that
/// are in flight
void checkFrames(Stage& stage) {
  constexpr uint32t    kFrames       = 48U;
  constexpr uint32t    kGammaPeriod  = 5U;
  constexpr uint32t    kCursorPeriod = 7U;
  constexpr uint32t    kSizePeriod   = 8U;
  constexpr VkExtent2D kLarge        = {.width = 900U, .height = 700U};
  constexpr VkExtent2D kCursorExtent = {.width = 32U, .height = 32U};

  const Rc<hud::Hud>   Hud           = makeHud(stage.device(), "full");
  const Rc<Presenter>  Idle          = makeIdlePresenter(stage.device());
  const CursorImage    Image         = makeCursor(kCursorExtent);
  const auto           Ramp          = makeRamp(0.8F, 1.2F, 1.0F);

  stage.setSource({.extent = kHudExtent, .samples = VK_SAMPLE_COUNT_4_BIT});
  Hud->addItem<hud::HudClientApiItem>("api", 1, dakt::string("D3D9"));

  const Rc<SwvkContext> Context = stage.device().createContext();
  Context->beginRecording(stage.device().createCommandList());

  for (uint32t i = 0U; i < kFrames; i++) {
    const bool bLarge = (i / kSizePeriod) % 2U != 0U;
    const bool bSrgb  = i % 3U == 2U;

    if (i % kGammaPeriod == 0U) {
      stage.blitter().setGammaRamp(i % 2U == 0U ? dakt::span<const SwvkGammaCp>(Ramp.first)
                                                : dakt::span<const SwvkGammaCp>());
    }

    if (i % kCursorPeriod == 0U) {
      stage.blitter().setCursorTexture(
        kCursorExtent, VK_FORMAT_B8G8R8A8_SRGB, dakt::as_bytes(dakt::span(Image.texels)));
    }

    stage.blitter().setCursorPos({
     .offset = {.x = static_cast<int32t>(i), .y = 3},
       .extent = kCursorExtent
    });

    const ImageDesc Target = {.format = bSrgb ? VK_FORMAT_B8G8R8A8_SRGB : kBgra,
                              .extent = bLarge ? kLarge : kHudExtent};

    Hud->update(*Idle);
    stage.record(*Context, createImage(stage.device(), Target), stage.makeFrame(Target), Hud);
    Context->endFrame();
    Context->flushCommandList(nullptr, 0U);
  }

  stage.device().waitForIdle();
  stage.checker().check(stage.device().getDeviceStatus() == VK_SUCCESS, "all frames are drawn");
  stage.blitter().setGammaRamp({});
  stage.blitter().setCursorTexture({}, VK_FORMAT_UNDEFINED, {});
}

/// @brief Renders to a multisampled back buffer and presents it to a window, like the game
void checkWindow(test::Checker& checker, RealDevice& real) {
  constexpr uint64t        kFrames      = 300U;
  constexpr uint64t        kResizeFrame = 150U;
  constexpr uint64t        kLatency     = 3U;
  constexpr uint32t        kColorPeriod = 64U;
  constexpr VkExtent2D     kNewExtent   = {.width = 400U, .height = 300U};

  const Rc<SwvkDevice>&    device       = real.device();
  const test::HiddenWindow Window(kHudExtent);

  {
    const auto Signal        = makeRc<sync::Fence>();
    const auto CreateSurface = [vki    = device->vki(),
                                Handle = Window.handle()](VkSurfaceKHR* surface) -> VkResult {
      return wsi::createSurface(Handle, vki->getLoaderProc(), vki->instance(), surface);
    };

    const Rc<Presenter> Target =
      makeRc<Presenter>(device, Rc<sync::Signal>(Signal), PresenterDesc(), CreateSurface);
    Target->setSurfaceFormat({.format = kBgra, .colorSpace = kSrgb});
    Target->setSurfaceExtent(kHudExtent);
    Target->setSyncInterval(0U);

    const auto         Blitter       = makeRc<SwvkSwapchainBlitter>(device);
    const Rc<hud::Hud> Hud           = makeHud(*device, "full");

    // Without a color space at first, as the front end creates it
    const Rc<SwvkImage>   BackBuffer = createImage(*device,
                                                   {.extent     = kHudExtent,
                                                    .samples    = VK_SAMPLE_COUNT_4_BIT,
                                                    .colorSpace = VK_COLOR_SPACE_MAX_ENUM_KHR,
                                                    .transfer   = true});

    const Rc<SwvkContext> Context    = device->createContext();
    Context->beginRecording(device->createCommandList());
    Context->initImage(BackBuffer, VK_IMAGE_LAYOUT_UNDEFINED);

    const uint32t FirstFrame = device->getCurrentFrameId();
    uint64t       frameId    = 0U;
    uint64t       skipped    = 0U;
    VkExtent3D    extent     = {};
    bool          isValid    = true;

    while (frameId < kFrames && skipped < kFrames) {
      test::HiddenWindow::processMessages();

      if (frameId == kResizeFrame) {
        Window.resize(kNewExtent);
      }

      PresenterSync  sync;
      Rc<SwvkImage>  image;
      const VkResult Status = Target->acquireNextImage(sync, image);

      if (Status < 0 || Status == VK_NOT_READY) {
        isValid  = isValid && Status == VK_NOT_READY;
        skipped += 1U;
        continue;
      }

      frameId += 1U;
      extent   = image->info().extent;

      // The scene
      const float fShade =
        static_cast<float>(frameId % kColorPeriod) / static_cast<float>(kColorPeriod);
      VkClearValue clear = {};
      clear.color = dakt::bit_cast<VkClearColorValue>(Color{fShade, 0.0F, present::kHalf, 1.0F});
      Context->clearRenderTarget(
        {.view = createView(*BackBuffer, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)},
        VK_IMAGE_ASPECT_COLOR_BIT,
        clear,
        0U);

      // What the swap chain of Direct3D 9 does in Present
      Hud->update(*Target);

      if (BackBuffer->info().colorSpace != kSrgb) {
        SwvkImageUsageInfo usage;
        usage.colorSpace = kSrgb;
        checker.check(Context->ensureImageCompatibility(BackBuffer, usage),
                      "the color space of the back buffer can be changed");
      }

      const Rc<SwvkCommandList> List = Context->beginExternalRendering();
      Blitter->present(List,
                       Hud,
                       {},
                       createView(*image, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT),
                       {},
                       createView(*BackBuffer, VK_IMAGE_USAGE_SAMPLED_BIT),
                       {});

      Context->endFrame();
      Context->synchronizeWsi(sync);
      Context->flushCommandList(nullptr, 0U);
      device->presentImage(Target, frameId);

      if (frameId > kLatency) {
        Signal->wait(frameId - kLatency);
      }
    }

    Signal->wait(frameId);
    device->waitForIdle();

    checker.check(isValid && frameId == kFrames, "all frames are presented");
    checker.check(device->getCurrentFrameId() - FirstFrame == kFrames, "number of frames");
    checker.check(device->getDeviceStatus() == VK_SUCCESS, "the device is fine");
    checker.check(BackBuffer->info().colorSpace == kSrgb, "color space of the back buffer");
    checker.check(extent.width == kNewExtent.width && extent.height == kNewExtent.height,
                  "the last image has the new size of the window");
    checker.check(Target->queryPresentTiming().frameId != 0U, "there is a frame rate");
    dakt::cout << "  window: " << frameId << " frames, " << skipped << " skipped\n";

    Target->destroyResources();
  }

  test::checkPresentMessages(checker, real);
}

void checkAll(test::Checker& checker, const RealDevice& real) {
  Stage stage(checker, real.device());
  checkFormats(stage);
  checkRects(stage);
  checkGamma(stage);
  checkCursor(stage);
  checkHudText(stage);
  checkFrameTimes(stage);
  checkAllocations(stage);
  checkFrames(stage);
}

/// @brief What depends on how images are synchronized
void checkSome(test::Checker& checker, const RealDevice& real) {
  Stage stage(checker, real.device());
  checkRects(stage);
  checkGamma(stage);
  checkFrameTimes(stage);
  checkFrames(stage);
}

void run(test::Checker& checker) {
  const auto CheckAll    = [&checker](RealDevice& real) -> void { checkAll(checker, real); };
  const auto CheckSome   = [&checker](RealDevice& real) -> void { checkSome(checker, real); };
  const auto CheckWindow = [&checker](RealDevice& real) -> void { checkWindow(checker, real); };

  // Every access is checked against the barriers of the blitter
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  test::real::forEachModel(checker, CheckAll);
  // With layout transitions, which drivers with unified layouts do not need
  test::real::forEachModel(
    checker, CheckSome, {.config = "swvk.enableUnifiedImageLayouts = False"});
  // With debug labels
  test::real::forEachModel(checker, CheckSome, {.debug = "capture"});

  test::real::forEachModel(checker, CheckWindow);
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
