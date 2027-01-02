/// @file ngx_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks DLAA with NVIDIA's runtime, on the driver of the machine
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <concepts>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <ratio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_draw.hxx>
#include <support/context_recording.hxx>
#include <support/context_samples.hxx>
#include <support/context_shaders.hxx>
#include <support/ngx_hooks.hxx>
#include <support/real_images.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/ngx.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/ngx_library.hxx>
#include <swtor-vk/options.hxx>
#include <util/env.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::context::Bytes;
using test::context::Recording;
using test::images::HostImage;
using test::ngx::Activity;
using test::real::Model;
using test::real::RealDevice;
using test::real::SkipError;

using Clock                                   = dakt::chrono::steady_clock;
using Milliseconds                            = dakt::chrono::duration<double, dakt::milli>;

constexpr VkExtent2D kSmall                   = {.width = 640U, .height = 360U};
constexpr VkExtent2D kOther                   = {.width = 512U, .height = 288U};
/// The screen that DLAA is made for
constexpr VkExtent2D        kLarge            = {.width = 3'440U, .height = 1'440U};

constexpr dakt::string_view kLibraryDirectory = SWVK_TESTS_NGX_DLL_DIR;

constexpr float             kCodes            = 255.0F;

constexpr float             kHalf             = 0.5F;
constexpr float             kTwo              = 2.0F;
constexpr uint32t           kMibShift         = 20U;

// The picture

[[nodiscard]] auto wrap(float value, float period) noexcept -> float {
  return value - (period * dakt::floor(value / period));
}

/// @brief A picture with everything that aliases: thin lines, a fine checker and slanted edges
/// @returns Brightness at a point, x to the right and y down
[[nodiscard]] auto shade(float x, float y) noexcept -> float {
  constexpr float kBand       = 40.0F;
  constexpr float kDark       = 0.15F;
  constexpr float kBright     = 0.85F;

  constexpr float kLineSlope  = 0.13F;
  constexpr float kLinePeriod = 9.0F;
  constexpr float kLineWidth  = 0.8F;

  constexpr float kCheckSin   = 0.29F;
  constexpr float kCheckCos   = 0.957F;
  constexpr float kCheckSize  = 6.6F;

  constexpr float kEdgeSlope  = 0.21F;
  constexpr float kEdgePeriod = 34.0F;

  const float     fBand       = wrap(y, 3.0F * kBand);
  bool            bright      = false;

  if (fBand < kBand) {
    bright = wrap(x + (kLineSlope * y), kLinePeriod) < kLineWidth;
  } else if (fBand < kTwo * kBand) {
    const float fU = (kCheckCos * x) + (kCheckSin * y);
    const float fV = (kCheckCos * y) - (kCheckSin * x);
    bright =
      (wrap(fU, kCheckSize) < kCheckSize / kTwo) != (wrap(fV, kCheckSize) < kCheckSize / kTwo);
  } else {
    bright = wrap(y + (kEdgeSlope * x), kEdgePeriod) < kEdgePeriod / kTwo;
  }

  return bright ? kBright : kDark;
}

/// @brief A gray picture, one number from 0 to 1 for each pixel
struct Picture {
    VkExtent2D          extent = {};
    dakt::vector<float> pixels;
};

/// @brief Renders the picture with one sample in the center of each pixel
/// @param offsetX, offsetY How far the picture is moved to the right and down
[[nodiscard]] auto render(VkExtent2D extent, float offsetX, float offsetY) -> Picture {
  constexpr float kCenter = 0.5F;

  Picture         result  = {.extent = extent, .pixels = {}};
  result.pixels.reserve(usize{extent.width} * extent.height);

  for (uint32t y = 0U; y < extent.height; y++) {
    for (uint32t x = 0U; x < extent.width; x++) {
      result.pixels.push_back(shade(static_cast<float>(x) + kCenter - offsetX,
                                    static_cast<float>(y) + kCenter - offsetY));
    }
  }

  return result;
}

/// @brief Renders the picture as it should be, with many samples for each pixel
[[nodiscard]] auto renderSmooth(VkExtent2D extent, float offsetX, float offsetY) -> Picture {
  constexpr uint32t kGrid = 8U;

  Picture           result;

  for (uint32t i = 0U; i < kGrid * kGrid; i++) {
    const auto Position = [](uint32t index) -> float {
      return ((static_cast<float>(index) + kHalf) / static_cast<float>(kGrid)) - kHalf;
    };

    const Picture Part =
      render(extent, offsetX + Position(i % kGrid), offsetY + Position(i / kGrid));

    if (result.pixels.empty()) {
      result = {.extent = extent, .pixels = dakt::vector<float>(Part.pixels.size())};
    }

    dakt::ranges::transform(
      result.pixels, Part.pixels, result.pixels.begin(), [](float sum, float value) -> float {
        return sum + (value / static_cast<float>(kGrid * kGrid));
      });
  }

  return result;
}

