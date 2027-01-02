/// @file dlaa_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws a small scene with two cameras, and looks at the debug views, on the driver of the
///        machine
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <array>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <tuple>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_object.hxx>
#include <d3d9/dlaa_scene.hxx>
#include <d3d9/draw_canvas.hxx>
#include <d3d9/include.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::d3d9 {

struct Dlaa {
    using Type = dakt::unique_ptr<D3D9Dlaa> D3D9DeviceEx::*;
    friend auto                             memberOf(Dlaa tag) noexcept -> Type;
};

struct DrawState {
    using Type = void (D3D9DeviceEx::*)(D3D9Surface&, const DlaaFrame&);
    friend auto       memberOf(DrawState tag) noexcept -> Type;
};

template struct Expose<Dlaa, &D3D9DeviceEx::m_dlaa>;
template struct Expose<DrawState, &D3D9DeviceEx::drawDlaaState>;

} // namespace test::d3d9

namespace {

using test::DeviceSetup;
using test::dlaa::makeFrontView;
using test::dlaa::makeObjectShader;
using test::dlaa::makeSky;
using test::dlaa::placeObject;
using test::dlaa::Position;
using test::dlaa::View;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::Image;
using test::draw::kHalf;
using test::draw::kSize;
using test::real::RealDevice;

/// Distances of the two objects
constexpr float kNear = 10.0F;
constexpr float kFar  = 100.0F;

/// @brief What the views need of the device
class Scene {

  public:
    explicit Scene(const DeviceSetup& setup)
        : m_canvas(setup)
        , m_shader(m_canvas.createVertexShader(makeObjectShader()))
        , m_white(m_canvas.createPixelShader(test::draw::makeConstantShader()))
        , m_declaration(test::dlaa::createObjectDeclaration(m_canvas))
        , m_target(m_canvas.createTarget())
        , m_depth(m_canvas.createDepth())
        , m_color(m_canvas.createTexture(D3DUSAGE_RENDERTARGET))
        , m_depth_copy(m_canvas.createDepth())
        , m_dlaa((setup.device()->*memberOf(test::d3d9::Dlaa{})).get()) {
      m_color->GetSurfaceLevel(0U, &m_color_surface);

      m_dlaa->tracker.setBackBuffer({
       .id     = getSurface(m_target.ptr())->getCommonTexture(),
       .width  = static_cast<uint32t>(kSize),
       .height = static_cast<uint32t>(kSize),
      });
    }

    [[nodiscard]] auto dlaa() const noexcept -> D3D9Dlaa& { return *m_dlaa; }

    /// @brief Draws the left half near and the upper right quarter as sky, up to the point
    /// @returns The copy of the scene after it, which the view replaces
    [[nodiscard]] auto render() const -> Image {
      constexpr DWORD kEveryPart = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;

      m_canvas.reset();
      m_canvas->SetRenderTarget(0U, m_target.ptr());
      m_canvas->SetDepthStencilSurface(m_depth.ptr());
      m_canvas->Clear(0U, nullptr, kEveryPart, Color::kBlack, 1.0F, 0U);
      m_canvas->Clear(0U, nullptr, D3DCLEAR_TARGET, Color::kBlack, 1.0F, 0U);

      m_canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      m_canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
      m_canvas->SetVertexDeclaration(m_declaration.ptr());
      m_canvas->SetVertexShader(m_shader.ptr());
      m_canvas->SetPixelShader(m_white.ptr());

      drawObject(makeFrontView(), kNear, {-1.0F, -1.0F}, {0.0F, 1.0F});
      drawObject(makeSky(makeFrontView()), kFar, {0.0F, 0.0F}, {1.0F, 1.0F});

      m_canvas->StretchRect(m_depth.ptr(), nullptr, m_depth_copy.ptr(), nullptr, D3DTEXF_NONE);
      m_canvas->StretchRect(m_target.ptr(), nullptr, m_color_surface.ptr(), nullptr, D3DTEXF_NONE);

      // The first draw that is not of the scene. It does not have to read the picture.
      m_canvas.reset();
      m_canvas.drawQuad(test::draw::kEverything, Color::kWhite);
      return m_canvas.read(m_color_surface.ptr());
    }

    /// @brief Draws the bars for a frame into a black target
    [[nodiscard]] auto renderState(const DlaaFrame& frame) const -> Image {
      m_canvas.reset();
      m_canvas.bind(m_target.ptr());
      (m_canvas.device()->*memberOf(test::d3d9::DrawState{}))(*getSurface(m_target.ptr()), frame);
      return m_canvas.read(m_target.ptr());
    }

  private:
    Canvas                           m_canvas;
    Com<IDirect3DVertexShader9>      m_shader;
    Com<IDirect3DPixelShader9>       m_white;
    Com<IDirect3DVertexDeclaration9> m_declaration;
    Com<IDirect3DSurface9>           m_target;
    Com<IDirect3DSurface9>           m_depth;
    Com<IDirect3DTexture9>           m_color;
    Com<IDirect3DSurface9>           m_color_surface;
    Com<IDirect3DSurface9>           m_depth_copy;
    D3D9Dlaa*                        m_dlaa;

