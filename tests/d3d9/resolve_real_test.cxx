/// @file resolve_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares what StretchRect makes of multisampled targets with the average of linear light,
///        and of depth buffers with the sample that Microsoft's takes, on the driver of the machine
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <span>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::DeviceSetup;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::kEverything;
using test::draw::kSize;
using test::draw::makeQuad;
using test::draw::Quad;
using test::draw::WindowVertex;
using test::real::RealDevice;

constexpr usize  kChannels = 4U;
constexpr usize  kAlpha    = 3U;
constexpr usize  kPixels   = usize{kSize} * usize{kSize};
constexpr double kMaxByte  = 255.0;

/// Red, green, blue and alpha from 0 to 1
using Pixel                = dakt::array<double, kChannels>;
using Pixels               = dakt::vector<Pixel>;

/// @brief A format of render targets, and how to read it
struct TargetFormat {
    dakt::string_view name;
    D3DFORMAT         format       = D3DFMT_UNKNOWN;
    /// Bytes of a pixel
    usize size                     = 0U;
    /// Bits of each channel, 0 if there is none
    dakt::array<uint32t, 4U> bits  = {};
    /// First bit of each channel
    dakt::array<uint32t, 4U> shift = {};
    /// Whether the channels are 16-bit floats
    bool isFloat                   = false;
    /// Whether Microsoft's runtime averages linear light
    bool isLinearLight             = false;
};

constexpr auto                kFormats = dakt::to_array<TargetFormat>({
 {     .name          = "A8R8G8B8",
  .format        = D3DFMT_A8R8G8B8,
  .size          = 4U,
  .bits          = {8U, 8U, 8U, 8U},
  .shift         = {16U, 8U, 0U, 24U},
  .isFloat       = false,
  .isLinearLight = true },
 {     .name          = "X8R8G8B8",
  .format        = D3DFMT_X8R8G8B8,
  .size          = 4U,
  .bits          = {8U, 8U, 8U, 0U},
  .shift         = {16U, 8U, 0U, 0U},
  .isFloat       = false,
  .isLinearLight = true },
 {  .name          = "A2R10G10B10",
  .format        = D3DFMT_A2R10G10B10,
  .size          = 4U,
  .bits          = {10U, 10U, 10U, 2U},
  .shift         = {20U, 10U, 0U, 30U},
  .isFloat       = false,
  .isLinearLight = false},
 {       .name          = "R5G6B5",
  .format        = D3DFMT_R5G6B5,
  .size          = 2U,
  .bits          = {5U, 6U, 5U, 0U},
  .shift         = {11U, 5U, 0U, 0U},
  .isFloat       = false,
  .isLinearLight = false},
 {.name          = "A16B16G16R16F",
  .format        = D3DFMT_A16B16G16R16F,
  .size          = 8U,
  .bits          = {16U, 16U, 16U, 16U},
  .shift         = {0U, 16U, 32U, 48U},
  .isFloat       = true,
  .isLinearLight = false},
});

constexpr const TargetFormat& kArgb    = kFormats[0U];
constexpr const TargetFormat& kXrgb    = kFormats[1U];

/// @returns The value of a 16-bit float that is neither negative nor infinite
auto fromHalf(uint32t bits) -> double {
  constexpr uint32t kMantissaBits = 10U;
  constexpr uint32t kImplicitBit  = 1U << kMantissaBits;
  constexpr int     kBias         = 25;

  const uint32t     Exponent      = bits >> kMantissaBits;
  const uint32t     Mantissa      = bits & (kImplicitBit - 1U);
  return Exponent == 0U ? dakt::ldexp(Mantissa, 1 - kBias)
                        : dakt::ldexp(Mantissa | kImplicitBit, static_cast<int>(Exponent) - kBias);
}

auto toLinear(double value) -> double {
  constexpr double kLimit  = 0.04045;
  constexpr double kSlope  = 12.92;
  constexpr double kOffset = 0.055;
  constexpr double kPower  = 2.4;
  return value <= kLimit ? value / kSlope : dakt::pow((value + kOffset) / (1.0 + kOffset), kPower);
}