/// @returns Root of the mean squared difference in steps of 1/255, without the border
[[nodiscard]] auto difference(const Picture& a, const Picture& b) -> double {
  constexpr uint32t kBorder = 24U;

  double            sum     = 0.0;
  uint32t           count   = 0U;

  for (uint32t y = kBorder; y < a.extent.height - kBorder; y++) {
    for (uint32t x = kBorder; x < a.extent.width - kBorder; x++) {
      const usize  Index   = (usize{y} * a.extent.width) + x;
      const double dDelta  = double{a.pixels[Index]} - double{b.pixels[Index]};
      sum                 += dDelta * dDelta;
      count               += 1U;
    }
  }

  return dakt::sqrt(sum / count) * double{kCodes};
}

/// @brief Renders a soft pattern that has no aliasing, so that its position can be measured
[[nodiscard]] auto renderWaves(VkExtent2D extent, float offsetX, float offsetY) -> Picture {
  constexpr float kStep   = 0.41F;
  constexpr float kHeight = 0.2F;
  constexpr float kMiddle = 0.5F;

  Picture         result  = {.extent = extent, .pixels = {}};
  result.pixels.reserve(usize{extent.width} * extent.height);

  for (uint32t y = 0U; y < extent.height; y++) {
    for (uint32t x = 0U; x < extent.width; x++) {
      result.pixels.push_back(kMiddle
                              + (kHeight * dakt::sin(kStep * (static_cast<float>(x) - offsetX)))
                              + (kHeight * dakt::sin(kStep * (static_cast<float>(y) - offsetY))));
    }
  }

  return result;
}

/// @returns By how much the soft pattern is moved, in steps of 0.05 pixels up to 1
[[nodiscard]] auto findShift(const Picture& picture, bool isVertical) -> float {
  constexpr int32t kSteps = 20;

  float            best   = 0.0F;
  auto             least  = double{kCodes};

  for (int32t i = -kSteps; i <= kSteps; i++) {
    const auto   Shift  = static_cast<float>(i) / static_cast<float>(kSteps);
    const double dError = difference(
      picture, renderWaves(picture.extent, isVertical ? 0.0F : Shift, isVertical ? Shift : 0.0F));

    if (dError < least) {
      least = dError;
      best  = Shift;
    }
  }

  return best;
}

/// @returns Number @p index of the Halton sequence, from 0 to 1
[[nodiscard]] auto halton(uint32t index, uint32t base) noexcept -> float {
  float result = 0.0F;
  float factor = 1.0F;

  for (; index > 0U; index /= base) {
    factor /= static_cast<float>(base);
    result += factor * static_cast<float>(index % base);
  }

  return result;
}

struct Offset {
    float x = 0.0F;
    float y = 0.0F;
};

/// @returns By how much the picture of a frame is moved
[[nodiscard]] auto jitterOf(uint32t frame) noexcept -> Offset {
  constexpr uint32t kPhases = 16U;
  const uint32t     Index   = (frame % kPhases) + 1U;
  return {.x = halton(Index, 2U) - kHalf, .y = halton(Index, 3U) - kHalf};
}

// NGX

/// @brief Tells the messages of the validation layer that NGX causes from ours
///
/// The rule of all tests is that any message is an error. NGX is code of others that calls Vulkan
/// as well, so there are two kinds:
///
/// - Raised while a call of NGX runs, on whatever thread: listed under the name of that call, but
/// an
///   error all the same. There is no list of exceptions.
/// - Raised at any other time: ours, and an error as in every test.
class NgxMessages {

  public:
    NgxMessages(test::Checker& checker, RealDevice& real)
        : m_checker(&checker)
        , m_real(&real) {}

    void around(dakt::string_view call, bool isAfter) {
      if (!isAfter) {
        m_real->checkMessages(dakt::format("not calling NGX, before {}", call));
        return;
      }

      for (const dakt::string& message : m_real->takeMessages()) {
        const dakt::string Key =
          dakt::format("{}: {}", call, message.substr(0U, message.find(": ")));

        if (m_seen[Key]++ == 0U) {
          dakt::cout << "  MESSAGE OF NGX in " << call << ": " << message << '\n';
        }

        m_checker->check(false, "a message of NGX");
      }
    }

    void print() const {
      dakt::cout << "  kinds of validation messages of NGX: " << m_seen.size() << '\n';

      for (const auto& [Key, Count] : m_seen) {
        dakt::cout << "    " << Count << " times " << Key << '\n';
      }
    }

  private:
    test::Checker*                   m_checker;
    RealDevice*                      m_real;
    dakt::map<dakt::string, uint32t> m_seen;
};

void print(dakt::string_view name, const Activity& activity) {
  dakt::cout << "  Vulkan calls of NGX in " << name << ":";

  for (usize i = 0U; i < activity.calls.size(); i++) {
    if (activity.calls[i] != 0U) {
      dakt::cout << ' ' << test::ngx::nameOf(i) << " x" << activity.calls[i];
    }
  }

  dakt::cout << "; " << (activity.allocated >> kMibShift) << " MiB allocated\n";

  dakt::cout << "    views:";

  for (const VkImageView View : activity.views) {
    dakt::cout << ' ' << View;
  }

  dakt::cout << '\n';

  for (const test::ngx::ImageBarrier& barrier : activity.imageBarriers) {
    dakt::cout
      << "    image barrier "
      << barrier.image
      << ": layout "
      << barrier.oldLayout
      << " -> "
      << barrier.newLayout
      << '\n';
  }
}

