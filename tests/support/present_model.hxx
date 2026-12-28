/// @file present_model.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the shaders of the swap chain blitter and the HUD compute, on the host
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_SUPPORT_PRESENT_MODEL_HXX
#define SWVK_TESTS_SUPPORT_PRESENT_MODEL_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <hud/hud_font.hxx>
#include <hud/hud_renderer.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// The model follows the GLSL sources, including what they do outside of an image. Values that
/// depend on how the driver rounds are not a number, which matches everything.
namespace test::present {

using Color                         = dakt::array<float, 4U>;

inline constexpr float kMaxByte     = 255.0F;
inline constexpr float kSdrNits     = 203.0F;
inline constexpr float kScRgbNits   = 80.0F;
inline constexpr float kHalf        = 0.5F;
inline constexpr Color kAnything    = {dakt::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F, 0.0F};
inline constexpr Color kTransparent = {};

/// @brief Applies a function to the color components, but not to alpha
template <typename Fn> [[nodiscard]] auto mapRgb(Color color, const Fn& fn) -> Color {
  return {fn(color[0U]), fn(color[1U]), fn(color[2U]), color[3U]};
}

[[nodiscard]] inline auto mix(const Color& a, const Color& b, float factor) noexcept -> Color {
  Color result = {};

  for (usize i = 0U; i < result.size(); i++) {
    result[i] = (a[i] * (1.0F - factor)) + (b[i] * factor);
  }

  return result;
}

[[nodiscard]] inline auto toSrgb(float value) noexcept -> float {
  constexpr float kLimit = 0.0031308F;
  constexpr float kSlope = 12.92F;
  constexpr float kPower = 5.0F / 12.0F;
  constexpr float kScale = 1.055F;
  constexpr float kBias  = 0.055F;

  return value <= kLimit ? value * kSlope : (dakt::pow(value, kPower) * kScale) - kBias;
}

[[nodiscard]] inline auto fromSrgb(float value) noexcept -> float {
  constexpr float kLimit = 0.04045F;
  constexpr float kSlope = 12.92F;
  constexpr float kPower = 12.0F / 5.0F;
  constexpr float kScale = 1.055F;
  constexpr float kBias  = 0.055F;

  return value <= kLimit ? value / kSlope : dakt::pow((value + kBias) / kScale, kPower);
}

/// @returns The PQ value for an absolute brightness
[[nodiscard]] inline auto toPq(float nits) noexcept -> float {
  constexpr float kC1      = 0.8359375F;
  constexpr float kC2      = 18.8515625F;
  constexpr float kC3      = 18.6875F;
  constexpr float kM1      = 0.1593017578125F;
  constexpr float kM2      = 78.84375F;
  constexpr float kMaxNits = 10'000.0F;

  const float     fPower   = dakt::pow(dakt::clamp(nits / kMaxNits, 0.0F, 1.0F), kM1);
  return dakt::pow((kC1 + (kC2 * fPower)) / (1.0F + (kC3 * fPower)), kM2);
}

/// @returns A color with the primaries of Rec. 2020
[[nodiscard]] inline auto toRec2020(const Color& color) noexcept -> Color {
  using Matrix            = dakt::array<dakt::array<float, 3U>, 3U>;

  // By row
  constexpr Matrix kToXyz = {
   {{0.4123908F, 0.3575843F, 0.1804808F},
    {0.2126390F, 0.7151687F, 0.0721923F},
    {0.0193308F, 0.1191948F, 0.9505322F}}
  };
  constexpr Matrix kFromXyz = {
   {{1.7166512F, -0.3556708F, -0.2533663F},
    {-0.6666844F, 1.6164812F, 0.0157685F},
    {0.0176399F, -0.0427706F, 0.9421031F}}
  };

  const auto Multiply = [](const Matrix& matrix, const Color& in) -> Color {
    Color out = {0.0F, 0.0F, 0.0F, in[3U]};

    for (usize row = 0U; row < matrix.size(); row++) {
      for (usize i = 0U; i < matrix.size(); i++) {
        out[row] += matrix[row][i] * in[i];
      }
    }

    return out;
  };

  return Multiply(kFromXyz, Multiply(kToXyz, color));
}

/// @brief The samples of an image, as a shader reads them
class Pixels {