auto toSrgb(double value) -> double {
  constexpr double kLimit  = 0.0031308;
  constexpr double kSlope  = 12.92;
  constexpr double kOffset = 0.055;
  constexpr double kPower  = 2.4;
  return value <= kLimit ? value * kSlope
                         : ((1.0 + kOffset) * dakt::pow(value, 1.0 / kPower)) - kOffset;
}

/// @returns The pixels of a render target with one sample
auto read(const Canvas& canvas, IDirect3DSurface9* target, const TargetFormat& format) -> Pixels {
  Com<IDirect3DSurface9> memory;
  canvas->CreateOffscreenPlainSurface(
    kSize, kSize, format.format, D3DPOOL_SYSTEMMEM, &memory, nullptr);

  D3DLOCKED_RECT locked = {};
  Pixels         result;

  if (canvas->GetRenderTargetData(target, memory.ptr())
      != D3D_OK
      || memory->LockRect(&locked, nullptr, D3DLOCK_READONLY)
      != D3D_OK) {
    return result;
  }

  result.reserve(kPixels);

  for (LONG y = 0; y < kSize; y++) {
    const auto* pRow =
      dakt::next(static_cast<const dakt::byte*>(locked.pBits), ptrdifft{y} * locked.Pitch);

    for (const dakt::byte& pixel : dakt::span(pRow, usize{kSize} * format.size)) {
      const auto Offset = static_cast<usize>(dakt::distance(pRow, &pixel));

      if (Offset % format.size != 0U) {
        continue;
      }

      uint64t code = 0U;
      dakt::memcpy(&code, &pixel, format.size);
      Pixel& color = result.emplace_back();

      for (usize i = 0U; i < kChannels; i++) {
        const uint64t Max   = (uint64t{1U} << format.bits[i]) - 1U;
        const auto    Value = static_cast<uint32t>((code >> format.shift[i]) & Max);

        if (format.isFloat) {
          color[i] = fromHalf(Value);
        } else if (Max != 0U) {
          color[i] = static_cast<double>(Value) / static_cast<double>(Max);
        }
      }
    }
  }

  memory->UnlockRect();
  return result;
}

/// @brief Draws columns or rows of different colors, from black to white in one channel and the
///        other way round in others
void drawStripes(const Canvas& canvas, IDirect3DSurface9* target, bool isRows, DWORD samples) {
  constexpr usize            kTriangleVertices = 6U;
  constexpr uint32t          kAlphaFactor      = 7U;

  dakt::vector<WindowVertex> vertices;
  vertices.reserve(usize{kSize} * kTriangleVertices);

  for (LONG i = 0; i < kSize; i++) {
    constexpr uint32t kMax   = 255U;
    const uint32t     Level  = static_cast<uint32t>(i) * kMax / (static_cast<uint32t>(kSize) - 1U);
    const RECT        Stripe = isRows ? RECT{.left = 0, .top = i, .right = kSize, .bottom = i + 1}
                                      : RECT{.left = i, .top = 0, .right = i + 1, .bottom = kSize};
    const Quad        Corners =
      makeQuad(Stripe, D3DCOLOR_ARGB(Level * kAlphaFactor, Level, kMax - Level, Level));
    vertices.insert(vertices.end(),
                    {Corners[0U], Corners[1U], Corners[2U], Corners[2U], Corners[1U], Corners[3U]});
  }

  canvas->SetRenderTarget(0U, target);
  canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  canvas->SetRenderState(D3DRS_MULTISAMPLEMASK, samples);
  canvas->DrawPrimitiveUP(
    D3DPT_TRIANGLELIST, static_cast<UINT>(kSize) * 2U, vertices.data(), sizeof(WindowVertex));
  canvas->SetRenderState(D3DRS_MULTISAMPLEMASK, ~DWORD{0U});
}

/// @brief What single samples of a multisampled target have
struct Samples {
    /// The color of the first samples, and of the others
    Pixels  first;
    Pixels  others;
    uint32t covered = 0U;
    uint32t count   = 1U;