/// @brief The images for NGX and what goes into them
class Stage {

  public:
    Stage(const Rc<SwvkDevice>& device,
          VkExtent2D            extent,
          VkFormat              depthFormat = VK_FORMAT_R32_SFLOAT)
        : m_extent(extent)
        , m_color(create(*device, VK_FORMAT_B8G8R8A8_UNORM))
        , m_depth(create(*device, depthFormat))
        , m_motion(create(*device, VK_FORMAT_R16G16_SFLOAT))
        , m_output(create(*device, VK_FORMAT_R8G8B8A8_UNORM)) {}

    [[nodiscard]] auto extent() const noexcept -> VkExtent2D { return m_extent; }

    [[nodiscard]] auto inputs() const -> SwvkNgxInputs {
      return {
       .color         = m_color,
       .depth         = m_depth,
       .motionVectors = m_motion,
       .output        = m_output,
      };
    }

    void setColor(const Recording& context, const Picture& picture) const {
      HostImage   host(*m_color);
      const auto& part = host.parts().front();

      for (uint32t y = 0U; y < m_extent.height; y++) {
        for (uint32t x = 0U; x < m_extent.width; x++) {
          const float fValue = picture.pixels[(usize{y} * m_extent.width) + x];
          dakt::ranges::fill(host.at(part, x, y, 0U),
                             static_cast<uint8t>(dakt::lround(fValue * kCodes)));
        }
      }

      test::images::writeImage(context, m_color, host);
    }

    /// @brief Sets all vectors to the same one
    void setMotion(const Recording& context, Offset motion) const {
      setMotion(context, [motion](uint32t, uint32t) -> Offset { return motion; });
    }

    /// @brief Sets the vector of each pixel
    template <dakt::invocable<uint32t, uint32t> Fn>
    void setMotion(const Recording& context, const Fn& motion) const {
      constexpr float kUnit = 1'024.0F;

      // Normal numbers of 16 bits, or 0
      const auto ToHalf     = [](float value) -> uint16t {
        constexpr int     kBias     = 15;
        constexpr int     kMantissa = 10;
        constexpr uint32t kSign     = 0x8000U;

        if (value == 0.0F) {
          return 0U;
        }

        const int  iExponent = dakt::ilogb(value);
        const auto Mantissa  = static_cast<uint32t>(
          dakt::lround((dakt::scalbn(dakt::fabs(value), -iExponent) - 1.0F) * kUnit));
        return static_cast<uint16t>((value < 0.0F ? kSign : 0U)
                                    | (static_cast<uint32t>(iExponent + kBias) << kMantissa)
                                    | Mantissa);
      };

      fill(context, m_motion, [&](dakt::span<uint8t> texel, uint32t x, uint32t y) -> void {
        const Offset                   Motion = motion(x, y);
        const dakt::array<uint16t, 2U> Texel  = {ToHalf(Motion.x), ToHalf(Motion.y)};
        dakt::memcpy(texel.data(), Texel.data(), sizeof(Texel));
      });
    }

    /// @brief Fills the depth, for floats and for 24 bits
    template <typename Fn> void setDepth(const Recording& context, const Fn& depth) const {
      const bool bInteger = m_depth->info().format == VK_FORMAT_D24_UNORM_S8_UINT;

      fill(context, m_depth, [&](dakt::span<uint8t> texel, uint32t x, uint32t y) -> void {
        constexpr float kMaxDepth24 = 16'777'215.0F;

        const float     fDepth      = depth(x, y);
        const auto      Integer     = static_cast<uint32t>(fDepth * kMaxDepth24);

        if (texel.size() == sizeof(fDepth)) {
          dakt::memcpy(
            texel.data(), bInteger ? static_cast<const void*>(&Integer) : &fDepth, sizeof(fDepth));
        }
      });
    }

    [[nodiscard]] auto readOutput(Recording& context) const -> Picture {
      HostImage            host(*m_output);
      const Rc<SwvkBuffer> Buffer = test::images::readImage(context, m_output, host);
      context.finish();
      host.assign(*Buffer);

      Picture     result = {.extent = m_extent, .pixels = {}};
      const auto& part   = host.parts().front();

      for (uint32t y = 0U; y < m_extent.height; y++) {
        for (uint32t x = 0U; x < m_extent.width; x++) {
          result.pixels.push_back(static_cast<float>(host.at(part, x, y, 0U).front()) / kCodes);
        }
      }

      return result;
    }

  private:
    VkExtent2D         m_extent;
    Rc<SwvkImage>      m_color;
    Rc<SwvkImage>      m_depth;
    Rc<SwvkImage>      m_motion;
    Rc<SwvkImage>      m_output;

    [[nodiscard]] auto create(SwvkDevice& device, VkFormat format) const -> Rc<SwvkImage> {
      return test::images::createImage(
        device,
        {
         .format = format,
         .extent = {.width = m_extent.width, .height = m_extent.height, .depth = 1U}
      });
    }