  public:
    Pixels() = default;

    Pixels(VkExtent2D extent, uint32t samples, const Color& value = {})
        : m_extent(extent)
        , m_samples(samples)
        , m_values(usize{extent.width} * extent.height * samples, value) {}

    [[nodiscard]] auto extent() const noexcept -> VkExtent2D { return m_extent; }

    [[nodiscard]] auto samples() const noexcept -> uint32t { return m_samples; }

    [[nodiscard]] auto at(uint32t x, uint32t y, uint32t sample = 0U) noexcept -> Color& {
      return m_values[index(x, y, sample)];
    }

    [[nodiscard]] auto at(uint32t x, uint32t y, uint32t sample = 0U) const noexcept
      -> const Color& {
      return m_values[index(x, y, sample)];
    }

    /// @returns A sample, or zero outside of the image
    [[nodiscard]] auto fetch(int32t x, int32t y, uint32t sample = 0U) const noexcept -> Color {
      return x
                 >= 0
                 && y
                 >= 0
                 && dakt::cmp_less(x, m_extent.width)
                 && dakt::cmp_less(y, m_extent.height)
               ? at(static_cast<uint32t>(x), static_cast<uint32t>(y), sample)
               : kTransparent;
    }

    /// @brief Samples with a linear filter and a transparent border
    /// @param x Horizontal position in texels, where 0 is the left edge
    /// @param y Vertical position
    [[nodiscard]] auto sampleLinear(float x, float y) const noexcept -> Color {
      const float fLeft = dakt::floor(x - kHalf);
      const float fTop  = dakt::floor(y - kHalf);
      const float fX    = x - kHalf - fLeft;
      const auto  Left  = static_cast<int32t>(fLeft);
      const auto  Top   = static_cast<int32t>(fTop);

      return mix(mix(fetch(Left, Top), fetch(Left + 1, Top), fX),
                 mix(fetch(Left, Top + 1), fetch(Left + 1, Top + 1), fX),
                 y - kHalf - fTop);
    }

  private:
    VkExtent2D          m_extent  = {};
    uint32t             m_samples = 1U;
    dakt::vector<Color> m_values;

    [[nodiscard]] auto  index(uint32t x, uint32t y, uint32t sample) const noexcept -> usize {
      return (((usize{y} * m_extent.width) + x) * m_samples) + sample;
    }
};

/// @brief The software cursor
struct Cursor {
    /// As a shader reads the texture, which is linear for sRGB formats
    Pixels   texture;
    VkRect2D rect = {};

    /// @returns Whether the cursor is not drawn with one texel per pixel
    [[nodiscard]] auto isScaled() const noexcept -> bool {
      return rect.extent.width
             != texture.extent().width
             || rect.extent.height
             != texture.extent().height;
    }

    /// @returns The color of the cursor
    /// @param x Horizontal position within the rectangle, in pixels
    /// @param y Vertical position within the rectangle
    [[nodiscard]] auto colorAt(int32t x, int32t y) const noexcept -> Color {
      if (!isScaled()) {
        return texture.fetch(x, y);
      }

      const auto Scale = [](int32t position, uint32t size, uint32t texels) -> float {
        return (static_cast<float>(position) + kHalf)
               * static_cast<float>(texels)
               / static_cast<float>(size);
      };

      return texture.sampleLinear(Scale(x, rect.extent.width, texture.extent().width),
                                  Scale(y, rect.extent.height, texture.extent().height));
    }
};

/// @brief Everything that decides what the blitter draws
struct Frame {
    Pixels          source;
    VkRect2D        srcRect   = {};
    bool            srcIsSrgb = false;

    VkExtent2D      dstExtent = {};
    VkRect2D        dstRect   = {};
    bool            dstIsSrgb = false;
    VkColorSpaceKHR dstSpace  = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;

