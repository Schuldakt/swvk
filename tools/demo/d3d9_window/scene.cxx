/// @file scene.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The animated picture of the demo
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <bit>
#include <cmath>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9_window/mesh.hxx>
#include <d3d9_window/options.hxx>
#include <d3d9_window/report.hxx>
#include <d3d9_window/scene.hxx>
#include <d3d9_window/shaders.hxx>
#include <d3d9_window/texture.hxx>
#include <util/matrix.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

namespace {

constexpr UINT                   kPictureSize = 256U;
constexpr float                  kHalf        = 0.5F;
constexpr float                  kTurn        = 2.0F * dakt::numbers::pi_v<float>;
constexpr DWORD                  kAnisotropy  = 16U;

constexpr dakt::array<float, 4U> kNoTint      = {1.0F, 1.0F, 1.0F, 1.0F};
constexpr dakt::array<float, 4U> kLight       = {-0.48F, 0.64F, -0.6F, 0.0F};

constexpr Vector4                kEye(0.0F, 2.6F, -6.2F, 1.0F);
constexpr Vector4                kUp(0.0F, 1.0F, 0.0F, 0.0F);
constexpr Vector4                kForward(0.0F, 0.0F, 1.0F, 0.0F);
/// Towards the camera
constexpr Vector4 kBackward(0.0F, 0.0F, -1.0F, 0.0F);

// The floor. A texture covers four units.
constexpr float    kFloorWidth  = 12.0F;
constexpr float    kFloorNear   = -6.0F;
constexpr float    kFloorFar    = 74.0F;
constexpr float    kTextureSize = 4.0F;

[[nodiscard]] auto makeMesh(Report& report, IDirect3DDevice9& device, const Quad& quad) -> Mesh {
  MeshBuilder builder;
  builder.addQuad(quad);
  return {report, device, builder};
}

/// @param side -1 for the left half, 1 for the right one
[[nodiscard]] auto makeFloor(Report& report, IDirect3DDevice9& device, float side) -> Mesh {
  constexpr float kLength = kFloorFar - kFloorNear;

  return makeMesh(
    report,
    device,
    {
     .center     = {side * kFloorWidth * kHalf, 0.0F, kFloorNear + (kLength * kHalf), 1.0F},
     .normal     = kUp,
     .up         = kForward,
     .halfWidth  = kFloorWidth * kHalf,
     .halfHeight = kLength * kHalf,
     .uvMax      = {kFloorWidth / kTextureSize, kLength / kTextureSize}
  });
}

[[nodiscard]] auto makeCube(Report& report, IDirect3DDevice9& device) -> Mesh {
  constexpr float kHalfSize = 0.85F;
  MeshBuilder     builder;
  builder.addCube(kHalfSize);
  return {report, device, builder};
}

[[nodiscard]] auto makeTorus(Report& report, IDirect3DDevice9& device) -> Mesh {
  constexpr float kRadius     = 1.15F;
  constexpr float kTubeRadius = 0.28F;
  MeshBuilder     builder;
  builder.addTorus(kRadius, kTubeRadius);
  return {report, device, builder};
}

// Matrices are for column vectors: the last factor is applied first

[[nodiscard]] constexpr auto translate(float x, float y, float z) noexcept -> Matrix4 {
  Matrix4 result;
  result[3U] = {x, y, z, 1.0F};
  return result;
}

[[nodiscard]] constexpr auto scale(float factor) noexcept -> Matrix4 {
  Matrix4 result(factor);
  result[3U] = {0.0F, 0.0F, 0.0F, 1.0F};
  return result;
}

[[nodiscard]] auto rotateX(float turns) noexcept -> Matrix4 {
  const float fCos = dakt::cos(turns * kTurn);
  const float fSin = dakt::sin(turns * kTurn);
  return {
   {1.0F,  0.0F, 0.0F, 0.0F},
   {0.0F,  fCos, fSin, 0.0F},
   {0.0F, -fSin, fCos, 0.0F},
   {0.0F,  0.0F, 0.0F, 1.0F}
  };
}

[[nodiscard]] auto rotateY(float turns) noexcept -> Matrix4 {
  const float fCos = dakt::cos(turns * kTurn);
  const float fSin = dakt::sin(turns * kTurn);
  return {
   {fCos, 0.0F, -fSin, 0.0F},
   {0.0F, 1.0F,  0.0F, 0.0F},
   {fSin, 0.0F,  fCos, 0.0F},
   {0.0F, 0.0F,  0.0F, 1.0F}
  };
}

/// @brief Perspective projection with depths from 0 to 1
/// @param aspect Width divided by height
[[nodiscard]] constexpr auto project(float aspect) noexcept -> Matrix4 {
  constexpr float kScale = 1.7F; // 1 / tan(half of the vertical angle)
  constexpr float kNear  = 0.5F;
  constexpr float kFar   = 100.0F;
  constexpr float kRange = kFar / (kFar - kNear);

  return {
   {kScale / aspect,   0.0F,            0.0F, 0.0F},
   {           0.0F, kScale,            0.0F, 0.0F},
   {           0.0F,   0.0F,          kRange, 1.0F},
   {           0.0F,   0.0F, -kNear * kRange, 0.0F}
  };
}

} // namespace