    template <typename Fn>
    static void fill(const Recording& context, const Rc<SwvkImage>& image, const Fn& fn) {
      HostImage host(*image);

      for (const auto& part : host.parts()) {
        for (uint32t y = 0U; y < part.extent.height; y++) {
          for (uint32t x = 0U; x < part.extent.width; x++) {
            fn(host.at(part, x, y, 0U), x, y);
          }
        }
      }

      test::images::writeImage(context, image, host);
    }
};

/// @brief How a sequence is rendered, and what NGX is told about it
struct Sequence {
    dakt::string_view name;
    /// Movement of the picture for each frame, in pixels
    Offset pan        = {};
    /// Factors for the jitter that NGX is told
    Offset jitterSign = {.x = 1.0F, .y = 1.0F};
    /// Factors for the vectors. 1 means from the current frame to the previous one.
    float motionSign  = 1.0F;
    bool  isJittered  = true;
};

struct Quality {
    /// Difference of the last frame from the right picture
    double error   = 0.0;
    /// Difference between the last two frames, only without movement
    double flicker = 0.0;
};

/// @brief NGX on one device
class Fixture {

  public:
    Fixture(test::Checker& checker, RealDevice& real, Recording& context, SwvkNgx& ngx) noexcept
        : m_checker(&checker)
        , m_real(&real)
        , m_context(&context)
        , m_ngx(&ngx) {}

    [[nodiscard]] auto checker() const noexcept -> test::Checker& { return *m_checker; }

    [[nodiscard]] auto real() const noexcept -> RealDevice& { return *m_real; }

    [[nodiscard]] auto context() const noexcept -> Recording& { return *m_context; }

    [[nodiscard]] auto ngx() const noexcept -> SwvkNgx& { return *m_ngx; }

  private:
    test::Checker* m_checker;
    RealDevice*    m_real;
    Recording*     m_context;
    SwvkNgx*       m_ngx;
};

[[nodiscard]] auto runSequence(const Fixture& fixture, const Stage& stage, const Sequence& sequence)
  -> Quality {
  constexpr uint32t kFrames  = 64U;

  const VkExtent2D  Extent   = stage.extent();
  bool              succeeds = true;
  Picture           previous;
  Quality           result;

  stage.setDepth(fixture.context(), [](uint32t, uint32t) -> float { return kHalf; });
  stage.setMotion(
    fixture.context(),
    {.x = -sequence.pan.x * sequence.motionSign, .y = -sequence.pan.y * sequence.motionSign});

  for (uint32t frame = 0U; frame < kFrames; frame++) {
    const Offset Jitter = sequence.isJittered ? jitterOf(frame) : Offset{};
    const Offset Moved  = {.x = sequence.pan.x * static_cast<float>(frame),
                           .y = sequence.pan.y * static_cast<float>(frame)};

    stage.setColor(fixture.context(), render(Extent, Moved.x + Jitter.x, Moved.y + Jitter.y));

    SwvkNgxInputs inputs = stage.inputs();
    inputs.jitterX       = Jitter.x * sequence.jitterSign.x;
    inputs.jitterY       = Jitter.y * sequence.jitterSign.y;
    inputs.reset         = frame == 0U;
    succeeds = fixture.ngx().evaluate(*fixture.context(), inputs).has_value() && succeeds;

    if (frame + 2U >= kFrames) {
      Picture current = stage.readOutput(fixture.context());

      if (previous.pixels.empty()) {
        previous = dakt::move(current);
      } else {
        result.error   = difference(current, renderSmooth(Extent, Moved.x, Moved.y));
        result.flicker = difference(current, previous);
      }
    } else {
      fixture.context().finish();
    }
  }

  fixture.checker().check(succeeds, sequence.name);
  dakt::cout << dakt::format("  {:<44} error {:6.2f}  difference to the frame before {:6.2f}\n",
                             sequence.name,
                             result.error,
                             result.flicker);
  return result;
}

/// @brief Moves the picture by the same amount in all frames, and looks where NGX puts it
///
/// NGX undoes the jitter it is told. With the right sign the pattern is where it would be without
/// jitter, and with the wrong one it is twice as far away.
void checkShift(const Fixture& fixture, const Stage& stage) {
  constexpr float   kJitter    = 0.4F;
  constexpr float   kTolerance = 0.1F;
  constexpr uint32t kFrames    = 16U;

  for (const bool bVertical : {false, true}) {
    for (const float fSign : {1.0F, -1.0F, 0.0F}) {
      const Offset Moved = {.x = bVertical ? 0.0F : kJitter, .y = bVertical ? kJitter : 0.0F};

      stage.setMotion(fixture.context(), Offset{});
      stage.setColor(fixture.context(), renderWaves(stage.extent(), Moved.x, Moved.y));

      bool succeeds = true;

      for (uint32t frame = 0U; frame < kFrames; frame++) {
        SwvkNgxInputs inputs = stage.inputs();
        inputs.jitterX       = Moved.x * fSign;
        inputs.jitterY       = Moved.y * fSign;
        inputs.reset         = frame == 0U;
        succeeds = fixture.ngx().evaluate(*fixture.context(), inputs).has_value() && succeeds;
      }

      const float fShift = findShift(stage.readOutput(fixture.context()), bVertical);
      dakt::cout << dakt::format(
        "  moved by {:.1f} {}, NGX is told {:+.1f}: the output is at {:+.2f}\n",
        kJitter,
        bVertical ? "down" : "right",
        kJitter * fSign,
        fShift);
      fixture.checker().check(succeeds, "evaluations with a constant jitter");
      fixture.checker().check((dakt::fabs(fShift) < kTolerance) == (fSign > 0.0F),
                              "only the right sign undoes the jitter");
    }
  }
}