    /// @brief Draws a rectangle that faces the camera
    /// @param from Lower left corner on the screen, from -1 to 1
    /// @param to Upper right corner
    void drawObject(const View&                   view,
                    float                         distance,
                    const dakt::array<float, 2U>& from,
                    const dakt::array<float, 2U>& to) const {
      test::dlaa::setObjectCamera(*m_canvas.device(), view);

      const dakt::array<Position, 4U> Vertices = {placeObject(view, from[0U], from[1U], distance),
                                                  placeObject(view, to[0U], from[1U], distance),
                                                  placeObject(view, from[0U], to[1U], distance),
                                                  placeObject(view, to[0U], to[1U], distance)};
      m_canvas->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2U, Vertices.data(), sizeof(Position));
    }
};

/// @returns A color of the shader dlaa_view.comp
auto toColor(float distance, const dakt::array<float, 3U>& tint) -> D3DCOLOR {
  constexpr float    kFarDistance = 1000.0F;
  constexpr float    kSpread      = 100.0F;
  constexpr float    kEmpty       = 0.1F;
  constexpr float    kMaximum     = 255.0F;
  constexpr float    kRounding    = 0.5F;
  constexpr uint32t  kShift       = 8U;
  constexpr D3DCOLOR kAlpha       = 0xFFU;

  const float        fLight =
    distance > 0.0F
      ? 1.0F
          - (dakt::log2(1.0F + (distance * kSpread)) / dakt::log2(1.0F + (kFarDistance * kSpread)))
      : kEmpty;
  D3DCOLOR result = kAlpha;

  for (const float fChannel : tint) {
    result = (result << kShift) | static_cast<D3DCOLOR>((fLight * fChannel * kMaximum) + kRounding);
  }

  return result;
}

/// @returns What a view has to show, if both kinds of pixels have a tint
auto makeExpected(const dakt::array<float, 3U>& worldTint, const dakt::array<float, 3U>& skyTint)
  -> Image {
  Image result(toColor(0.0F, skyTint));
  result.fill({.left = 0, .top = 0, .right = kHalf, .bottom = kSize}, toColor(kNear, worldTint));
  result.fill({.left = kHalf, .top = 0, .right = kSize, .bottom = kHalf}, toColor(kFar, skyTint));
  return result;
}

/// @brief Only the first two bars fit into the target
void checkState(test::Checker& checker, const Scene& scene) {
  constexpr LONG kFirst  = 8;
  constexpr LONG kSecond = 40;
  constexpr LONG kBottom = 32;
  constexpr LONG kWidth  = 24;

  const RECT First  = {.left = kFirst, .top = kFirst, .right = kFirst + kWidth, .bottom = kBottom};
  const RECT Second = {.left = kSecond, .top = kFirst, .right = kSize, .bottom = kBottom};

  DlaaFrame  frame;
  frame.state    = DlaaFrameState::kNoPoint;
  Image expected = Image(Color::kBlack);
  expected.fill(First, Color::kRed);
  checker.check(scene.renderState(frame) == expected, "a scene without a point");

  frame.state = DlaaFrameState::kReady;
  frame.reset = DlaaReset::kNoHistory;
  expected.fill(First, Color::kGreen).fill(Second, Color::kWhite);
  checker.check(scene.renderState(frame) == expected, "a ready frame with a reset");

  frame.reset = {};
  checker.check(scene.renderState(frame) == expected, "the reset stays for a while");
}

void run(test::Checker& checker) {
  struct Case {
      const char*            config = nullptr;
      dakt::array<float, 3U> world  = {};
      dakt::array<float, 3U> sky    = {};
  };

  // The tints of the shader
  static constexpr auto kCases = dakt::to_array<Case>({
   { .config = "d3d9.dlaaDebug = depth", .world = {1.0F, 1.0F, 1.0F}, .sky = {0.6F, 0.8F, 1.0F}},
   {.config = "d3d9.dlaaDebug = camera", .world = {1.0F, 0.6F, 0.2F}, .sky = {0.2F, 0.5F, 1.0F}},
  });

  for (const Case& entry : kCases) {
    test::real::forEachModel(
      checker,
      [&](RealDevice& real) -> void {
        {
          const DeviceSetup Setup(real.device());
          const Scene       Picture(Setup);

          // The second time, the images have their new usage already
          for (uint32t i = 0U; i < 2U; i++) {
            const Image     Result = Picture.render();
            const DlaaFrame Frame  = Picture.dlaa().tracker.current();

            checker.check(Frame.state == DlaaFrameState::kReady && Frame.isCopied, "the point");
            checker.check(Frame.sky.has_value(), "both cameras");
            checker.check(Result.isClose(makeExpected(entry.world, entry.sky), 2), entry.config);

            dakt::ignore = Picture.dlaa().tracker.endFrame();
          }

          checkState(checker, Picture);

          // Nobody presents here, so nobody else does this
          Picture.dlaa().forgetImages();
        }

        real.checkMessages(entry.config);
      },
      {.config = entry.config});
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
