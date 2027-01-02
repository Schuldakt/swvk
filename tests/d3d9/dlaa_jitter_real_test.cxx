/// @file dlaa_jitter_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws frames with and without the jitter for DLAA, on the driver of the machine: where
///        the picture goes, that all passes hit the same pixels, and what an average looks like
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <format>
#include <iostream>
#include <memory>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_jitter.hxx>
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

template struct Expose<Dlaa, &D3D9DeviceEx::m_dlaa>;

} // namespace test::d3d9

namespace {

using test::DeviceSetup;
using test::dlaa::makeFrontView;
using test::dlaa::makeSky;
using test::dlaa::placeObject;
using test::dlaa::Position;
using test::dlaa::View;
using test::draw::Canvas;
using test::draw::Color;
using test::draw::Image;
using test::draw::kEverything;
using test::draw::kSize;
using test::draw::WindowVertex;
using test::real::RealDevice;

constexpr uint32t kPhases = 16U;
constexpr auto    kExtent = static_cast<float>(kSize);
/// Another size than the scene has
constexpr UINT kPortrait  = 48U;

/// Base pass and light pass together
constexpr D3DCOLOR kLit   = 0xFFFF'FF00U;

/// @brief A corner of a triangle. The unit is a pixel, whose center is at a whole number.
struct Corner {
    float x        = 0.0F;
    float y        = 0.0F;
    float distance = 0.0F;
};

struct Triangle {
    dakt::array<Corner, 3U> corners = {};
    bool                    isSky   = false;
};

using Triangles         = dakt::span<const Triangle>;

/// Edges in all directions, two objects that hide a part of each other, and one of the sky
constexpr auto kObjects = dakt::to_array<Triangle>({
 {.corners = {{{.x = 8.3F, .y = 6.2F, .distance = 10.0F},
               {.x = 40.7F, .y = 9.9F, .distance = 14.0F},
               {.x = 14.1F, .y = 50.6F, .distance = 25.0F}}}},
 {.corners = {{{.x = 20.2F, .y = 14.4F, .distance = 30.0F},
               {.x = 61.3F, .y = 25.7F, .distance = 12.0F},
               {.x = 36.8F, .y = 58.9F, .distance = 11.0F}}}},
 {.corners = {{{.x = 2.4F, .y = 30.3F, .distance = 90.0F},
               {.x = 30.6F, .y = 61.2F, .distance = 100.0F},
               {.x = 3.1F, .y = 60.7F, .distance = 110.0F}}},
  .isSky   = true},
});

/// @brief A rectangle with known edges
struct Box {
    float left   = 0.0F;
    float top    = 0.0F;
    float right  = 0.0F;
    float bottom = 0.0F;
};

constexpr Box kBox      = {.left = 10.3F, .top = 12.9F, .right = 40.6F, .bottom = 33.15F};
/// Beyond all edges of the screen
constexpr Box kLargeBox = {.left = -100.0F, .top = -100.0F, .right = 200.0F, .bottom = 200.0F};

auto          makeBox(const Box& box) -> dakt::array<Triangle, 2U> {
  constexpr float kNear      = 10.0F;
  const Corner    UpperLeft  = {.x = box.left, .y = box.top, .distance = kNear};
  const Corner    UpperRight = {.x = box.right, .y = box.top, .distance = kNear};
  const Corner    LowerLeft  = {.x = box.left, .y = box.bottom, .distance = kNear};
  const Corner    LowerRight = {.x = box.right, .y = box.bottom, .distance = kNear};
  return {
   {{.corners = {{UpperLeft, UpperRight, LowerLeft}}},
    {.corners = {{LowerLeft, UpperRight, LowerRight}}}}
  };
}

/// @brief What a frame consists of
struct Options {
    /// Moves the vertices instead of the viewport
    DlaaOffset shift = {};
    /// Without, the base pass is the first one and has to find out by itself what is in front
    bool hasPrepass  = true;
};

/// @brief The pictures of a frame
struct Frame {
    /// The scene at the point
    Image scene                                               = Image(Color::kNone);
    /// The back buffer at the end
    Image final                                               = Image(Color::kNone);
    /// The target that is not of the scene
    Image              portrait                               = Image(Color::kNone);