    /// Color around the destination rectangle, as it is written
    Color background          = {};

    /// Red, green and blue of each control point. Empty without a gamma ramp.
    dakt::vector<Color> gamma;
    /// Contents of the HUD image, with colors that are multiplied with alpha. Only for destinations
    /// that need the shader to blend.
    dakt::optional<Pixels> hud;
    dakt::optional<Cursor> cursor;
};

/// @returns Whether the blend unit cannot be used for HUD and cursor
[[nodiscard]] inline auto needsComposition(const Frame& frame) noexcept -> bool {
  return frame.dstSpace
         == VK_COLOR_SPACE_HDR10_ST2084_EXT
         || (frame.dstSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && !frame.dstIsSrgb);
}

namespace detail {

/// Where the samples of a pixel are, relative to its center, in units of 1/16 pixel
struct SamplePosition {
    int32t x = 0;
    int32t y = 0;
};

[[nodiscard]] inline auto samplePositions(uint32t samples) -> dakt::span<const SamplePosition> {
  static constexpr dakt::array<SamplePosition, 2U> kTwo = {
   {{.x = 4, .y = 4}, {.x = -4, .y = -4}}
  };
  static constexpr dakt::array<SamplePosition, 4U> kFour = {
   {{.x = -2, .y = -6}, {.x = 6, .y = -2}, {.x = -6, .y = 2}, {.x = 2, .y = 6}}
  };
  static constexpr dakt::array<SamplePosition, 8U> kEight = {
   {{.x = 1, .y = -3},
    {.x = -1, .y = 3},
    {.x = 5, .y = 1},
    {.x = -3, .y = -5},
    {.x = -5, .y = 5},
    {.x = -7, .y = -1},
    {.x = 3, .y = 7},
    {.x = 7, .y = -7}}
  };

  switch (samples) {
    case VK_SAMPLE_COUNT_2_BIT: return kTwo;
    case VK_SAMPLE_COUNT_4_BIT: return kFour;
    default                   : return kEight;
  }
}

/// @brief The arithmetic of the blit shaders for one frame
class Blitter {

  public:
    explicit Blitter(const Frame& frame)
        : m_frame(&frame)
        , m_composite(needsComposition(frame))
        , m_pass_through(frame.dstSpace
                         == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR
                         && frame.source.samples()
                         == 1U
                         && !(m_composite && (frame.hud.has_value() || frame.cursor.has_value()))) {
    }

    /// @returns What the shader writes to a pixel in the destination rectangle
    [[nodiscard]] auto shade(int32t x, int32t y) const -> Color {
      const VkRect2D& src = m_frame->srcRect;
      const VkRect2D& dst = m_frame->dstRect;
      const bool      bScaled =
        src.extent.width != dst.extent.width || src.extent.height != dst.extent.height;
      const int32t LocalX = x - dst.offset.x;
      const int32t LocalY = y - dst.offset.y;

      Color        color  = bScaled ? resolveScaled(LocalX, LocalY)
                                    : resolve(src.offset.x + LocalX, src.offset.y + LocalY);

      if (m_composite && m_frame->hud.has_value()) {
        color = blend(color, m_frame->hud->fetch(x, y));
      }

      if (m_composite && m_frame->cursor.has_value()) {
        color = addCursor(color, x, y);
      }

      return toOutput(applyGamma(color));
    }

  private:
    const Frame* m_frame        = nullptr;
    bool         m_composite    = false;
    bool         m_pass_through = false;

    /// @returns A sample of the source in the color space that the shader works in
    [[nodiscard]] auto fetch(int32t x, int32t y, uint32t sample) const -> Color {
      Color color = m_frame->source.fetch(x, y, sample);

      if (m_pass_through) {
        return color;
      }

      if (!m_frame->srcIsSrgb) {
        color = mapRgb(color, fromSrgb);
      }

      return mapRgb(color, [](float value) -> float { return value * kSdrNits / kScRgbNits; });
    }

