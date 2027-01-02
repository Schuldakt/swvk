/// @file anisotropy_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws a floor at a flat angle with and without anisotropic filtering, on the real driver,
///        and measures which mips are taken
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::DeviceSetup;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::Image;
using test::draw::kEverything;
using test::draw::kHalf;
using test::draw::kSize;
using test::draw::makeQuad;
using test::real::RealDevice;

constexpr float kNoBias        = 0.0F;
constexpr float kInterfaceBias = -0.75F;
constexpr DWORD kMost          = 16U;

/// @brief One floor with each kind of sampler
struct Pictures {
    Image linear{Color::kNone};
    Image requested{Color::kNone};
    Image withBias{Color::kNone};
    Image withoutMips{Color::kNone};
    Image oneLevel{Color::kNone};
};

/// @returns A texture of black and white squares
auto createChecker(const Canvas& canvas, bool hasMips) -> Com<IDirect3DTexture9> {
  constexpr LONG kSquare = 8;

  Image          image(Color::kBlack);

  for (LONG y = 0; y < kSize; y++) {
    for (LONG x = 0; x < kSize; x++) {
      if (((x / kSquare) + (y / kSquare)) % 2 != 0) {
        image.at(x, y) = Color::kWhite;
      }
    }
  }

  Com<IDirect3DTexture9> texture = canvas.createTexture(hasMips ? D3DUSAGE_AUTOGENMIPMAP : 0U,
                                                        D3DPOOL_MANAGED,
                                                        D3DFMT_A8R8G8B8,
                                                        kSize,
                                                        hasMips ? 0U : 1U);
  Canvas::write(*texture.ptr(), image);
  return texture;
}