    [[nodiscard]] auto operator==(const Frame&) const -> bool = default;
};

/// @brief Draws frames the way of the game
class Game {

  public:
    explicit Game(const DeviceSetup& setup)
        : m_canvas(setup)
        , m_shader(m_canvas.createVertexShader(test::dlaa::makeObjectShader()))
        , m_constant(m_canvas.createPixelShader(test::draw::makeConstantShader()))
        , m_declaration(test::dlaa::createObjectDeclaration(m_canvas))
        , m_target(m_canvas.createTarget())
        , m_depth(m_canvas.createDepth())
        , m_color_copy(m_canvas.createTarget())
        , m_depth_copy(m_canvas.createDepth())
        , m_portrait_depth(m_canvas.createDepth(kPortrait))
        , m_dlaa((setup.device()->*memberOf(test::d3d9::Dlaa{})).get()) {
      m_canvas->CreateRenderTarget(kPortrait,
                                   kPortrait,
                                   D3DFMT_A8R8G8B8,
                                   D3DMULTISAMPLE_NONE,
                                   0U,
                                   FALSE,
                                   &m_portrait,
                                   nullptr);
      m_dlaa->tracker.setBackBuffer({
       .id     = getSurface(m_target.ptr())->getCommonTexture(),
       .width  = static_cast<uint32t>(kSize),
       .height = static_cast<uint32t>(kSize),
      });
    }

    [[nodiscard]] auto tracker() const noexcept -> DlaaFrameTracker& { return m_dlaa->tracker; }

    /// @brief Draws a frame
    /// @returns Its pictures
    [[nodiscard]] auto play(Triangles objects, const Options& options = {}) const -> Frame;

    /// @brief Forgets the images. Nobody presents here, so nobody else does this.
    void finish() const noexcept { m_dlaa->forgetImages(); }

  private:
    Canvas                           m_canvas;
    Com<IDirect3DVertexShader9>      m_shader;
    Com<IDirect3DPixelShader9>       m_constant;
    Com<IDirect3DVertexDeclaration9> m_declaration;
    Com<IDirect3DSurface9>           m_target;
    Com<IDirect3DSurface9>           m_depth;
    Com<IDirect3DSurface9>           m_color_copy;
    Com<IDirect3DSurface9>           m_depth_copy;
    Com<IDirect3DSurface9>           m_portrait;
    Com<IDirect3DSurface9>           m_portrait_depth;
    D3D9Dlaa*                        m_dlaa;

    void bind(const Com<IDirect3DSurface9>& target, const Com<IDirect3DSurface9>& depth) const {
      m_canvas->SetRenderTarget(0U, target.ptr());
      m_canvas->SetDepthStencilSurface(depth.ptr());
    }

    void drawObject(const Triangle& object, const DlaaOffset& shift, D3DCOLOR color) const;

    void drawObjects(Triangles objects, const DlaaOffset& shift, D3DCOLOR color) const {
      for (const Triangle& object : objects) {
        drawObject(object, shift, object.isSky ? Color::kBlue : color);
      }
    }

    /// @brief Draws an object into a target of another size, which has a jitter of its own at most
    void drawPortrait() const;