    [[nodiscard]] auto average(const dakt::function<Color(uint32t)>& fn) const -> Color {
      const uint32t Samples = m_frame->source.samples();
      Color         sum     = {};

      for (uint32t i = 0U; i < Samples; i++) {
        const Color Value = fn(i);

        for (usize c = 0U; c < sum.size(); c++) {
          sum[c] += Value[c] / static_cast<float>(Samples);
        }
      }

      return sum;
    }

    [[nodiscard]] auto resolve(int32t x, int32t y) const -> Color {
      return average([&](uint32t sample) -> Color { return fetch(x, y, sample); });
    }

    /// @brief A coordinate in the source image
    struct Coord {
        float position = 0.0F;
        /// Size of a pixel of the destination in the source
        float delta    = 0.0F;
        float begin    = 0.0F;
        float size     = 0.0F;
    };

    [[nodiscard]] static auto
    makeCoord(int32t local, int32t offset, uint32t srcSize, uint32t dstSize) noexcept -> Coord {
      const float fDelta = static_cast<float>(srcSize) / static_cast<float>(dstSize);
      return {
       .position = static_cast<float>(offset) + ((static_cast<float>(local) + kHalf) * fDelta),
       .delta    = fDelta,
       .begin    = static_cast<float>(offset),
       .size     = static_cast<float>(srcSize),
      };
    }

    [[nodiscard]] auto resolveScaled(int32t localX, int32t localY) const -> Color {
      const VkRect2D& src = m_frame->srcRect;
      const VkRect2D& dst = m_frame->dstRect;
      const Coord     X   = makeCoord(localX, src.offset.x, src.extent.width, dst.extent.width);
      const Coord     Y   = makeCoord(localY, src.offset.y, src.extent.height, dst.extent.height);

      return m_frame->source.samples() == 1U ? filter(X, Y) : filterSamples(X, Y);
    }

    /// @returns First texel and weight of the second one
    [[nodiscard]] static auto pickTexels(const Coord& coord) noexcept -> dakt::pair<int32t, float> {
      // What a pixel covers, but at most one texel
      const float fSize   = dakt::min(coord.delta, 1.0F);
      const float fCenter = dakt::clamp(
        coord.position, coord.begin + (kHalf * fSize), coord.begin + coord.size - (kHalf * fSize));
      const float fLow  = fCenter - (kHalf * fSize);
      const float fHigh = fCenter + (kHalf * fSize);

      const float fWeight =
        dakt::floor(fLow) == dakt::floor(fHigh) ? 0.0F : (fHigh - dakt::floor(fHigh)) / fSize;
      return {static_cast<int32t>(fLow), fWeight};
    }

    [[nodiscard]] auto filter(const Coord& x, const Coord& y) const -> Color {
      const auto [X, fX] = pickTexels(x);
      const auto [Y, fY] = pickTexels(y);

      return mix(mix(fetch(X, Y, 0U), fetch(X + 1, Y, 0U), fX),
                 mix(fetch(X, Y + 1, 0U), fetch(X + 1, Y + 1, 0U), fX),
                 fY);
    }

    [[nodiscard]] auto filterSamples(const Coord& x, const Coord& y) const -> Color {
      constexpr float kSixteenth = 1.0F / 16.0F;
      constexpr float kMargin    = 1.0F / 512.0F;

      const auto      Positions  = samplePositions(m_frame->source.samples());
      bool            isKnown    = true;

      // Which texel a sample is taken from
      const auto Pick            = [&](const Coord& coord, int32t position) -> int32t {
        const float fFloor = dakt::floor(coord.position);
        const float fDistance =
          coord.position - fFloor - kHalf - (static_cast<float>(position) * kSixteenth) - kHalf;
        const float fEdge = dakt::abs(coord.position - dakt::round(coord.position));

        isKnown           = isKnown && dakt::abs(fDistance) > kMargin && fEdge > kMargin;
        return static_cast<int32t>(
          dakt::min(fFloor + (fDistance > 0.0F ? 1.0F : 0.0F), coord.begin + coord.size - 1.0F));
      };

      const Color Result = average([&](uint32t sample) -> Color {
        return fetch(Pick(x, Positions[sample].x), Pick(y, Positions[sample].y), sample);
      });

      return isKnown ? Result : kAnything;
    }