/// @brief Draws a floor that goes from the lower edge of the picture into the distance
auto drawFloor(const Canvas&        canvas,
               IDirect3DTexture9*   texture,
               D3DTEXTUREFILTERTYPE minFilter,
               D3DTEXTUREFILTERTYPE mipFilter,
               float                bias) -> Image {
  constexpr float kFarDepth = 8.0F;
  constexpr float kFarLeft  = -3.5F;
  constexpr float kFarRight = 4.5F;
  constexpr float kFarAway  = 14.0F;

  const auto      Target    = canvas.createTarget();
  auto            vertices  = makeQuad(kEverything, Color::kWhite);

  // The upper two vertices are eight times as far away as the lower ones
  vertices[0U].rhw          = 1.0F / kFarDepth;
  vertices[0U].u            = kFarLeft;
  vertices[0U].v            = kFarAway;
  vertices[1U].rhw          = 1.0F / kFarDepth;
  vertices[1U].u            = kFarRight;
  vertices[1U].v            = kFarAway;
  vertices[2U].v            = 0.0F;
  vertices[3U].v            = 0.0F;

  canvas.bind(Target.ptr());
  canvas.showTexture(texture);
  canvas->SetSamplerState(0U, D3DSAMP_MINFILTER, minFilter);
  canvas->SetSamplerState(0U, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
  canvas->SetSamplerState(0U, D3DSAMP_MIPFILTER, mipFilter);
  canvas->SetSamplerState(0U, D3DSAMP_MIPMAPLODBIAS, dakt::bit_cast<DWORD>(bias));
  canvas->SetSamplerState(0U, D3DSAMP_MAXANISOTROPY, minFilter == D3DTEXF_ANISOTROPIC ? kMost : 1U);
  canvas->DrawPrimitiveUP(
    D3DPT_TRIANGLESTRIP, 2U, vertices.data(), sizeof(test::draw::WindowVertex));

  Image result = canvas.read(Target.ptr());
  canvas.reset();
  return result;
}

auto drawAll(const RealDevice& real) -> Pictures {
  const DeviceSetup Setup(real.device());
  const Canvas      Target(Setup);
  const auto        Mips   = createChecker(Target, true);
  const auto        Single = createChecker(Target, false);

  Pictures          result;
  result.linear    = drawFloor(Target, Mips.ptr(), D3DTEXF_LINEAR, D3DTEXF_LINEAR, kNoBias);
  result.requested = drawFloor(Target, Mips.ptr(), D3DTEXF_ANISOTROPIC, D3DTEXF_LINEAR, kNoBias);
  result.withBias  = drawFloor(Target, Mips.ptr(), D3DTEXF_LINEAR, D3DTEXF_LINEAR, kInterfaceBias);
  result.withoutMips = drawFloor(Target, Mips.ptr(), D3DTEXF_LINEAR, D3DTEXF_NONE, kNoBias);
  result.oneLevel    = drawFloor(Target, Single.ptr(), D3DTEXF_LINEAR, D3DTEXF_LINEAR, kNoBias);
  Setup->flush();
  return result;
}

/// @returns How far the pixels of some rows are from the average of black and white, 0 to 1
auto contrastOf(const Image& image, LONG first, LONG last) -> double {
  constexpr uint32t kChannel = 0xFFU;
  constexpr double  kMiddle  = 127.5;

  double            sum      = 0.0;

  for (LONG y = first; y < last; y++) {
    for (LONG x = 0; x < kSize; x++) {
      const double dDifference  = static_cast<double>(image.at(x, y) & kChannel) - kMiddle;
      sum                      += dDifference < 0.0 ? -dDifference : dDifference;
    }
  }

  return sum / (kMiddle * static_cast<double>((last - first) * kSize));
}

/// @returns The pictures on each descriptor model that can be validated
auto drawModels(test::Checker& checker, const char* config) -> dakt::vector<Pictures> {
  dakt::vector<Pictures> result;

  test::real::forEachModel(checker,
                           [&result](const RealDevice& real) -> void {
                             // The layer has false reports for the fixed function there, see
                             // draw_real_test.cxx
                             if (test::real::modelOf(*real.device())
                                 != test::real::Model::kLegacy
                                 || !real.isValidated()) {
                               result.push_back(drawAll(real));
                             }
                           },
                           {.config = config});
  return result;
}

/// Value of a mip in the texture of createLevels(), for each level
constexpr uint32t kLevelStep = 40U;

/// @returns A texture whose mips each have one gray, so that a pixel tells the level it is from
auto createLevels(const Canvas& canvas) -> Com<IDirect3DTexture9> {
  constexpr uint32t      kEveryChannel = 0x0001'0101U;

  Com<IDirect3DTexture9> texture =
    canvas.createTexture(D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT, D3DFMT_A8R8G8B8, kSize, 0U);

  for (uint32t level = 0U; level < texture->GetLevelCount(); level++) {
    const D3DCOLOR Gray = Color::kBlack | (dakt::min(level * kLevelStep, 0xFFU) * kEveryChannel);
    Com<IDirect3DSurface9> surface;
    texture->GetSurfaceLevel(level, &surface);
    canvas->ColorFill(surface.ptr(), nullptr, Gray);
  }

  return texture;
}

/// @brief Draws a texture so that a pixel is as many texels wide and high everywhere
auto drawEven(const Canvas&        canvas,
              IDirect3DTexture9*   texture,
              float                texelsAcross,
              float                texelsDown,
              D3DTEXTUREFILTERTYPE minFilter,
              DWORD                anisotropy) -> Image {
  const auto Target   = canvas.createTarget();
  auto       vertices = makeQuad(kEverything, Color::kWhite);

  for (test::draw::WindowVertex& vertex : vertices) {
    vertex.u *= texelsAcross;
    vertex.v *= texelsDown;
  }

  canvas.bind(Target.ptr());
  canvas.showTexture(texture);
  canvas->SetSamplerState(0U, D3DSAMP_MINFILTER, minFilter);
  canvas->SetSamplerState(0U, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
  canvas->SetSamplerState(0U, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
  canvas->SetSamplerState(0U, D3DSAMP_MAXANISOTROPY, anisotropy);
  canvas->DrawPrimitiveUP(
    D3DPT_TRIANGLESTRIP, 2U, vertices.data(), sizeof(test::draw::WindowVertex));

  Image result = canvas.read(Target.ptr());
  canvas.reset();
  return result;
}

/// @returns The gray of the pixel in the middle
auto grayOf(const Image& image) -> double {
  constexpr uint32t kChannel = 0xFFU;
  return static_cast<double>(image.at(kHalf, kHalf) & kChannel);
}

/// @returns Whether the tests of the textures can run on the device, see drawModels()
auto canDraw(const RealDevice& real) -> bool {
  return test::real::modelOf(*real.device()) != test::real::Model::kLegacy || !real.isValidated();
}

/// @brief The mips of strong anisotropy are those that Microsoft's Direct3D 9 takes
///
/// From 8 on, NVIDIA's Direct3D 9 driver only blends two mips in the middle half between them.
/// Measured on an RTX 4080 with driver 621.47, whose Vulkan driver needs the bias for that.
void checkMips(test::Checker& checker) {
  constexpr double      kTolerance = 0.06;
  static constexpr auto kLevels = dakt::to_array<float>({0.1F, 0.4F, 0.5F, 0.6F, 0.9F, 1.4F, 2.6F});
  static constexpr auto kStretch = dakt::to_array<float>({1.0F, 4.0F});

  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    if (!canDraw(real)
        || !real.device()->adapter()->matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY)) {
      return;
    }

    const DeviceSetup Setup(real.device());
    const Canvas      Target(Setup);
    const auto        Texture = createLevels(Target);

    for (const float fLevel : kLevels) {
      for (const float fStretch : kStretch) {
        const float  fTexels   = dakt::exp2(fLevel);
        const double dWhole    = dakt::floor(double{fLevel});
        const double dFraction = double{fLevel} - dWhole;
        const double dExpected = dWhole + dakt::clamp((2.0 * dFraction) - 0.5, 0.0, 1.0);

        for (const DWORD dwAnisotropy : {DWORD{8U}, kMost}) {
          const double dGray = grayOf(drawEven(
            Target, Texture.ptr(), fTexels, fTexels * fStretch, D3DTEXF_ANISOTROPIC, dwAnisotropy));
          checker.check(dakt::abs((dGray / kLevelStep) - dExpected) < kTolerance,
                        "the mips of Microsoft's Direct3D 9");
        }
      }
    }

    Setup->flush();
  });
}