Scene::Scene(Report& report, IDirect3DDevice9& device)
    : m_report(&report)
    , m_device(&device)
    , m_white(createWhite(report, device))
    , m_checker(createChecker(report, device))
    , m_grid(createGrid(report, device))
    , m_tiles(createTiles(report, device))
    , m_floor_left(makeFloor(report, device, -1.0F))
    , m_floor_right(makeFloor(report, device, 1.0F))
    , m_cube(makeCube(report, device))
    , m_torus(makeTorus(report, device))
    , m_screen(makeMesh(report, device, {.normal = kBackward, .up = kUp}))
    , m_plate(makeMesh(report, device, {.normal = kBackward, .up = kUp}))
    , m_far_pane(makeMesh(report, device, {.normal = kBackward, .up = kUp}))
    , m_near_pane(makeMesh(report, device, {.normal = kBackward, .up = kUp})) {
  report.require(createShaders(report, device, m_shaders), "create the shaders");
  createTargets();
}

void Scene::createTargets() {
  m_report->check(m_device->CreateTexture(kPictureSize,
                                          kPictureSize,
                                          1U,
                                          D3DUSAGE_RENDERTARGET,
                                          D3DFMT_A8R8G8B8,
                                          D3DPOOL_DEFAULT,
                                          &m_picture,
                                          nullptr),
                  "CreateTexture (render target)");
  m_report->check(m_device->CreateDepthStencilSurface(kPictureSize,
                                                      kPictureSize,
                                                      D3DFMT_D24S8,
                                                      D3DMULTISAMPLE_NONE,
                                                      0U,
                                                      TRUE,
                                                      &m_picture_depth,
                                                      nullptr),
                  "CreateDepthStencilSurface");
}

void Scene::releaseTargets() {
  // The device refers to what is bound
  setTexture(nullptr);
  m_picture       = nullptr;
  m_picture_depth = nullptr;
}

void Scene::render(float time, Extent extent) const {
  m_report->check(m_device->BeginScene(), "BeginScene");
  renderPicture(time);
  renderWorld(time, extent);
  renderTriangles(time, extent);
  renderInterface(time, extent);
  m_report->check(m_device->EndScene(), "EndScene");
}

void Scene::setRenderState(D3DRENDERSTATETYPE state, DWORD value) const {
  m_report->check(m_device->SetRenderState(state, value), "SetRenderState");
}

void Scene::setSampler(DWORD maxAnisotropy) const {
  const DWORD dwMinFilter = maxAnisotropy > 1U ? D3DTEXF_ANISOTROPIC : D3DTEXF_LINEAR;

  for (const auto& [state, value] : dakt::to_array<dakt::pair<D3DSAMPLERSTATETYPE, DWORD>>({
        {    D3DSAMP_MINFILTER,    dwMinFilter},
        {    D3DSAMP_MAGFILTER, D3DTEXF_LINEAR},
        {    D3DSAMP_MIPFILTER, D3DTEXF_LINEAR},
        {D3DSAMP_MAXANISOTROPY,  maxAnisotropy},
  })) {
    m_report->check(m_device->SetSamplerState(0U, state, value), "SetSamplerState");
  }
}