    /// @brief Blends a linear color, where 1 is the white of the source
    [[nodiscard]] static auto blend(const Color& dst, const Color& src) noexcept -> Color {
      const float fScale = kSdrNits / kScRgbNits;
      return mix(dst, {src[0U] * fScale, src[1U] * fScale, src[2U] * fScale, 1.0F}, src[3U]);
    }

    [[nodiscard]] auto addCursor(const Color& color, int32t x, int32t y) const -> Color {
      const Cursor& cursor = *m_frame->cursor;
      const int32t  X      = x - cursor.rect.offset.x;
      const int32t  Y      = y - cursor.rect.offset.y;

      if (dakt::max(X, Y)
          < 0
          || !dakt::cmp_less(dakt::max(X, 0), cursor.rect.extent.width)
          || !dakt::cmp_less(dakt::max(Y, 0), cursor.rect.extent.height)) {
        return color;
      }

      return blend(color, cursor.colorAt(X, Y));
    }

    [[nodiscard]] auto applyGamma(Color color) const -> Color {
      if (m_frame->gamma.empty()) {
        return color;
      }

      if (!m_pass_through) {
        color =
          mapRgb(color, [](float value) -> float { return toSrgb(value * kScRgbNits / kSdrNits); });
      } else if (m_frame->srcIsSrgb) {
        color = mapRgb(color, toSrgb);
      }

      for (usize i = 0U; i < 3U; i++) {
        color[i] = sampleGamma(color[i], i);
      }

      if (!m_pass_through) {
        color = mapRgb(
          color, [](float value) -> float { return fromSrgb(value) * kSdrNits / kScRgbNits; });
      } else if (m_frame->dstIsSrgb) {
        color = mapRgb(color, fromSrgb);
      }

      return color;
    }

    [[nodiscard]] auto sampleGamma(float value, usize channel) const -> float {
      const auto& points = m_frame->gamma;
      const auto  Last   = static_cast<float>(points.size() - 1U);
      const float fPosition =
        dakt::clamp((value * static_cast<float>(points.size())) - kHalf, 0.0F, Last);
      const auto  First   = static_cast<usize>(fPosition);
      const usize Second  = dakt::min(First + 1U, points.size() - 1U);
      const float fWeight = fPosition - static_cast<float>(First);

      return (points[First][channel] * (1.0F - fWeight)) + (points[Second][channel] * fWeight);
    }