/// @brief The option for the bias, and where it does nothing
void checkBiasOption(test::Checker& checker) {
  constexpr double kTolerance = 0.1;
  constexpr float  kLevel     = 1.6F;
  constexpr DWORD  kWeak      = 4U;

  /// @brief Grays with strong and weak anisotropy, and without any
  struct Grays {
      double strong = 0.0;
      double weak   = 0.0;
      double none   = 0.0;
  };

  const auto Draw = [&checker](const char* config) -> dakt::vector<Grays> {
    dakt::vector<Grays> result;

    test::real::forEachModel(
      checker,
      [&result](const RealDevice& real) -> void {
        if (canDraw(real)) {
          const DeviceSetup Setup(real.device());
          const Canvas      Target(Setup);
          const auto        Texture = createLevels(Target);
          const float       fTexels = dakt::exp2(kLevel);
          const auto        GrayOf  = [&](D3DTEXTUREFILTERTYPE filter, DWORD anisotropy) -> double {
            return grayOf(drawEven(Target, Texture.ptr(), fTexels, fTexels, filter, anisotropy));
          };
          result.push_back({.strong = GrayOf(D3DTEXF_ANISOTROPIC, kMost),
                            .weak   = GrayOf(D3DTEXF_ANISOTROPIC, kWeak),
                            .none   = GrayOf(D3DTEXF_LINEAR, 1U)});
          Setup->flush();
        }
      },
      {.config = config});
    return result;
  };

  const auto Off   = Draw("d3d9.samplerAnisotropy = 0; d3d9.anisotropyLodBias = 0.0");
  const auto Sharp = Draw("d3d9.samplerAnisotropy = 0; d3d9.anisotropyLodBias = -1.0");

  checker.check(!Off.empty() && Off.size() == Sharp.size(), "there are pictures");

  for (usize i = 0U; i < dakt::min(Off.size(), Sharp.size()); i++) {
    const double dLevels = (Off[i].strong - Sharp[i].strong) / kLevelStep;
    checker.check(dakt::abs(dLevels - 1.0) < kTolerance, "a bias of -1 is one level");
    checker.check(Off[i].weak == Sharp[i].weak, "not with an anisotropy of 4");
    checker.check(Off[i].none == Sharp[i].none, "not without anisotropy");
  }
}