void Scene::setTexture(IDirect3DTexture9* texture) const {
  m_report->check(m_device->SetTexture(0U, texture), "SetTexture");
}

void Scene::setShaders(IDirect3DPixelShader9* pixelShader) const {
  m_report->check(m_device->SetVertexDeclaration(m_shaders.layout.ptr()), "SetVertexDeclaration");
  m_report->check(m_device->SetVertexShader(m_shaders.vertex.ptr()), "SetVertexShader");
  m_report->check(m_device->SetPixelShader(pixelShader), "SetPixelShader");
}

void Scene::setFixedFunction() const {
  m_report->check(m_device->SetFVF(OverlayVertex::kFormat), "SetFVF");
  m_report->check(m_device->SetVertexShader(nullptr), "SetVertexShader");
  m_report->check(m_device->SetPixelShader(nullptr), "SetPixelShader");
}

void Scene::setMatrix(UINT firstRegister, const Matrix4& matrix) const {
  constexpr usize kElements = Matrix4::kSize * Matrix4::kSize;
  const auto      Values    = dakt::bit_cast<dakt::array<float, kElements>>(matrix);
  m_report->check(m_device->SetVertexShaderConstantF(firstRegister, Values.data(), Matrix4::kSize),
                  "SetVertexShaderConstantF");
}

void Scene::setCamera(const Matrix4& viewProjection) const {
  setMatrix(kViewProjectionRegister, viewProjection);
}

void Scene::setTint(const dakt::array<float, 4U>& tint) const {
  const PixelConstants Constants = {.light = kLight, .tint = tint, .eye = kEye.data};
  const auto           Values =
    dakt::bit_cast<dakt::array<float, sizeof(PixelConstants) / sizeof(float)>>(Constants);
  m_report->check(m_device->SetPixelShaderConstantF(0U, Values.data(), 3U),
                  "SetPixelShaderConstantF");
}

void Scene::setBlending(bool enabled) const {
  setRenderState(D3DRS_ALPHABLENDENABLE, enabled ? TRUE : FALSE);
  setRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
  setRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
  setRenderState(D3DRS_ZWRITEENABLE, enabled ? FALSE : TRUE);
}

void Scene::drawMesh(const Mesh& mesh, const Matrix4& world) const {
  setMatrix(kWorldRegister, world);
  mesh.draw(*m_report, *m_device);
}

void Scene::drawOverlay(D3DPRIMITIVETYPE                type,
                        UINT                            primitives,
                        dakt::span<const OverlayVertex> vertices) const {
  m_report->check(
    m_device->DrawPrimitiveUP(type, primitives, vertices.data(), sizeof(OverlayVertex)),
    "DrawPrimitiveUP");
}

void Scene::drawBars(dakt::span<const Bar> bars) const {
  dakt::vector<OverlayVertex> vertices;

  for (const Bar& bar : bars) {
    // Pixel centers are at whole numbers
    const float         fLeft       = bar.left - kHalf;
    const float         fTop        = bar.top - kHalf;
    const float         fRight      = fLeft + bar.width;
    const float         fBottom     = fTop + bar.height;
    const OverlayVertex TopLeft     = {.x = fLeft, .y = fTop, .color = bar.leftColor};
    const OverlayVertex TopRight    = {.x = fRight, .y = fTop, .color = bar.rightColor, .u = 1.0F};
    const OverlayVertex BottomLeft  = {.x = fLeft, .y = fBottom, .color = bar.leftColor, .v = 1.0F};
    const OverlayVertex BottomRight = {
     .x = fRight, .y = fBottom, .color = bar.rightColor, .u = 1.0F, .v = 1.0F};

    for (const OverlayVertex& vertex :
         {TopLeft, TopRight, BottomLeft, BottomLeft, TopRight, BottomRight}) {
      vertices.push_back(vertex);
    }
  }

  drawOverlay(D3DPT_TRIANGLELIST, static_cast<UINT>(bars.size() * 2U), vertices);
}