    /// @returns Part of a pixel that has the first color
    [[nodiscard]] auto weight() const -> double {
      return static_cast<double>(covered) / static_cast<double>(count);
    }

    /// @returns The average of a channel
    [[nodiscard]] auto average(usize pixel, usize channel, bool isLinearLight) const -> double {
      const double dFirst = first[pixel][channel];
      const double dOther = others[pixel][channel];

      return isLinearLight && channel != kAlpha
               ? toSrgb(dakt::lerp(toLinear(dOther), toLinear(dFirst), weight()))
               : dakt::lerp(dOther, dFirst, weight());
    }
};

/// @brief How many channels do not have an expected average
struct Mismatches {
    uint32t expected = 0U;
    /// Compared with the average that is not expected
    uint32t other    = 0U;

    /// @brief Compares a pixel
    /// @param from Index of the pixel that it comes from
    void add(const Pixel&        actual,
             const Samples&      samples,
             usize               from,
             const TargetFormat& format,
             bool                isLinearLight) {
      // Hardware is up to 1.9 steps away from the exact average of linear light, as with
      // Microsoft's runtime, and up to 0.75 steps for a few bits
      constexpr double kLinearLimit = 2.0;
      constexpr double kLimit       = 1.0;
      constexpr double kFloatSteps  = 2'048.0;

      for (usize i = 0U; i < kChannels; i++) {
        if (format.bits[i] == 0U) {
          continue;
        }

        const double dSteps =
          format.isFloat ? kFloatSteps : static_cast<double>((1U << format.bits[i]) - 1U);
        const double dLimit = isLinearLight && i != kAlpha ? kLinearLimit : kLimit;
        const auto   IsFar  = [&](bool linear) -> bool {
          return dakt::abs(actual[i] - samples.average(from, i, linear)) * dSteps > dLimit;
        };

        expected += IsFar(isLinearLight) ? 1U : 0U;
        other    += i != kAlpha && IsFar(!isLinearLight) ? 1U : 0U;
      }
    }
};

/// @brief Compares resolved pixels with the expected average
/// @param offset Where the pixels come from
/// @param isLinearLight Which average is expected
void compare(test::Checker&      checker,
             const Pixels&       actual,
             const Samples&      samples,
             const TargetFormat& format,
             const RECT&         area,
             POINT               offset,
             bool                isLinearLight,
             dakt::string_view   what) {
  if (actual.size() != kPixels) {
    checker.check(false, what);
    return;
  }

  Mismatches mismatches;

  for (LONG y = area.top; y < area.bottom; y++) {
    for (LONG x = area.left; x < area.right; x++) {
      const auto To = (static_cast<usize>(y) * usize{kSize}) + static_cast<usize>(x);
      const auto From =
        (static_cast<usize>(y + offset.y) * usize{kSize}) + static_cast<usize>(x + offset.x);
      mismatches.add(actual[To], samples, From, format, isLinearLight);
    }
  }

  checker.check(mismatches.expected == 0U, what);
  // Otherwise the comparison does not tell the two averages apart
  checker.check(mismatches.other != 0U || samples.covered == 0U || samples.covered == samples.count,
                "the other average is another one");
}