/// @brief A level that the shader chooses is the one that is read, with and without DLAA
///
/// Vulkan adds the bias of the sampler to it, which Direct3D 9 does with that of the application.
void checkExplicitLevel(test::Checker& checker) {
  constexpr double kTolerance                   = 0.05;
  constexpr float  kLevel                       = 3.0F;
  constexpr float  kGameBias                    = 0.5F;
  constexpr float  kDlaaBias                    = -0.5F;
  // The level of the hardware is that of drawEven(), the other one is in c1.w
  static constexpr dakt::array<float, 4> kZero  = {};
  static constexpr dakt::array<float, 4> kDepth = {0.0F, 0.0F, 0.0F, kLevel};

  test::real::forEachModel(
    checker,
    [&checker](const RealDevice& real) -> void {
      if (!canDraw(real)) {
        return;
      }

      const DeviceSetup        Setup(real.device());
      const Canvas             Target(Setup);
      const test::d3d9::Access Internals(Setup.device());
      const auto               Texture = createLevels(Target);
      const float              fTexels = dakt::exp2(kLevel);

      const auto               LevelOf = [&](bool isExplicit, bool isDlaa, float bias) -> double {
        const auto Shader = Target.createPixelShader(test::draw::makeTextureShader(isExplicit));
        Internals.applyDlaaActivity(isDlaa);
        Target->SetPixelShader(Shader.ptr());
        Target->SetPixelShaderConstantF(0U, kZero.data(), 1U);
        Target->SetPixelShaderConstantF(1U, kDepth.data(), 1U);
        Target->SetSamplerState(0U, D3DSAMP_MIPMAPLODBIAS, dakt::bit_cast<DWORD>(bias));
        const Image Picture = drawEven(Target, Texture.ptr(), fTexels, fTexels, D3DTEXF_LINEAR, 1U);
        Target->SetPixelShader(nullptr);
        return grayOf(Picture) / kLevelStep;
      };

      const auto IsNear = [](double level, float expected) -> bool {
        return dakt::abs(level - double{expected}) < kTolerance;
      };

      for (const float fBias : {kNoBias, kGameBias}) {
        checker.check(IsNear(LevelOf(true, false, fBias), kLevel + fBias),
                      "the level of the shader");
        checker.check(IsNear(LevelOf(true, true, fBias), kLevel + fBias), "the same with DLAA");
        checker.check(IsNear(LevelOf(false, false, fBias), kLevel + fBias), "that of the hardware");
        checker.check(IsNear(LevelOf(false, true, fBias), kLevel + fBias + kDlaaBias),
                      "is finer with DLAA");
      }

      Setup->flush();
    },
    {.config = "d3d9.samplerAnisotropy = 0"});
}

/// @brief Textures with one level are filtered as well, if and only if the application asks for it
void checkOneLevel(test::Checker& checker) {
  // A row of pixels covers a row of black and one of white texels
  constexpr LONG   kBand   = 4;
  constexpr float  kRows   = 8.0F;
  constexpr double kMiddle = 127.5;
  constexpr double kNear   = 20.0;
  constexpr double kFar    = 100.0;

  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    if (!canDraw(real)) {
      return;
    }

    const DeviceSetup Setup(real.device());
    const Canvas      Target(Setup);
    const auto        Texture = Target.createTexture(0U, D3DPOOL_MANAGED);
    Image             bands(Color::kBlack);

    for (LONG y = 0; y < kSize; y += 2 * kBand) {
      bands.fill(
        {.left = 0, .top = y + (kBand / 2), .right = kSize, .bottom = y + (kBand / 2) + kBand},
        Color::kWhite);
    }

    Canvas::write(*Texture.ptr(), bands);

    const auto Distance = [&](D3DTEXTUREFILTERTYPE filter, DWORD anisotropy) -> double {
      return dakt::abs(grayOf(drawEven(Target, Texture.ptr(), 1.0F, kRows, filter, anisotropy))
                       - kMiddle);
    };

    checker.check(Distance(D3DTEXF_LINEAR, 1U) > kFar, "a linear filter sees one of the bands");
    checker.check(Distance(D3DTEXF_LINEAR, kMost) > kFar, "and is not made anisotropic");
    checker.check(Distance(D3DTEXF_ANISOTROPIC, kMost) < kNear, "the application asks: both bands");
    Setup->flush();
  });
}

void run(test::Checker& checker) {
  checkMips(checker);
  checkBiasOption(checker);
  checkExplicitLevel(checker);
  checkOneLevel(checker);

  constexpr LONG   kFarRows   = kHalf / 2;
  constexpr double kClearly   = 1.25;

  const auto       Forced     = drawModels(checker, "d3d9.samplerAnisotropy = 16");
  const auto       Controlled = drawModels(checker, "");

  checker.check(!Forced.empty() && Forced.size() == Controlled.size(), "there are pictures");

  for (usize i = 0U; i < dakt::min(Forced.size(), Controlled.size()); i++) {
    const Pictures& forced     = Forced[i];
    const Pictures& plain      = Controlled[i];
    const double    dForced    = contrastOf(forced.linear, kFarRows, kHalf);
    const double    dTrilinear = contrastOf(plain.linear, kFarRows, kHalf);

    dakt::cout
      << "  contrast in the distance: "
      << dTrilinear
      << " at 1x, "
      << dForced
      << " at 16x\n";
    checker.check(dForced > kClearly * dTrilinear, "16x keeps the squares in the distance");
    checker.check(forced.linear == plain.requested, "as if the application had asked for it");
    checker.check(forced.requested == plain.requested, "which still works");
    checker.check(forced.withBias == plain.withBias, "not with a bias");
    checker.check(forced.withoutMips == plain.withoutMips, "not without a mip filter");
    checker.check(forced.oneLevel == plain.oneLevel, "not with one level");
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