    /// @brief Draws a triangle of the interface, whose edges cross pixels
    void drawInterface() const;
};

void Game::drawObject(const Triangle& object, const DlaaOffset& shift, D3DCOLOR color) const {
  /// From one side of the screen to the other in clip space
  constexpr float           kClipSize = 2.0F;
  constexpr float           kMaximum  = 255.0F;
  constexpr D3DCOLOR        kMask     = 0xFFU;
  constexpr uint32t         kRed      = 16U;
  constexpr uint32t         kGreen    = 8U;

  const View                View      = object.isSky ? makeSky(makeFrontView()) : makeFrontView();
  dakt::array<Position, 3U> vertices  = {};

  dakt::ranges::transform(object.corners, vertices.begin(), [&](const Corner& corner) -> Position {
    return placeObject(View,
                       (kClipSize * (corner.x + shift.x) / kExtent) - 1.0F,
                       1.0F - (kClipSize * (corner.y + shift.y) / kExtent),
                       corner.distance);
  });

  const auto Channel = [color](uint32t offset) -> float {
    return static_cast<float>((color >> offset) & kMask) / kMaximum;
  };
  const dakt::array<float, 4U> Constant = {Channel(kRed), Channel(kGreen), Channel(0U), 1.0F};

  test::dlaa::setObjectCamera(*m_canvas.device(), View);
  m_canvas->SetVertexDeclaration(m_declaration.ptr());
  m_canvas->SetVertexShader(m_shader.ptr());
  m_canvas->SetPixelShader(m_constant.ptr());
  m_canvas->SetPixelShaderConstantF(0U, Constant.data(), 1U);
  m_canvas->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1U, vertices.data(), sizeof(Position));
}

void Game::drawPortrait() const {
  bind(m_portrait, m_portrait_depth);
  m_canvas->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
  m_canvas->Clear(0U, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, Color::kBlack, 1.0F, 0U);
  drawObject(kObjects.front(), {}, Color::kWhite);
  bind(m_target, m_depth);
}

void Game::drawInterface() const {
  constexpr auto kVertices = dakt::to_array<WindowVertex>({
   {.x = 33.3F, .y = 30.2F, .color = Color::kWhite},
   {.x = 60.9F, .y = 37.6F, .color = Color::kWhite},
   {.x = 38.4F, .y = 60.7F, .color = Color::kWhite},
  });
  m_canvas->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1U, kVertices.data(), sizeof(WindowVertex));
}

auto Game::play(Triangles objects, const Options& options) const -> Frame {
  constexpr DWORD kEveryPart = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;

  Frame           result;
  m_canvas.reset();
  bind(m_target, m_depth);
  m_canvas->Clear(0U, nullptr, kEveryPart, Color::kBlack, 1.0F, 0U);
  m_canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  m_canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  m_canvas->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);

  if (options.hasPrepass) {
    drawObjects(objects, options.shift, Color::kWhite);
  }

  m_canvas->Clear(0U, nullptr, D3DCLEAR_TARGET, Color::kBlack, 1.0F, 0U);
  drawPortrait();

  // Only pixels with exactly the depth of the prepass pass, then of the base pass
  m_canvas->SetRenderState(D3DRS_ZFUNC, options.hasPrepass ? D3DCMP_EQUAL : D3DCMP_LESSEQUAL);
  drawObjects(objects, options.shift, options.hasPrepass ? Color::kRed : kLit);

  if (options.hasPrepass) {
    m_canvas->SetScissorRect(&kEverything);
    m_canvas->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    m_canvas->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    m_canvas->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    m_canvas->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
    m_canvas->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    drawObjects(objects, options.shift, Color::kGreen);
  }

  m_canvas->StretchRect(m_depth.ptr(), nullptr, m_depth_copy.ptr(), nullptr, D3DTEXF_NONE);
  m_canvas->StretchRect(m_target.ptr(), nullptr, m_color_copy.ptr(), nullptr, D3DTEXF_NONE);

  // The first draw that is not of the scene, then an object that comes too late, and the interface
  m_canvas.reset();
  m_canvas.drawQuad(kEverything, Color::kBlack);
  drawObject(kObjects.front(), {}, Color::kRed);
  m_canvas.reset();
  drawInterface();

  result.scene    = m_canvas.read(m_color_copy.ptr());
  result.final    = m_canvas.read(m_target.ptr());
  result.portrait = m_canvas.read(m_portrait.ptr());
  return result;
}

// Checks

/// @returns A box by the rule: a pixel is covered if its center is right of the left edge and so on
auto makeExpected(const Box& box, const DlaaOffset& offset) -> Image {
  Image result(Color::kBlack);

  for (LONG y = 0; y < kSize; y++) {
    for (LONG x = 0; x < kSize; x++) {
      const float fX = static_cast<float>(x) - offset.x;
      const float fY = static_cast<float>(y) - offset.y;

      if (fX >= box.left && fX < box.right && fY >= box.top && fY < box.bottom) {
        result.at(x, y) = kLit;
      }
    }
  }

  return result;
}