/// @brief Resolves a target in all the ways that StretchRect has
void checkCopies(test::Checker&      checker,
                 const Canvas&       canvas,
                 IDirect3DSurface9*  source,
                 const Samples&      samples,
                 const TargetFormat& format) {
  constexpr RECT  kFrom   = {.left = 5, .top = 9, .right = 40, .bottom = 60};
  constexpr POINT kOffset = {.x = -11, .y = 6};
  constexpr RECT  kTo     = {.left   = kFrom.left - kOffset.x,
                             .top    = kFrom.top - kOffset.y,
                             .right  = kFrom.right - kOffset.x,
                             .bottom = kFrom.bottom - kOffset.y};

  const auto Texture = canvas.createTexture(D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT, format.format);
  Com<IDirect3DSurface9> level;
  Texture->GetSurfaceLevel(0U, &level);

  for (const D3DTEXTUREFILTERTYPE Filter : {D3DTEXF_NONE, D3DTEXF_POINT, D3DTEXF_LINEAR}) {
    checker.check(canvas->StretchRect(source, nullptr, level.ptr(), nullptr, Filter) == D3D_OK,
                  "resolve");
    compare(checker,
            read(canvas, level.ptr(), format),
            samples,
            format,
            kEverything,
            {},
            format.isLinearLight,
            format.name);
  }

  canvas->ColorFill(level.ptr(), nullptr, 0U);
  checker.check(canvas->StretchRect(source, &kFrom, level.ptr(), &kTo, D3DTEXF_NONE) == D3D_OK,
                "resolve a part");
  compare(checker,
          read(canvas, level.ptr(), format),
          samples,
          format,
          kTo,
          kOffset,
          format.isLinearLight,
          "a part");

  // The driver only reads 5 and 6 bits with a precision of 8 bits
  if (format.format == D3DFMT_R5G6B5) {
    return;
  }

  // Both 8-bit formats resolve to each other, and other conversions average stored values
  for (const TargetFormat& target : kFormats) {
    if (&target == &format || target.isFloat || target.size != sizeof(D3DCOLOR)) {
      continue;
    }

    const auto Converted = canvas.createTarget(D3DMULTISAMPLE_NONE, target.format);
    checker.check(canvas->StretchRect(source, nullptr, Converted.ptr(), nullptr, D3DTEXF_NONE)
                    == D3D_OK,
                  "resolve to another format");

    // X8R8G8B8 has no alpha, which other formats get as 1
    Samples expected = samples;

    if (format.bits[kAlpha] == 0U) {
      for (Pixel& pixel : expected.first) {
        pixel[kAlpha] = 1.0;
      }

      expected.others = samples.others;

      for (Pixel& pixel : expected.others) {
        pixel[kAlpha] = 1.0;
      }
    }

    compare(checker,
            read(canvas, Converted.ptr(), target),
            expected,
            target,
            kEverything,
            {},
            format.isLinearLight && target.isLinearLight,
            "to another format");
  }
}

/// @brief Gives some samples of every pixel one color and the rest another, and resolves them
void checkFormat(test::Checker&      checker,
                 const Canvas&       canvas,
                 const TargetFormat& format,
                 uint32t             count) {
  const auto Target =
    canvas.createTarget(dakt::bit_cast<D3DMULTISAMPLE_TYPE>(count), format.format);
  const auto Single = canvas.createTarget(D3DMULTISAMPLE_NONE, format.format);

  if (Target == nullptr) {
    checker.check(false, "every sample count is supported");
    return;
  }

  // The states of the draws and of the resolve only change what is stored, not how it is averaged
  for (const DWORD dwSrgbWrite : {0U, 1U}) {
    canvas->SetRenderState(D3DRS_SRGBWRITEENABLE, dwSrgbWrite);

    Samples samples;
    samples.count = count;
    drawStripes(canvas, Single.ptr(), false, ~DWORD{0U});
    samples.first = read(canvas, Single.ptr(), format);
    drawStripes(canvas, Single.ptr(), true, ~DWORD{0U});
    samples.others = read(canvas, Single.ptr(), format);

    for (const uint32t Covered : {0U, 1U, count / 2U, count - 1U}) {
      samples.covered = Covered;
      drawStripes(canvas, Target.ptr(), true, ~DWORD{0U});
      drawStripes(canvas, Target.ptr(), false, (DWORD{1U} << Covered) - 1U);
      checkCopies(checker, canvas, Target.ptr(), samples, format);
    }
  }

  canvas->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
}

