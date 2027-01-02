/// @file sample_count_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares what multisampled targets show with the option d3d9.dlaa with single-sampled
///        ones without it, on the driver of the machine
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <array>
#include <cstdlib>
#include <string_view>
#include <utility>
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
using test::draw::Image;
using test::draw::kEverything;
using test::draw::kHalf;
using test::draw::kSize;
using test::draw::makeQuad;
using test::draw::Quad;
using test::draw::WindowVertex;
using test::real::RealDevice;

/// Depth of the triangles of the scene, from the back to the front
constexpr float kBack      = 0.75F;
constexpr float kMiddle    = 0.5F;
constexpr float kFront     = 0.25F;

/// Stencil value where the scene drew its first triangle
constexpr DWORD kReference = 0x5AU;

/// @brief States that only matter with several samples
struct SampleStates {
    dakt::string_view name;
    BOOL              isAntialiased = TRUE;
    DWORD             mask          = ~DWORD{0U};
    /// The way of Nvidia's driver to ask for alpha to coverage
    bool isAlphaToCoverage          = false;
};

constexpr auto kStates = dakt::to_array<SampleStates>({
 {.name = "defaults"},
 {.name = "no antialiasing", .isAntialiased = FALSE},
 // With a single sample, this would draw nothing if it was used
 {.name = "sample mask", .mask = 0xEU},
 {.name = "alpha to coverage", .isAlphaToCoverage = true},
});

/// @brief The pictures of a scene
struct Result {
    Image color                                                = Image(Color::kNone);
    /// White where the resolved depth buffer has the depth of the triangle in the middle
    Image depth                                                = Image(Color::kNone);
    /// White where the resolved depth buffer has the stencil value of the first triangle
    Image              stencil                                 = Image(Color::kNone);

    [[nodiscard]] auto operator==(const Result&) const -> bool = default;
};

/// @brief Draws the upper left half of a rectangle, whose edge crosses pixels
void drawTriangle(const Canvas& canvas, const RECT& area, D3DCOLOR color, float z) {
  const Quad Corners = makeQuad(area, color, z);
  canvas->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1U, Corners.data(), sizeof(WindowVertex));
}

/// @brief Draws triangles that hide each other, one that is blended and one with an alpha test
void drawScene(const Canvas& canvas, const SampleStates& states) {
  constexpr LONG     kThird       = kSize / 3;
  constexpr RECT     kNarrow      = {.left = 0, .top = 0, .right = kThird, .bottom = kSize};
  constexpr RECT     kFlat        = {.left = 0, .top = 0, .right = kSize, .bottom = kThird};
  constexpr RECT     kWide        = {.left = 0, .top = 0, .right = kSize, .bottom = kSize};
  constexpr D3DCOLOR kTransparent = 0x80FF'FF00U;
  constexpr DWORD    kAlphaLimit  = 0x90U;
  const DWORD        dwAlphaToCoverage =
    states.isAlphaToCoverage ? MAKEFOURCC('A', 'T', 'O', 'C') : DWORD{D3DFMT_UNKNOWN};

  canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  canvas->SetRenderState(D3DRS_MULTISAMPLEANTIALIAS, static_cast<DWORD>(states.isAntialiased));
  canvas->SetRenderState(D3DRS_MULTISAMPLEMASK, states.mask);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  canvas->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
  canvas->SetRenderState(D3DRS_STENCILENABLE, TRUE);
  canvas->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
  canvas->SetRenderState(D3DRS_STENCILREF, kReference);
  drawTriangle(canvas, kNarrow, Color::kRed, kMiddle);

  canvas->SetRenderState(D3DRS_STENCILENABLE, FALSE);
  drawTriangle(canvas, kWide, Color::kGreen, kBack);
  drawTriangle(canvas, kFlat, Color::kBlue, kFront);

  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
  canvas->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
  canvas->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
  canvas->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
  drawTriangle(
    canvas, {.left = kHalf, .top = kHalf, .right = kSize, .bottom = kSize}, kTransparent, kFront);
  canvas->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);

  // The test rejects all of it. Alpha to coverage would keep a half.
  canvas->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
  canvas->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
  canvas->SetRenderState(D3DRS_ALPHAREF, kAlphaLimit);
  canvas->SetRenderState(D3DRS_ADAPTIVETESS_Y, dwAlphaToCoverage);
  drawTriangle(canvas, kEverything, kTransparent, kFront);
  canvas->SetRenderState(D3DRS_ADAPTIVETESS_Y, D3DFMT_UNKNOWN);
  canvas->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
}