/// @returns The share of a pixel that the triangles of the world cover
auto getCoverage(LONG x, LONG y) -> double {
  constexpr uint32t kSteps   = 32U;
  constexpr double  kCenter  = 0.5;

  const auto        IsInside = [](const Triangle& object, double pointX, double pointY) -> bool {
    bool hasLeft  = false;
    bool hasRight = false;

    for (usize i = 0U; i < object.corners.size(); i++) {
      const Corner& from  = object.corners[i];
      const Corner& to    = object.corners[(i + 1U) % object.corners.size()];
      const double  dSide = ((double{to.x} - from.x) * (pointY - from.y))
                            - ((double{to.y} - from.y) * (pointX - from.x));
      hasLeft             = hasLeft || dSide < 0.0;
      hasRight            = hasRight || dSide > 0.0;
    }

    return !(hasLeft && hasRight);
  };

  uint32t count = 0U;

  for (uint32t i = 0U; i < kSteps * kSteps; i++) {
    const uint32t Row = i / kSteps;
    const double  dX  = static_cast<double>(x) - kCenter + (((i % kSteps) + kCenter) / kSteps);
    const double  dY =
      static_cast<double>(y) - kCenter + ((static_cast<double>(Row) + kCenter) / kSteps);
    count += dakt::ranges::any_of(kObjects,
                                  [&](const Triangle& object) -> bool {
                                    return !object.isSky && IsInside(object, dX, dY);
                                  })
               ? 1U
               : 0U;
  }

  return static_cast<double>(count) / (kSteps * kSteps);
}

/// @brief How far pictures of the scene are from the real coverage, at the pixels with an edge
struct EdgeError {
    double mean    = 0.0;
    double largest = 0.0;
};

/// @param shares What share of every pixel is covered in the picture
auto measureEdges(dakt::span<const double> shares, dakt::span<const double> coverage) -> EdgeError {
  EdgeError result;
  uint32t   count = 0U;

  for (usize i = 0U; i < shares.size(); i++) {
    if (coverage[i] > 0.0 && coverage[i] < 1.0) {
      const double dError  = dakt::abs(shares[i] - coverage[i]);
      result.mean         += dError;
      result.largest       = dakt::max(result.largest, dError);
      count++;
    }
  }

  result.mean /= count;
  return result;
}

/// @brief What the frames of a period show, and what they should show
struct Period {
    dakt::vector<DlaaOffset> offsets;
    dakt::vector<Frame>      frames;
};

/// @brief Draws a frame without a history, and then a whole period
auto playPeriod(test::Checker& checker, const Game& game, Triangles objects, Frame& still)
  -> Period {
  Period result;
  game.tracker().setJitterPhases(kPhases);
  dakt::ignore = game.tracker().endFrame();

  still        = game.play(objects);
  checker.check(game.tracker().endFrame().jitter == DlaaOffset(), "the first frame has no jitter");

  for (uint32t i = 0U; i < kPhases; i++) {
    result.frames.push_back(game.play(objects));
    const DlaaFrame& frame = game.tracker().endFrame();
    checker.check(frame.state == DlaaFrameState::kReady && frame.jitter == getHaltonOffset(i + 1U),
                  "the offset of a frame");
    result.offsets.push_back(frame.jitter);
  }

  // The offset of the next frame is chosen already, so that one is left empty
  game.tracker().setJitterPhases(0U);
  dakt::ignore = game.tracker().endFrame();
  return result;
}

/// @brief The convention: what is at (x, y) without jitter is at (x + jx, y + jy) with it
void checkDirection(test::Checker& checker, const Game& game) {
  Frame        still;
  const auto   Objects = makeBox(kBox);
  const Period Played  = playPeriod(checker, game, Objects, still);
  uint32t      moved   = 0U;

  checker.check(still.scene == makeExpected(kBox, {}), "a box where it belongs");

  for (uint32t i = 0U; i < kPhases; i++) {
    const Image Expected = makeExpected(kBox, Played.offsets[i]);
    checker.check(Played.frames[i].scene == Expected, "a box that moved by the offset");
    moved += Expected == still.scene ? 0U : 1U;
  }

  checker.check(moved > kPhases / 2U, "the box is sensitive to the offset");
}

/// @brief Whether pixels at the border of the screen stay empty
void checkBorder(test::Checker& checker, const Game& game) {
  Frame        still;
  const auto   Objects = makeBox(kLargeBox);
  const Period Played  = playPeriod(checker, game, Objects, still);

  for (const Frame& frame : Played.frames) {
    checker.check(frame.scene == Image(kLit), "no gap at the border");
  }
}

/// @brief All passes have to hit the same pixels, the ones that moved vertices would hit
void checkPasses(test::Checker& checker, const Game& game) {
  Frame        still;
  const Period Played = playPeriod(checker, game, kObjects, still);

  for (uint32t i = 0U; i < kPhases; i++) {
    const Frame& frame = Played.frames[i];
    checker.check(frame.scene != still.scene, "the scene has moved");
    checker.check(frame.final == still.final, "nothing after the point has");
    checker.check(frame.portrait == still.portrait, "neither has another target");

    checker.check(frame.scene == game.play(kObjects, {.shift = Played.offsets[i]}).scene,
                  "the same as with moved vertices");
    dakt::ignore = game.tracker().endFrame();
    checker.check(frame.scene
                    == game.play(kObjects, {.shift = Played.offsets[i], .hasPrepass = false}).scene,
                  "the same without a prepass and tests for equal depth");
    checker.check(game.tracker().endFrame().jitter == DlaaOffset(), "references have no jitter");
  }
}

/// @brief The average over a period has smooth edges, which is all that DLAA can start from
void checkAverage(test::Checker& checker, const Game& game) {
  /// 16 samples can be off by more than 1/16 where an edge is parallel to a row of them
  constexpr double kLargest   = 0.2;
  constexpr double kReduction = 4.0;

  Frame            still;
  const Period     Played = playPeriod(checker, game, kObjects, still);

  const auto       IsLit  = [](const Image& image, LONG x, LONG y) -> double {
    return image.at(x, y) == kLit ? 1.0 : 0.0;
  };

  dakt::vector<double> coverage;
  dakt::vector<double> single;
  dakt::vector<double> average;

  for (LONG y = 0; y < kSize; y++) {
    for (LONG x = 0; x < kSize; x++) {
      double sum = 0.0;

      for (const Frame& frame : Played.frames) {
        sum += IsLit(frame.scene, x, y);
      }

      coverage.push_back(getCoverage(x, y));
      single.push_back(IsLit(still.scene, x, y));
      average.push_back(sum / kPhases);
    }
  }

  const EdgeError Single  = measureEdges(single, coverage);
  const EdgeError Average = measureEdges(average, coverage);

  dakt::cout << dakt::format(
    "  error of the coverage at edges: one frame {:.3f}, at most {:.3f}; average "
    "of {} frames {:.3f}, at most {:.3f}\n",
    Single.mean,
    Single.largest,
    kPhases,
    Average.mean,
    Average.largest);
  checker.check(Single.largest > kLargest + kLargest, "a single frame has hard edges");
  checker.check(Average.largest < kLargest && Average.mean * kReduction < Single.mean,
                "the average has not");
}

void run(test::Checker& checker) {
  constexpr const char* kConfig = "d3d9.dlaa = True; d3d9.dlaaEvaluate = False";

  test::real::forEachModel(checker,
                           [&](RealDevice& real) -> void {
                             {
                               const DeviceSetup Setup(real.device());
                               const Game        Playing(Setup);

                               checkDirection(checker, Playing);
                               checkBorder(checker, Playing);
                               checkPasses(checker, Playing);
                               checkAverage(checker, Playing);
                               Playing.finish();
                             }

                             real.checkMessages("jitter");
                           },
                           {.config = kConfig});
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