/// @brief A white triangle on black, whose edge covers only some samples of a pixel
void checkEdge(test::Checker& checker, const Canvas& canvas, uint32t count) {
  constexpr LONG   kSlope = 3;
  constexpr double kLimit = 2.0;

  const auto       Target = canvas.createTarget(dakt::bit_cast<D3DMULTISAMPLE_TYPE>(count));
  const auto       Single = canvas.createTarget();
  canvas.bind(Target.ptr(), Color::kBlack);
  canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);

  RECT area           = kEverything;
  area.right         /= kSlope;
  const Quad Corners  = makeQuad(area, Color::kWhite);
  canvas->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1U, Corners.data(), sizeof(WindowVertex));
  canvas->StretchRect(Target.ptr(), nullptr, Single.ptr(), nullptr, D3DTEXF_NONE);

  uint32t mixed = 0U;
  uint32t wrong = 0U;

  for (const Pixel& pixel : read(canvas, Single.ptr(), kArgb)) {
    bool bFound = false;

    for (uint32t covered = 0U; covered <= count; covered++) {
      const double dExpected = toSrgb(static_cast<double>(covered) / static_cast<double>(count));
      bFound                 = bFound || dakt::abs(pixel[0U] - dExpected) * kMaxByte <= kLimit;
    }

    mixed += pixel[0U] > 0.0 && pixel[0U] < 1.0 ? 1U : 0U;
    wrong += bFound && pixel[0U] == pixel[1U] && pixel[1U] == pixel[2U] ? 0U : 1U;
  }

  checker.check(mixed >= static_cast<uint32t>(kSize) / 2U, "the edge is smooth");
  checker.check(wrong == 0U, "every pixel of the edge is a part of white in linear light");
}

/// @brief Resolves a target right after it was cleared, which needs no resolve
void checkClear(test::Checker& checker, const Canvas& canvas) {
  constexpr D3DCOLOR kColor = 0x4080'C020U;

  const auto         Target = canvas.createTarget(D3DMULTISAMPLE_4_SAMPLES);
  const auto         Single = canvas.createTarget();

  for (const DWORD dwSrgbWrite : {0U, 1U}) {
    canvas->SetRenderState(D3DRS_SRGBWRITEENABLE, dwSrgbWrite);
    canvas.bind(Single.ptr(), kColor);
    const Pixels Expected = read(canvas, Single.ptr(), kArgb);

    canvas.bind(Single.ptr(), Color::kNone);
    canvas.bind(Target.ptr(), kColor);
    canvas->StretchRect(Target.ptr(), nullptr, Single.ptr(), nullptr, D3DTEXF_NONE);
    checker.check(!Expected.empty() && read(canvas, Single.ptr(), kArgb) == Expected,
                  "the color of a clear");
  }

  canvas->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
}

/// @returns The sample of depth and stencil that Microsoft's Direct3D 9 takes on Nvidia's driver
auto getDepthSample(uint32t count) -> uint32t {
  constexpr uint32t kSampleOf4 = 3U;
  constexpr uint32t kSampleOf8 = 6U;

  switch (count) {
    case 2U: return 0U;
    case 4U: return kSampleOf4;
    default: return kSampleOf8;
  }
}