    [[nodiscard]] auto toOutput(const Color& color) const -> Color {
      if (m_pass_through) {
        if (!m_frame->gamma.empty() || m_frame->srcIsSrgb == m_frame->dstIsSrgb) {
          return color;
        }

        return mapRgb(color, m_frame->srcIsSrgb ? toSrgb : fromSrgb);
      }

      switch (m_frame->dstSpace) {
        case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT: return color;
        case VK_COLOR_SPACE_HDR10_ST2084_EXT:
          return mapRgb(toRec2020(color),
                        [](float value) -> float { return toPq(value * kScRgbNits); });
        default:
          return mapRgb(color, [&](float value) -> float {
            const float fLinear = value * kScRgbNits / kSdrNits;
            return m_frame->dstIsSrgb ? fLinear : toSrgb(fLinear);
          });
      }
    }
};

} // namespace detail

/// @returns What the blitter writes, before it is converted to the format of the destination. With
///          an sRGB format, these are linear values.
[[nodiscard]] inline auto drawFrame(const Frame& frame) -> Pixels {
  const detail::Blitter Shader(frame);
  Pixels                result(frame.dstExtent, 1U, frame.background);

  for (uint32t y = 0U; y < frame.dstExtent.height; y++) {
    for (uint32t x = 0U; x < frame.dstExtent.width; x++) {
      const auto X = static_cast<int32t>(x);
      const auto Y = static_cast<int32t>(y);

      if (X
          >= frame.dstRect.offset.x
          && Y
          >= frame.dstRect.offset.y
          && dakt::cmp_less(X - frame.dstRect.offset.x, frame.dstRect.extent.width)
          && dakt::cmp_less(Y - frame.dstRect.offset.y, frame.dstRect.extent.height)) {
        result.at(x, y) = Shader.shade(X, Y);
      }
    }
  }

  return result;
}

/// @brief Blends a color that is multiplied with alpha, as the blend unit does it
[[nodiscard]] inline auto blendPremultiplied(const Color& dst, const Color& src) noexcept -> Color {
  Color result = {};

  for (usize i = 0U; i < result.size(); i++) {
    result[i] = src[i] + (dst[i] * (1.0F - src[3U]));
  }

  return result;
}

/// @returns A linear color as an 8-bit sRGB image stores it
[[nodiscard]] inline auto storeSrgb8(const Color& color) noexcept -> Color {
  const auto Round = [](float value) -> float {
    return dakt::round(dakt::clamp(value, 0.0F, 1.0F) * kMaxByte) / kMaxByte;
  };

  Color result = mapRgb(color, [&Round](float value) -> float {
    return fromSrgb(Round(toSrgb(dakt::max(value, 0.0F))));
  });
  result[3U]   = Round(color[3U]);
  return result;
}

/// @brief Draws the cursor with the blend unit, to an 8-bit sRGB image
inline void drawCursor(Pixels& target, const Cursor& cursor) {
  for (uint32t y = 0U; y < cursor.rect.extent.height; y++) {
    for (uint32t x = 0U; x < cursor.rect.extent.width; x++) {
      const int32t X = cursor.rect.offset.x + static_cast<int32t>(x);
      const int32t Y = cursor.rect.offset.y + static_cast<int32t>(y);

      if (X
          >= 0
          && Y
          >= 0
          && dakt::cmp_less(X, target.extent().width)
          && dakt::cmp_less(Y, target.extent().height)) {
        const Color Texel  = cursor.colorAt(static_cast<int32t>(x), static_cast<int32t>(y));
        const Color Source = mapRgb(Texel, [&](float value) -> float { return value * Texel[3U]; });

        Color&      pixel  = target.at(static_cast<uint32t>(X), static_cast<uint32t>(Y));
        pixel              = storeSrgb8(blendPremultiplied(storeSrgb8(pixel), Source));
      }
    }
  }
}

/// @brief One line of text of the HUD
struct Text {
    uint32t           size = hud::kHudTextSize;
    hud::HudPos       pos;
    uint32t           color = hud::kHudWhite;
    dakt::string_view text;
};

namespace detail {

/// @brief A character on the screen
struct GlyphPlacement {
    hud::HudGlyph glyph;
    /// Top left corner, in pixels
    float left    = 0.0F;
    float top     = 0.0F;
    /// Pixels per texel of the font
    float scale   = 1.0F;
    Color color   = {};
    float opacity = 1.0F;
};

/// @returns A color of the HUD, of which the lowest byte is red
[[nodiscard]] inline auto unpackColor(uint32t color) noexcept -> Color {
  constexpr uint32t kChannelBits = 8U;
  constexpr uint32t kChannelMask = 0xFFU;

  Color             result       = {};

  for (usize i = 0U; i < result.size(); i++) {
    result[i] = static_cast<float>((color >> (kChannelBits * i)) & kChannelMask) / kMaxByte;
  }

  return result;
}

/// @returns A texel of the font. Coordinates are clamped to the edges.
[[nodiscard]] inline auto fetchFont(float x, float y) noexcept -> float {
  const auto Clamp = [](float value, uint32t size) -> usize {
    return static_cast<usize>(dakt::clamp(value, 0.0F, static_cast<float>(size - 1U)));
  };

  const usize Index =
    (Clamp(y, hud::kHudFont.height) * hud::kHudFont.width) + Clamp(x, hud::kHudFont.width);
  return static_cast<float>(hud::kHudFont.texture[Index]) / kMaxByte;
}

/// @brief Samples the font with a linear filter, in texels
[[nodiscard]] inline auto sampleFont(float x, float y) noexcept -> float {
  const float fLeft = dakt::floor(x - kHalf);
  const float fTop  = dakt::floor(y - kHalf);
  const float fX    = x - kHalf - fLeft;

  return dakt::lerp(
    dakt::lerp(fetchFont(fLeft, fTop), fetchFont(fLeft + 1.0F, fTop), fX),
    dakt::lerp(fetchFont(fLeft, fTop + 1.0F), fetchFont(fLeft + 1.0F, fTop + 1.0F), fX),
    y - kHalf - fTop);
}

/// @returns The color of a character at a position within it, multiplied with alpha
[[nodiscard]] inline auto shadeGlyph(const GlyphPlacement& placement, float u, float v) noexcept
  -> Color {
  constexpr float kRange      = 10.0F;
  constexpr float kShadowBias = 0.3F;

  const float     fValue =
    sampleFont(static_cast<float>(placement.glyph.x) + u, static_cast<float>(placement.glyph.y) + v)
    - kHalf;

  const auto Cover = [&placement](float value) -> float {
    return dakt::clamp((value * kRange * placement.scale) + kHalf, 0.0F, 1.0F);
  };

  const float fAlpha = Cover(fValue + kShadowBias) * placement.color[3U] * placement.opacity;
  const float fColor = Cover(fValue) * fAlpha;

  return {placement.color[0U] * fColor,
          placement.color[1U] * fColor,
          placement.color[2U] * fColor,
          fAlpha};
}

inline void drawGlyph(Pixels& target, Pixels* covered, const GlyphPlacement& placement) {
  for (uint32t y = 0U; y < target.extent().height; y++) {
    for (uint32t x = 0U; x < target.extent().width; x++) {
      const float fU = (static_cast<float>(x) + kHalf - placement.left) / placement.scale;
      const float fV = (static_cast<float>(y) + kHalf - placement.top) / placement.scale;

      if (fU
          >= 0.0F
          && fV
          >= 0.0F
          && fU
          < static_cast<float>(placement.glyph.w)
          && fV
          < static_cast<float>(placement.glyph.h)) {
        target.at(x, y) =
          storeSrgb8(blendPremultiplied(target.at(x, y), shadeGlyph(placement, fU, fV)));

        if (covered != nullptr) {
          covered->at(x, y) = {1.0F, 1.0F, 1.0F, 1.0F};
        }
      }
    }
  }
}

} // namespace detail

/// @brief Draws text like the shaders of the HUD, to an 8-bit sRGB image
/// @param target The image
/// @param options Scale and opacity
/// @param texts The text
/// @param covered Set to a color other than 0 for each pixel that belongs to a character, may be
///        null
inline void drawText(Pixels&                target,
                     const hud::HudOptions& options,
                     dakt::span<const Text> texts,
                     Pixels*                covered) {
  const auto Place = [&options](int32t position, uint32t size) -> float {
    const float fPosition = static_cast<float>(position) * options.scale;
    return position < 0 ? fPosition + static_cast<float>(size) : fPosition;
  };

  for (const Text& text : texts) {
    detail::GlyphPlacement placement;
    placement.scale =
      options.scale * static_cast<float>(text.size) / static_cast<float>(hud::kHudFont.size);
    placement.color       = detail::unpackColor(text.color);
    placement.opacity     = options.opacity;

    float       pen       = Place(text.pos.x, target.extent().width);
    const float fBaseline = Place(text.pos.y, target.extent().height);

    for (const char cCharacter : text.text) {
      placement.glyph = *dakt::ranges::find(
        hud::kHudFont.glyphs, static_cast<uint32t>(cCharacter), &hud::HudGlyph::codePoint);
      placement.left = pen - (placement.scale * static_cast<float>(placement.glyph.originX));
      placement.top  = fBaseline - (placement.scale * static_cast<float>(placement.glyph.originY));

      detail::drawGlyph(target, covered, placement);
      pen += placement.scale * static_cast<float>(hud::kHudFont.advance);
    }
  }
}

/// @brief The bar for a memory chunk
struct Chunk {
    /// Relative to the bottom right corner
    hud::HudPos pos;
    uint32t     color  = 0U;
    uint32t     pages  = 0U;
    bool        active = false;
    /// One bit per page
    dakt::span<const uint32t> masks;
};

namespace detail {

/// @returns The color for the pages in a column of the bar. Nothing if they are free, and not a
///          number if it depends on rounding which pages they are.
[[nodiscard]] inline auto shadePages(const Chunk& chunk, int32t x, int32t width)
  -> dakt::optional<Color> {
  constexpr float   kMargin   = 0.01F;
  constexpr uint32t kMaskBits = 32U;

  const float       fScale    = static_cast<float>(chunk.pages) / static_cast<float>(width);
  const float       fHalf     = (fScale * kHalf) - kHalf;
  const float       fPage     = (static_cast<float>(x) + kHalf) * fScale;
  const auto        Last      = static_cast<float>(chunk.pages - 1U);

  const float       fBegin    = dakt::clamp(fPage - fHalf, 0.0F, Last);
  const float       fEnd      = dakt::clamp(fPage + fHalf, 0.0F, Last);

  const auto        IsUnclear = [](float value) -> bool {
    return value != 0.0F && dakt::abs(value - dakt::round(value)) < kMargin;
  };

  if (IsUnclear(fBegin) || IsUnclear(fEnd)) {
    return kAnything;
  }

  const auto    Begin = static_cast<uint32t>(fBegin);
  const uint32t Count = dakt::max(static_cast<uint32t>(fEnd) - Begin, 1U);
  uint32t       used  = 0U;

  for (uint32t i = Begin; i < Begin + Count; i++) {
    used += (chunk.masks[i / kMaskBits] >> (i % kMaskBits)) & 1U;
  }

  if (used == 0U) {
    return dakt::nullopt;
  }

  const float fBlend = kHalf * static_cast<float>(used) / static_cast<float>(Count);
  return mapRgb(unpackColor(chunk.color),
                [fBlend](float value) -> float { return dakt::lerp(value, 1.0F, fBlend); });
}

} // namespace detail

/// @brief Draws the bar for a memory chunk like the shaders of the HUD, to an 8-bit sRGB image
inline void drawChunk(Pixels& target, const Chunk& chunk) {
  constexpr int32t  kHeight        = 24;
  constexpr uint32t kPagesPerPixel = 16U;
  constexpr int32t  kBorder        = 2;
  constexpr uint32t kStripeMask    = 7U;
  constexpr float   kStripe        = 0.25F;
  constexpr float   kAlpha         = 0.75F;

  const int32t      Width =
    static_cast<int32t>((chunk.pages + kPagesPerPixel - 1U) / kPagesPerPixel) + kBorder;

  // The background is one pixel larger on every side
  for (int32t y = -1; y <= kHeight; y++) {
    for (int32t x = -1; x <= Width; x++) {
      const uint32t X = target.extent().width + static_cast<uint32t>(chunk.pos.x + x);
      const uint32t Y = target.extent().height + static_cast<uint32t>(chunk.pos.y + y);

      if (X >= target.extent().width || Y >= target.extent().height) {
        continue;
      }

      const bool  bStripe = !chunk.active && ((X + Y) & kStripeMask) < 2U;
      const float fGround = bStripe ? kStripe * kAlpha : 0.0F;

      Color&      pixel   = target.at(X, Y);
      pixel = storeSrgb8(blendPremultiplied(pixel, {fGround, fGround, fGround, kAlpha}));

      if (x >= 0 && y >= 0 && x < Width && y < kHeight) {
        if (const auto Pages = detail::shadePages(chunk, x, Width)) {
          pixel = dakt::isnan((*Pages)[0U]) ? *Pages : storeSrgb8(*Pages);
        }
      }
    }
  }
}

} // namespace test::present

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_PRESENT_MODEL_HXX