void Scene::renderPicture(float time) const {
  constexpr D3DCOLOR     kBackground = 0xFF50'1828U;
  constexpr float        kDistance   = 3.4F;
  constexpr float        kSpeedX     = 0.11F;
  constexpr float        kSpeedY     = 0.17F;

  Com<IDirect3DSurface9> backBuffer;
  Com<IDirect3DSurface9> depthBuffer;
  Com<IDirect3DSurface9> target;

  if (!m_report->check(m_device->GetRenderTarget(0U, &backBuffer), "GetRenderTarget")
      || !m_report->check(m_device->GetDepthStencilSurface(&depthBuffer), "GetDepthStencilSurface")
      || !m_report->check(m_picture->GetSurfaceLevel(0U, &target), "GetSurfaceLevel")) {
    return;
  }

  // It must not be bound while it is drawn to
  setTexture(m_tiles.ptr());
  m_report->check(m_device->SetRenderTarget(0U, target.ptr()), "SetRenderTarget");
  m_report->check(m_device->SetDepthStencilSurface(m_picture_depth.ptr()),
                  "SetDepthStencilSurface");
  setRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  setRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
  setBlending(false);
  m_report->check(
    m_device->Clear(0U, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, kBackground, 1.0F, 0U),
    "Clear (render target)");

  setSampler(1U);
  setShaders(m_shaders.lit.ptr());
  setCamera(project(1.0F));
  setTint(kNoTint);
  drawMesh(m_cube,
           translate(0.0F, 0.0F, kDistance) * rotateX(time * kSpeedX) * rotateY(time * kSpeedY));

  // Sets the viewport to the whole target as well
  m_report->check(m_device->SetRenderTarget(0U, backBuffer.ptr()), "SetRenderTarget");
  m_report->check(m_device->SetDepthStencilSurface(depthBuffer.ptr()), "SetDepthStencilSurface");
}

void Scene::renderWorld(float time, Extent extent) const {
  constexpr D3DCOLOR kSky                   = 0xFF20'3048U;
  constexpr DWORD    kBuffers               = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;
  constexpr float    kCubeSpeed             = 0.24F;
  constexpr float    kPitch                 = -0.045F;
  constexpr float    kSpeed                 = 0.08F;
  constexpr float    kTilt                  = 0.07F;

  constexpr Matrix4  kCubePlace             = translate(0.0F, 1.45F, 0.0F);
  constexpr Matrix4  kScreenPlace           = translate(-3.4F, 1.6F, 0.8F);
  constexpr Matrix4  kPlatePlace            = translate(3.3F, 1.5F, 0.8F);
  // The panes cover parts of the ring, of the plate and of each other
  constexpr Matrix4                kFarPane = translate(1.6F, 1.0F, -1.7F);
  constexpr Matrix4                kNearPane   = translate(2.1F, 1.3F, -2.1F);

  constexpr float                  kScreenSize = 1.2F;
  constexpr float                  kPaneSize   = 0.6F;
  constexpr float                  kSwing      = 0.06F;
  constexpr dakt::array<float, 4U> kRed        = {1.0F, 0.25F, 0.2F, 0.45F};
  constexpr dakt::array<float, 4U> kGreen      = {0.2F, 1.0F, 0.4F, 0.45F};

  const Matrix4                    Swing = rotateY(kSwing * dakt::sin(time)) * scale(kScreenSize);
  const Matrix4                    Spin  = kCubePlace * rotateY(time * kSpeed);
  const float fAspect = static_cast<float>(extent.width) / static_cast<float>(extent.height);

  m_report->check(m_device->Clear(0U, nullptr, kBuffers, kSky, 1.0F, 0U), "Clear");
  setCamera(project(fAspect) * rotateX(kPitch) * translate(-kEye.x(), -kEye.y(), -kEye.z()));

  setShaders(m_shaders.lit.ptr());
  setTint(kNoTint);
  setTexture(m_checker.ptr());
  drawMesh(m_floor_left, Matrix4());
  setSampler(kAnisotropy);
  drawMesh(m_floor_right, Matrix4());

  drawMesh(m_torus, Spin * rotateX(kTilt + (time * kSpeed)));
  setTexture(m_tiles.ptr());
  drawMesh(m_cube, Spin * rotateY(-time * kCubeSpeed));

  // Both sides of these are visible
  setRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  setShaders(m_shaders.flat.ptr());
  setTexture(m_picture.ptr());
  drawMesh(m_screen, kScreenPlace * Swing);

  setShaders(m_shaders.cutOut.ptr());
  setTexture(m_grid.ptr());
  drawMesh(m_plate, kPlatePlace * Swing);

  setBlending(true);
  setShaders(m_shaders.flat.ptr());
  setTexture(m_white.ptr());
  setTint(kRed);
  drawMesh(m_far_pane, kFarPane * scale(kPaneSize));
  setTint(kGreen);
  drawMesh(m_near_pane, kNearPane * scale(kPaneSize));
  setBlending(false);
}