/// @brief Gives every sample another depth and stencil value, and resolves them
void checkDepth(test::Checker& checker, const Canvas& canvas, D3DFORMAT format, uint32t count) {
  constexpr float              kDepthStep = 0.1F;
  constexpr DWORD              kNoStencil = 0xAAU;

  const auto                   Samples    = dakt::bit_cast<D3DMULTISAMPLE_TYPE>(count);
  const bool                   bStencil   = format == D3DFMT_D24S8;
  const test::draw::Image      White(Color::kWhite);
  const Com<IDirect3DSurface9> Target = canvas.createTarget(Samples);
  const Com<IDirect3DSurface9> Single = canvas.createTarget();
  Com<IDirect3DSurface9>       source;
  Com<IDirect3DSurface9>       resolved;

  canvas->CreateDepthStencilSurface(kSize, kSize, format, Samples, 0U, FALSE, &source, nullptr);
  canvas->CreateDepthStencilSurface(
    kSize, kSize, format, D3DMULTISAMPLE_NONE, 0U, FALSE, &resolved, nullptr);

  if (Target == nullptr || source == nullptr || resolved == nullptr) {
    checker.check(false, "every sample count is supported");
    return;
  }

  canvas.bind(Target.ptr());
  canvas->SetDepthStencilSurface(source.ptr());
  canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  canvas->SetRenderState(D3DRS_ZFUNC, D3DCMP_ALWAYS);
  canvas->SetRenderState(D3DRS_STENCILENABLE, bStencil ? TRUE : FALSE);
  canvas->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);

  const auto DepthOf = [](uint32t sample) -> float {
    return static_cast<float>(sample + 1U) * kDepthStep;
  };

  for (uint32t i = 0U; i < count; i++) {
    canvas->SetRenderState(D3DRS_STENCILREF, i);
    canvas->SetRenderState(D3DRS_MULTISAMPLEMASK, DWORD{1U} << i);
    canvas.drawQuad(kEverything, Color::kWhite, DepthOf(i));
  }

  canvas->SetRenderState(D3DRS_MULTISAMPLEMASK, ~DWORD{0U});
  canvas->SetDepthStencilSurface(nullptr);
  canvas.bind(Single.ptr());
  canvas->SetDepthStencilSurface(resolved.ptr());
  canvas->Clear(0U,
                nullptr,
                bStencil ? D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL : D3DCLEAR_ZBUFFER,
                0U,
                1.0F,
                kNoStencil);
  checker.check(canvas->StretchRect(source.ptr(), nullptr, resolved.ptr(), nullptr, D3DTEXF_LINEAR)
                  == D3D_OK,
                "resolve depth");

  // Only draws where both are what the sample has
  canvas->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
  canvas->SetRenderState(D3DRS_ZFUNC, D3DCMP_EQUAL);
  canvas->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
  canvas->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
  canvas->SetRenderState(D3DRS_STENCILREF, getDepthSample(count));
  canvas.drawQuad(kEverything, Color::kWhite, DepthOf(getDepthSample(count)));
  checker.check(canvas.read(Single.ptr()) == White, "depth and stencil of one sample");

  canvas.reset();
}