void checkSigns(const Fixture& fixture, const Stage& stage) {
  constexpr float kPan     = 3.5F;
  /// How much worse everything else has to be
  constexpr double kMargin = 1.2;

  dakt::cout << dakt::format(
    "  {:<44} error {:6.2f}\n",
    "one sample for each pixel, without DLAA",
    difference(render(kSmall, 0.0F, 0.0F), renderSmooth(kSmall, 0.0F, 0.0F)));

  const Quality Right = runSequence(fixture, stage, {.name = "still, jitter as rendered (+x, +y)"});

  for (const Sequence& wrong : {
        Sequence{                  .name = "still, (-x, +y)",  .jitterSign = {.x = -1.0F, .y = 1.0F}},
        Sequence{                  .name = "still, (+x, -y)",  .jitterSign = {.x = 1.0F, .y = -1.0F}},
        Sequence{                  .name = "still, (-x, -y)", .jitterSign = {.x = -1.0F, .y = -1.0F}},
        Sequence{.name = "still, jittered but NGX is told 0",   .jitterSign = {.x = 0.0F, .y = 0.0F}},
        Sequence{                 .name = "still, no jitter",                    .isJittered = false},
  }) {
    fixture.checker().check(runSequence(fixture, stage, wrong).error > Right.error * kMargin,
                            wrong.name);
  }

  for (const auto& [Pan, Name] : {
        dakt::pair{Offset{.x = kPan, .y = 0.0F}, "right"},
        dakt::pair{Offset{.x = 0.0F, .y = kPan},  "down"}
  }) {
    const auto Title = [&Name](dakt::string_view text) -> dakt::string {
      return dakt::format("moving {}, {}", Name, text);
    };

    const dakt::string Previous = Title("vectors to the previous frame");
    const dakt::string Next     = Title("vectors to the next frame");
    const dakt::string None     = Title("no vectors");

    const Quality      Good     = runSequence(fixture, stage, {.name = Previous, .pan = Pan});

    fixture.checker().check(
      runSequence(fixture, stage, {.name = Next, .pan = Pan, .motionSign = -1.0F}).error
        > Good.error
        * kMargin,
      Next);
    fixture.checker().check(
      runSequence(fixture, stage, {.name = None, .pan = Pan, .motionSign = 0.0F}).error
        > Good.error
        * kMargin,
      None);
  }
}

/// @brief Draws before and after NGX, in the same command list, and compares every pixel
void checkState(const Fixture& fixture, const Stage& stage) {
  using test::draws::Feature;
  using test::draws::Features;

  test::samples::SampleIo io(fixture.real().device());
  test::draws::Scene      scene(fixture.real().device(), io);

  test::draws::State      state;
  state.features = Features(Feature::kVsConstants,
                            Feature::kPsConstants,
                            Feature::kVsPushData,
                            Feature::kPsPushData,
                            Feature::kSpecConstant,
                            Feature::kTexture);
  state.texture  = 1U;

  for (uint32t i = 0U; i + 1U < test::draws::kQuadCount; i += 2U) {
    scene.draw(state, i);
    fixture.checker().check(fixture.ngx().evaluate(*scene.context(), stage.inputs()).has_value(),
                            "an evaluation between two draws");
    scene.draw(state, i + 1U);
  }

  scene.compare(fixture.checker(), "draws around an evaluation");
}

/// @brief Boxes that stand still in front of a wall that moves
/// @param format Format of the depth
/// @param isFlat Whether the depth is the same everywhere, against what the vectors say
/// @returns The last picture, or nothing if NGX refuses
[[nodiscard]] auto
renderBoxes(const Fixture& fixture, SwvkNgxPreset preset, VkFormat format, bool isFlat)
  -> dakt::optional<Picture> {
  constexpr uint32t kFrames = 12U;
  constexpr uint32t kBox    = 24U;
  constexpr float   kPan    = 3.5F;

  const auto        IsBox   = [](uint32t x, uint32t y) -> bool {
    return ((x / kBox) + (y / kBox)) % 2U == 0U;
  };

  const Stage Images(fixture.real().device(), kSmall, format);

  if (!fixture.ngx().setFeature(*fixture.context(), {.extent = kSmall, .preset = preset})) {
    return dakt::nullopt;
  }

  Images.setDepth(fixture.context(), [&](uint32t x, uint32t y) -> float {
    constexpr float kNear = 0.1F;
    constexpr float kFar  = 0.9F;
    return !isFlat && IsBox(x, y) ? kNear : kFar;
  });
  Images.setMotion(fixture.context(), [&](uint32t x, uint32t y) -> Offset {
    return {.x = IsBox(x, y) ? 0.0F : -kPan, .y = 0.0F};
  });

  for (uint32t frame = 0U; frame < kFrames; frame++) {
    const Offset  Jitter  = jitterOf(frame);
    const Picture Wall    = render(kSmall, (kPan * static_cast<float>(frame)) + Jitter.x, Jitter.y);
    Picture       picture = render(kSmall, Jitter.x, Jitter.y);

    for (uint32t i = 0U; i < picture.pixels.size(); i++) {
      if (!IsBox(i % kSmall.width, i / kSmall.width)) {
        picture.pixels[i] = Wall.pixels[i];
      }
    }

    Images.setColor(fixture.context(), picture);

    SwvkNgxInputs inputs = Images.inputs();
    inputs.jitterX       = Jitter.x;
    inputs.jitterY       = Jitter.y;
    inputs.reset         = frame == 0U;

    if (!fixture.ngx().evaluate(*fixture.context(), inputs)) {
      return dakt::nullopt;
    }
  }

  return Images.readOutput(fixture.context());
}

/// @brief Compares depth formats: the results have to be the same, and not those of a flat depth
///
/// NGX looks for the nearest depth around a pixel and takes the vector there. So the depth can only
/// make a difference where vectors differ, at the edges of the boxes.
///
/// The presets L and M give one of two pictures, in turns: they keep something that a reset does
/// not change. So a format is compared with both.
void checkDepthFormats(const Fixture& fixture, SwvkNgxPreset preset) {
  constexpr double kSame = 0.5;

  const auto       Run   = [&](VkFormat format, bool isFlat) -> dakt::optional<Picture> {
    return renderBoxes(fixture, preset, format, isFlat);
  };

  const auto Expected = Run(VK_FORMAT_R32_SFLOAT, false);
  const auto Again    = Run(VK_FORMAT_R32_SFLOAT, false);
  const auto Flat     = Run(VK_FORMAT_R32_SFLOAT, true);
  fixture.checker().check(Expected && Again && Flat, "depth as R32F");

  if (!Expected || !Again || !Flat) {
    return;
  }

  const double dFlat = difference(*Expected, *Flat);
  dakt::cout << dakt::format(
    "  preset {}, depth R32F twice: difference {:.3f}, flat depth: {:.3f}\n",
    presetName(preset),
    difference(*Expected, *Again),
    dFlat);
  fixture.checker().check(dFlat > kSame, "the depth makes a difference");

  for (const auto& [Format, Name] : {
        dakt::pair{        VK_FORMAT_D32_SFLOAT,   "D32F"},
        dakt::pair{ VK_FORMAT_D24_UNORM_S8_UINT,  "D24S8"},
        dakt::pair{VK_FORMAT_D32_SFLOAT_S8_UINT, "D32FS8"}
  }) {
    const auto Found = Run(Format, false);
    fixture.checker().check(Found.has_value(), Name);

    if (Found) {
      const double dError = dakt::min(difference(*Expected, *Found), difference(*Again, *Found));
      dakt::cout << dakt::format("  depth {}: difference to R32F {:.3f}\n", Name, dError);
      fixture.checker().check(dError < kSame, "the same picture with another format");
    }
  }
}

/// @returns Video memory that this process uses, in bytes
[[nodiscard]] auto getVideoMemory(SwvkDevice& device) -> VkDeviceSize {
  constexpr DWORD kBudgetLifetime = 50U;
  ::Sleep(kBudgetLifetime);

  // Heap 0 is the one of the GPU
  auto info = device.adapter()->getMemoryHeapInfo();
  return dakt::span(info.heaps).front().memoryAllocated;
}

/// @brief Fills the images for @ref measureLarge
void prepareLarge(const Recording& context, const Stage& images) {
  images.setColor(context, render(kLarge, 0.0F, 0.0F));
  images.setMotion(context, Offset{});
  images.setDepth(context, [](uint32t, uint32t) -> float { return kHalf; });
}

/// @brief Measures at the size of a real screen
/// @param images Images of that size
/// @param unused Video memory from before NGX was started, with the images. The driver keeps some
///               for itself once NGX has run, which belongs to the price of the first model.
void measureLarge(const Fixture& fixture, const Stage& images, VkDeviceSize unused) {
  constexpr uint32t kFrames = 40U;
  constexpr double  kNsToMs = 1.0e6;

  SwvkDevice&       device  = *fixture.real().device();
  fixture.ngx().releaseFeature(*fixture.context());
  fixture.context().finish();

  for (const SwvkNgxPreset Preset : {SwvkNgxPreset::kDefault,
                                     SwvkNgxPreset::kJ,
                                     SwvkNgxPreset::kK,
                                     SwvkNgxPreset::kL,
                                     SwvkNgxPreset::kM}) {
    fixture.ngx().releaseFeature(*fixture.context());

    const VkDeviceSize Before = getVideoMemory(device);
    const auto         Begin  = Clock::now();
    const bool bCreated = fixture.ngx()
                            .setFeature(*fixture.context(), {.extent = kLarge, .preset = Preset})
                            .has_value();
    const Milliseconds Recorded = Clock::now() - Begin;
    fixture.context().finish();
    const Milliseconds Done = Clock::now() - Begin;

    fixture.checker().check(bCreated, "a feature for 3440x1440");
    const Activity       Created = test::ngx::takeActivity();

    dakt::vector<double> gpuTimes;
    dakt::vector<double> cpuTimes;

    for (uint32t frame = 0U; frame < kFrames; frame++) {
      const Rc<SwvkQuery> First = device.createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0U);
      const Rc<SwvkQuery> Last  = device.createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0U);
      First->begin();
      Last->begin();

      SwvkNgxInputs inputs = images.inputs();
      inputs.reset         = frame == 0U;

      static_cast<void>(fixture.context()->beginExternalRendering());
      fixture.context()->writeTimestamp(First);
      const auto Start = Clock::now();
      fixture.checker().check(fixture.ngx().evaluate(*fixture.context(), inputs).has_value(),
                              "an evaluation at 3440x1440");
      cpuTimes.push_back(Milliseconds(Clock::now() - Start).count());
      fixture.context()->writeTimestamp(Last);
      First->end();
      Last->end();
      fixture.context().finish();

      SwvkQueryData first;
      SwvkQueryData last;

      if (First->getData(first)
          == SwvkGpuQueryStatus::kAvailable
          && Last->getData(last)
          == SwvkGpuQueryStatus::kAvailable) {
        const auto Period =
          static_cast<double>(device.properties().core.properties.limits.timestampPeriod);
        gpuTimes.push_back(static_cast<double>(last.value - first.value) * Period / kNsToMs);
      }
    }

    const VkDeviceSize After = getVideoMemory(device);

    // Without timestamps: all in one submission, by the clock of the processor
    for (uint32t frame = 0U; frame < kFrames; frame++) {
      fixture.checker().check(
        fixture.ngx().evaluate(*fixture.context(), images.inputs()).has_value(), "a batch");
    }

    const auto Submitted = Clock::now();
    fixture.context().finish();
    const double dBatch = Milliseconds(Clock::now() - Submitted).count() / kFrames;
    dakt::ranges::sort(gpuTimes);
    dakt::ranges::sort(cpuTimes);
    fixture.checker().check(gpuTimes.size() == kFrames, "all times were measured");

    if (!gpuTimes.empty()) {
      dakt::cout << dakt::format(
        "  3440x1440, preset {}: create {:.0f} ms, {:.0f} ms with the GPU; evaluate on the GPU "
        "{:.2f} ms (median), {:.2f} to {:.2f}, {:.2f} in a batch; on the CPU {:.3f} ms; memory {} "
        "MiB, {} MiB since before the start of NGX, allocated by NGX {} MiB\n",
        presetName(Preset),
        Recorded.count(),
        Done.count(),
        gpuTimes[gpuTimes.size() / 2U],
        gpuTimes.front(),
        gpuTimes.back(),
        dBatch,
        cpuTimes[cpuTimes.size() / 2U],
        (After - dakt::min(Before, After)) >> kMibShift,
        (After - dakt::min(unused, After)) >> kMibShift,
        Created.allocated >> kMibShift);
    }
  }
}

/// @brief All that is done on one device, which starts NGX once
void checkDevice(test::Checker& checker, RealDevice& real, bool isComplete, bool isTimed) {
  NgxMessages messages(checker, real);

  checker.check(real.device()->hasNgxExtensions(), "the device has the extensions");
  checker.check(!real.device()->hasCudaInterop(), "views do not get objects that nobody needs");
  static_cast<void>(test::ngx::takeActivity());

  {
    Recording             context(real.device());
    const Stage           Images(real.device(), kSmall);

    dakt::optional<Stage> large;
    VkDeviceSize          unused = 0U;

    if (isTimed) {
      prepareLarge(context, large.emplace(real.device(), kLarge));
      context.finish();
      unused = getVideoMemory(*real.device());
    }

    Rc<SwvkNgx> ngx =
      makeRc<SwvkNgx>(real.device(),
                      dakt::make_unique<test::ngx::WatchedApi>(
                        createNgxApi(), [&messages](dakt::string_view call, bool isAfter) -> void {
                          messages.around(call, isAfter);
                        }));
    const Fixture OnDevice(checker, real, context, *ngx);

    checker.check(ngx->checkSupport().has_value(), "everything that NGX needs is there");
    checker.check(!ngx->setFeature(*context, {.extent = kSmall}), "not before it is started");

    const auto Begin = Clock::now();
    const auto Init  = ngx->init();
    dakt::cout << dakt::format("  init: {:.0f} ms\n", Milliseconds(Clock::now() - Begin).count());
    checker.check(Init.has_value(), "NGX is started");

    if (!Init) {
      dakt::cout << "  " << describe(Init.error()) << '\n';
      return;
    }

    print("init", test::ngx::takeActivity());
    checker.check(ngx->init().has_value(), "the second time does nothing");

    for (const dakt::filesystem::path& path : getLoadedNgxLibraries()) {
      dakt::cout
        << "  loaded "
        << str::fromWs(path.native())
        << ", version "
        << readFileVersion(path).toString()
        << '\n';
    }

    // Created and used in the same command buffer
    Images.setColor(context, render(kSmall, 0.0F, 0.0F));
    Images.setMotion(context, Offset{});
    Images.setDepth(context, [](uint32t, uint32t) -> float { return kHalf; });
    const auto Start = Clock::now();
    checker.check(ngx->setFeature(*context, {.extent = kSmall}).has_value(),
                  "a feature is created");
    dakt::cout << dakt::format("  create: {:.0f} ms\n", Milliseconds(Clock::now() - Start).count());
    print("create", test::ngx::takeActivity());
    checker.check(ngx->isReady(), "ready");

    SwvkNgxInputs inputs = Images.inputs();
    dakt::cout
      << "  color "
      << inputs.color->handle()
      << ", depth "
      << inputs.depth->handle()
      << ", vectors "
      << inputs.motionVectors->handle()
      << ", output "
      << inputs.output->handle()
      << '\n';
    inputs.reset = true;
    checker.check(ngx->evaluate(*context, inputs).has_value(),
                  "used in the command buffer that creates it");
    print("evaluate", test::ngx::takeActivity());
    const double dError = difference(Images.readOutput(context), renderSmooth(kSmall, 0.0F, 0.0F));
    dakt::cout << dakt::format("  first frame: error {:.2f}\n", dError);
    constexpr double kAnyPicture = 80.0;
    checker.check(dError < kAnyPicture, "there is a picture");

    checkState(OnDevice, Images);

    if (large) {
      measureLarge(OnDevice, *large, unused);
    }

    if (isComplete) {
      checkShift(OnDevice, Images);
      checkSigns(OnDevice, Images);

      for (const SwvkNgxPreset Preset :
           {SwvkNgxPreset::kJ, SwvkNgxPreset::kK, SwvkNgxPreset::kL, SwvkNgxPreset::kM}) {
        checkDepthFormats(OnDevice, Preset);
      }

      // Another size and back
      const Stage Other(real.device(), kOther);
      Other.setColor(context, render(kOther, 0.0F, 0.0F));
      Other.setMotion(context, Offset{});
      Other.setDepth(context, [](uint32t, uint32t) -> float { return kHalf; });
      static_cast<void>(test::ngx::takeActivity());
      checker.check(ngx->setFeature(*context, {.extent = kOther}).has_value()
                      && ngx->evaluate(*context, Other.inputs()).has_value(),
                    "another size");
      print("release, create and evaluate", test::ngx::takeActivity());
      checker.check(!ngx->evaluate(*context, Images.inputs()), "images of the wrong size");
      checker.check(!ngx->isReady(), "which turns it off");
      checker.check(ngx->setFeature(*context, {.extent = kSmall}).has_value()
                      && ngx->evaluate(*context, Images.inputs()).has_value(),
                    "until the next feature");
    }

    static_cast<void>(test::ngx::takeActivity());
    context.finish();
    ngx = nullptr;
    print("release and shutdown", test::ngx::takeActivity());
  }

  messages.print();

  if (isComplete) {
    dakt::cout << "  functions that NGX has asked for:";

    for (const dakt::string& name : test::ngx::getRequested()) {
      dakt::cout << ' ' << name;
    }

    dakt::cout << '\n';
  }
}

void run(test::Checker& checker) {
  // Each start of NGX also starts NVIDIA's updater
  if (env::getEnvVar("SWVK_TEST_NGX") != "1") {
    throw SkipError("SWVK_TEST_NGX is not set to 1");
  }

  if (!hasNgxApi() || kLibraryDirectory.empty()) {
    throw SkipError("built without NVIDIA's SDK, or it has no DLL");
  }

  const dakt::string Config =
    dakt::format("d3d9.dlaa = True;swvk.ngxPath = \"{}\"", kLibraryDirectory);

  // The layer judges the same calls below, and takes most of the time of some. First of all, since
  // the driver keeps memory once NGX has run in a process.
  {
    RealDevice real(checker, {.config = Config.c_str(), .validate = false});

    if (!real.adapter()->matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY)) {
      throw SkipError("not a GPU of NVIDIA");
    }

    checkDevice(checker, real, false, true);
    real.finish();
  }

  // Default first, which gets the long part. The legacy model also goes without unified layouts.
  const dakt::string Separate = Config + ";swvk.enableUnifiedImageLayouts = False";

  for (const Model Used : {Model::kHeap, Model::kBuffer, Model::kLegacy}) {
    // Checks every access that the layer knows of against the barriers. Not on the device that also
    // uses the presets L and M: NGX itself has a hazard there, a clear of an image of its own that
    // does not wait for the layout transition before it. See docs/DLAA_HANDOFF.md.
    ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", Used == Model::kHeap ? nullptr : "1");

    RealDevice real(
      checker,
      {.model = Used, .config = Used == Model::kLegacy ? Separate.c_str() : Config.c_str()});

    if (test::real::modelOf(*real.device()) == Used) {
      checkDevice(checker, real, Used == Model::kHeap, false);
    }

    real.finish();
  }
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