void Scene::renderTriangles(float time, Extent extent) const {
  constexpr float    kMargin = 130.0F;
  constexpr float    kLength = 110.0F;
  constexpr float    kWidth  = 3.0F;
  constexpr float    kSpeed  = 0.02F;
  constexpr uint32t  kCount  = 9U;
  constexpr D3DCOLOR kBase   = 0xFFFF'FFFFU;
  constexpr D3DCOLOR kTip    = 0xFFFF'C040U;

  // The fixed-function pipeline, without a texture
  setFixedFunction();
  setTexture(nullptr);
  setRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
  m_report->check(m_device->SetTextureStageState(0U, D3DTSS_COLOROP, D3DTOP_SELECTARG2),
                  "SetTextureStageState");
  m_report->check(m_device->SetTextureStageState(0U, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2),
                  "SetTextureStageState");

  const float                 fCenterX = static_cast<float>(extent.width) - kMargin;
  dakt::vector<OverlayVertex> vertices;

  for (uint32t i = 0U; i < kCount; i++) {
    const float fAngle =
      kTurn * ((time * kSpeed) + (static_cast<float>(i) / static_cast<float>(kCount)));
    const float fX = dakt::cos(fAngle);
    const float fY = dakt::sin(fAngle);

    vertices.push_back(
      {.x = fCenterX - (fY * kWidth), .y = kMargin + (fX * kWidth), .color = kBase});
    vertices.push_back(
      {.x = fCenterX + (fY * kWidth), .y = kMargin - (fX * kWidth), .color = kBase});
    vertices.push_back(
      {.x = fCenterX + (fX * kLength), .y = kMargin + (fY * kLength), .color = kTip});
  }

  drawOverlay(D3DPT_TRIANGLELIST, kCount, vertices);
}