/// @brief Resolves stencil after commands of every kind that write it
///
/// The device only resolves the bits that it knows to be used, so it must not forget one.
void checkStencilBits(test::Checker& checker, const Canvas& canvas, uint32t count) {
  constexpr DWORD              kCleared   = 0xC5U;
  constexpr DWORD              kReference = 0x12U;
  constexpr DWORD              kLowBits   = 0x0FU;
  constexpr DWORD              kReplaced  = (kCleared & ~kLowBits) | (kReference & kLowBits);
  constexpr DWORD              kPartValue = 0x40U;
  constexpr DWORD              kAllBits   = 0xFFU;

  const auto                   Samples    = dakt::bit_cast<D3DMULTISAMPLE_TYPE>(count);
  const test::draw::Image      White(Color::kWhite);
  const Com<IDirect3DSurface9> Target = canvas.createTarget(Samples);
  const Com<IDirect3DSurface9> Single = canvas.createTarget();
  Com<IDirect3DSurface9>       source;
  Com<IDirect3DSurface9>       resolved;

  canvas->CreateDepthStencilSurface(
    kSize, kSize, D3DFMT_D24S8, Samples, 0U, FALSE, &source, nullptr);
  canvas->CreateDepthStencilSurface(
    kSize, kSize, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0U, FALSE, &resolved, nullptr);

  canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);

  const auto Attach = [&canvas](const Com<IDirect3DSurface9>& target,
                                const Com<IDirect3DSurface9>& depth) -> void {
    canvas->SetDepthStencilSurface(nullptr);
    canvas.bind(target.ptr());
    canvas->SetDepthStencilSurface(depth.ptr());
    canvas->SetRenderState(D3DRS_STENCILENABLE, TRUE);
  };

  const auto Clear = [&](DWORD value, dakt::span<const D3DRECT> rects) -> void {
    Attach(Target, source);
    canvas->Clear(static_cast<DWORD>(rects.size()),
                  rects.empty() ? nullptr : rects.data(),
                  D3DCLEAR_STENCIL,
                  0U,
                  1.0F,
                  value);
  };

  const auto Draw =
    [&](D3DSTENCILOP op, D3DCMPFUNC func, DWORD reference, DWORD writeMask) -> void {
    Attach(Target, source);
    canvas->SetRenderState(D3DRS_STENCILPASS, op);
    canvas->SetRenderState(D3DRS_STENCILFUNC, func);
    canvas->SetRenderState(D3DRS_STENCILREF, reference);
    canvas->SetRenderState(D3DRS_STENCILWRITEMASK, writeMask);
    canvas.drawQuad(kEverything, Color::kWhite);
  };

  // Resolves, and draws where the value is one of those that are expected
  const auto Check = [&](dakt::span<const DWORD> values, dakt::string_view what) -> void {
    canvas->StretchRect(source.ptr(), nullptr, resolved.ptr(), nullptr, D3DTEXF_NONE);
    Attach(Single, resolved);
    canvas->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
    canvas->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);

    for (const DWORD dwValue : values) {
      canvas->SetRenderState(D3DRS_STENCILREF, dwValue);
      canvas.drawQuad(kEverything, Color::kWhite);
    }

    checker.check(canvas.read(Single.ptr()) == White, what);
  };

  Clear(kCleared, {});
  Check(dakt::array{kCleared}, "stencil after a clear");

  Draw(D3DSTENCILOP_REPLACE, D3DCMP_ALWAYS, kReference, kLowBits);
  Check(dakt::array{kReplaced}, "stencil after a part of the bits was replaced");

  Draw(D3DSTENCILOP_INCR, D3DCMP_ALWAYS, 0U, kAllBits);
  Check(dakt::array{kReplaced + 1U}, "stencil after counting from an unknown value");

  Clear(0U, {});
  Check(dakt::array{DWORD{0U}}, "stencil without any bit");

  Draw(D3DSTENCILOP_INCR, D3DCMP_EQUAL, 0U, kAllBits);
  Check(dakt::array{DWORD{1U}}, "stencil after counting from 0");

  // The bits outside of the part have to stay known
  constexpr D3DRECT kPart = {.x1 = 0, .y1 = 0, .x2 = kSize / 2, .y2 = kSize};
  Clear(kPartValue, dakt::span(&kPart, 1U));
  Check(dakt::array{kPartValue, DWORD{1U}}, "stencil after a part was cleared");

  // Only the reference changes between the draws
  Draw(D3DSTENCILOP_REPLACE, D3DCMP_ALWAYS, 1U, kAllBits);
  canvas->SetRenderState(D3DRS_STENCILREF, kReference);
  canvas.drawQuad(kEverything, Color::kWhite);
  Check(dakt::array{kReference}, "stencil after another reference");

  canvas.reset();
}

void checkAll(test::Checker& checker, RealDevice& real) {
  constexpr uint32t kMostSamples = 8U;

  const DeviceSetup Setup(real.device());
  const Canvas      Target(Setup);

  for (uint32t count = 2U; count <= kMostSamples; count *= 2U) {
    // Again at the end, since a resolve can change how the driver does later ones
    for (const TargetFormat& format : kFormats) {
      checkFormat(checker, Target, format, count);
    }

    checkFormat(checker, Target, kXrgb, count);
    checkEdge(checker, Target, count);

    for (const D3DFORMAT Format : {D3DFMT_D24S8, D3DFMT_D24X8, D3DFMT_D16}) {
      checkDepth(checker, Target, Format, count);
    }

    checkStencilBits(checker, Target, count);

    real.checkMessages("resolves");
  }

  checkClear(checker, Target);
  real.checkMessages("clears");
  Setup->flush();
}

void run(test::Checker& checker) {
  const auto CheckAll = [&checker](RealDevice& real) -> void { checkAll(checker, real); };

  test::real::forEachModel(checker, CheckAll);
  // Resolves that become a part of the render pass before them
  test::real::forEachModel(checker, CheckAll, {.config = "swvk.tilerMode = True"});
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