/// @brief Draws the scene, copies color and depth like the game, and looks at both
auto render(test::Checker&      checker,
            const Canvas&       canvas,
            D3DMULTISAMPLE_TYPE samples,
            const SampleStates& states) -> Result {
  constexpr DWORD kEveryPart = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;

  Result          result;
  const auto      Target   = canvas.createTarget(samples);
  const auto      Depth    = canvas.createDepth(kSize, samples);
  const auto      Resolved = canvas.createDepth();
  const auto      Shown    = canvas.createTarget();

  auto            desc     = D3DSURFACE_DESC();
  checker.check(Target != nullptr && Depth != nullptr, states.name);
  checker.check(Target->GetDesc(&desc) == D3D_OK && desc.MultiSampleType == samples, "color");
  checker.check(Depth->GetDesc(&desc) == D3D_OK && desc.MultiSampleType == samples, "depth");

  canvas->SetRenderTarget(0U, Target.ptr());
  canvas->SetDepthStencilSurface(Depth.ptr());
  canvas->Clear(0U, nullptr, kEveryPart, Color::kBlack, 1.0F, 0U);
  drawScene(canvas, states);

  checker.check(canvas->StretchRect(Depth.ptr(), nullptr, Resolved.ptr(), nullptr, D3DTEXF_NONE)
                  == D3D_OK,
                "copy depth");
  result.color = canvas.read(Target.ptr());

  // Only draws where the copy has the value
  canvas.reset();
  canvas.bind(Shown.ptr());
  canvas->SetDepthStencilSurface(Resolved.ptr());
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  canvas->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
  canvas->SetRenderState(D3DRS_ZFUNC, D3DCMP_EQUAL);
  canvas.drawQuad(kEverything, Color::kWhite, kMiddle);
  result.depth = canvas.read(Shown.ptr());

  canvas->Clear(0U, nullptr, D3DCLEAR_TARGET, Color::kBlack, 1.0F, 0U);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
  canvas->SetRenderState(D3DRS_STENCILENABLE, TRUE);
  canvas->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
  canvas->SetRenderState(D3DRS_STENCILREF, kReference);
  canvas.drawQuad(kEverything, Color::kWhite);
  result.stencil = canvas.read(Shown.ptr());

  canvas.reset();
  return result;
}

void run(test::Checker& checker) {
  const Image          Black(Color::kBlack);
  const Image          White(Color::kWhite);
  dakt::vector<Result> expected;

  // Single-sampled, without the option. The model of descriptors does not matter.
  test::real::forEachModel(checker, [&](RealDevice& real) -> void {
    const DeviceSetup    Setup(real.device());
    const Canvas         Target(Setup);
    dakt::vector<Result> results;

    for (const SampleStates& states : kStates) {
      results.push_back(render(checker, Target, D3DMULTISAMPLE_NONE, states));
      const Result& single = results.back();

      checker.check(single.color
                      != Black
                      && single.depth
                      != Black
                      && single.depth
                      != White
                      && single.stencil
                      != Black
                      && single.stencil
                      != White,
                    "there is something to compare");

      // Without D3DRS_MULTISAMPLEANTIALIAS, all samples of a pixel are the same
      const bool bSame =
        render(checker, Target, D3DMULTISAMPLE_4_SAMPLES, states).color == single.color;
      checker.check(bSame == (states.isAntialiased == FALSE), "multisampled without the option");
    }

    checker.check(expected.empty() || results == expected, "the same in every model");
    expected = dakt::move(results);
    real.checkMessages("without the option");
    Setup->flush();
  });

  test::real::forEachModel(
    checker,
    [&](RealDevice& real) -> void {
      const DeviceSetup Setup(real.device());
      const Canvas      Target(Setup);
      usize             index = 0U;

      for (const SampleStates& states : kStates) {
        const Result& single  = expected.at(index);
        index                += 1U;

        for (const D3DMULTISAMPLE_TYPE Samples :
             {D3DMULTISAMPLE_NONE, D3DMULTISAMPLE_4_SAMPLES, D3DMULTISAMPLE_8_SAMPLES}) {
          checker.check(render(checker, Target, Samples, states) == single, states.name);
        }
      }

      real.checkMessages("with the option");
      Setup->flush();
    },
    {.config = "d3d9.dlaa = True; d3d9.dlaaEvaluate = False"});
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