void Scene::renderInterface(float time, Extent extent) const {
  constexpr D3DCOLOR kPanel           = 0xB010'1822U;
  constexpr D3DCOLOR kFrame           = 0xFF80'A0C0U;
  constexpr D3DCOLOR kText            = 0xE0D8'E0E8U;
  constexpr D3DCOLOR kWhite           = 0xFFFF'FFFFU;
  constexpr float    kMargin          = 20.0F;
  constexpr float    kPortrait        = 72.0F;
  constexpr float    kBorder          = 6.0F;
  constexpr float    kThin            = 2.0F;
  constexpr float    kThick           = 4.0F;

  constexpr Bar      kPanelBar        = {.left       = 14.0F,
                                         .top        = 14.0F,
                                         .width      = 324.0F,
                                         .height     = 84.0F,
                                         .leftColor  = kPanel,
                                         .rightColor = 0x4010'1822U};
  constexpr Bar      kLifeBackground  = {.left       = 104.0F,
                                         .top        = 26.0F,
                                         .width      = 220.0F,
                                         .height     = 18.0F,
                                         .leftColor  = 0xFF30'0808U,
                                         .rightColor = 0xFF30'0808U};
  constexpr Bar      kLifeBar         = {.left       = 104.0F,
                                         .top        = 26.0F,
                                         .width      = 220.0F,
                                         .height     = 18.0F,
                                         .leftColor  = 0xFFC0'2020U,
                                         .rightColor = 0xFFFF'7040U};
  constexpr Bar      kEnergyBar       = {.left       = 104.0F,
                                         .top        = 50.0F,
                                         .width      = 220.0F,
                                         .height     = 10.0F,
                                         .leftColor  = 0xFF20'50C0U,
                                         .rightColor = 0xFF60'C0FFU};
  constexpr float    kSlot            = 40.0F;
  constexpr float    kSlotStep        = 46.0F;
  constexpr uint32t  kSlots           = 10U;
  constexpr float    kSlotsWidth      = static_cast<float>(kSlots) * kSlotStep;
  constexpr float    kLineHeight      = 12.0F;
  constexpr float    kGlyph           = 7.0F;
  constexpr uint32t  kLines           = 5U;
  constexpr uint32t  kGlyphs          = 26U;
  constexpr float    kChatWidth       = 220.0F;
  constexpr float    kChatHeight      = 80.0F;
  constexpr float    kSpeed           = 0.12F;

  const float        fLife            = kHalf + (kHalf * dakt::cos(time * kSpeed * kTurn));
  const float        fBottom          = static_cast<float>(extent.height) - kMargin;
  const float        fSlotsLeft       = (static_cast<float>(extent.width) - kSlotsWidth) * kHalf;
  const float        fSlotsTop        = fBottom - kSlot;
  const float        fChatTop         = fBottom - kChatHeight;

  // Panels, life and energy, and lines that look like text from afar
  dakt::vector<Bar> bars              = {kPanelBar, kLifeBackground, kLifeBar, kEnergyBar};
  bars[2U].width                     *= fLife;
  bars.push_back({.left       = fSlotsLeft - kBorder,
                  .top        = fSlotsTop - kBorder,
                  .width      = kSlotsWidth + kBorder,
                  .height     = kSlot + (2 * kBorder),
                  .leftColor  = kPanel,
                  .rightColor = kPanel});
  bars.push_back({.left       = kMargin,
                  .top        = fChatTop,
                  .width      = kChatWidth,
                  .height     = kChatHeight,
                  .leftColor  = kPanel,
                  .rightColor = kPanel});

  for (uint32t line = 0U; line < kLines; line++) {
    for (uint32t glyph = 0U; glyph < kGlyphs; glyph++) {
      constexpr uint32t kPattern = 0x9E37'79B1U;
      constexpr uint32t kShift   = 28U;
      const uint32t     Shape    = (((line * kGlyphs) + glyph + 1U) * kPattern) >> kShift;

      // Gaps between words
      if (Shape < 3U) {
        continue;
      }

      bars.push_back({.left   = kMargin + kGlyph + (static_cast<float>(glyph) * kGlyph),
                      .top    = fChatTop + kLineHeight + (static_cast<float>(line) * kLineHeight),
                      .width  = Shape % 2U == 0U ? kThin : kThick,
                      .height = Shape % 3U == 0U ? kThick : kGlyph,
                      .leftColor  = kText,
                      .rightColor = kText});
    }
  }

  setBlending(true);
  drawBars(bars);

  // Icons: a texture multiplied with a color
  m_report->check(m_device->SetTextureStageState(0U, D3DTSS_COLOROP, D3DTOP_MODULATE),
                  "SetTextureStageState");
  setTexture(m_checker.ptr());
  bars.clear();

  for (uint32t slot = 0U; slot < kSlots; slot++) {
    constexpr uint32t kStep = 0x0017'2B35U;
    bars.push_back({.left       = fSlotsLeft + (static_cast<float>(slot) * kSlotStep),
                    .top        = fSlotsTop,
                    .width      = kSlot,
                    .height     = kSlot,
                    .leftColor  = kFrame + (slot * kStep),
                    .rightColor = kWhite});
  }

  drawBars(bars);

  // The portrait shows the render target
  const Bar Portrait = {.left       = kMargin,
                        .top        = kMargin,
                        .width      = kPortrait,
                        .height     = kPortrait,
                        .leftColor  = kWhite,
                        .rightColor = kWhite};
  setTexture(m_picture.ptr());
  drawBars({&Portrait, 1U});
  setBlending(false);
}

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK
