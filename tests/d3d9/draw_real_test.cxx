/// @file draw_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws with the Direct3D 9 device on the driver of the machine, and compares every pixel
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <iostream>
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
using test::draw::Image;
using test::draw::kEverything;
using test::draw::kHalf;
using test::draw::kSize;
using test::draw::makeQuad;
using test::draw::Quad;
using test::draw::WindowVertex;
using test::real::RealDevice;

using Vector                     = dakt::array<float, 4>;

// Parts of the targets
constexpr RECT   kLeft           = {.left = 0, .top = 0, .right = kHalf, .bottom = kSize};
constexpr RECT   kTop            = {.left = 0, .top = 0, .right = kSize, .bottom = kHalf};
constexpr RECT   kInner          = {.left = 10, .top = 14, .right = 41, .bottom = 53};
constexpr RECT   kOther          = {.left = 30, .top = 5, .right = 60, .bottom = 40};

constexpr Vector kZero           = {0.0F, 0.0F, 0.0F, 0.0F};
constexpr float  kNear           = 0.25F;
constexpr float  kMiddle         = 0.5F;
constexpr float  kFar            = 0.75F;

/// A step of a color channel, and as a number for a shader
constexpr uint32t kStep          = 8U;
constexpr float   kStepValue     = 8.0F / 255.0F;

constexpr uint32t kIndicesInQuad = 6U;

auto              fromFloat(float value) -> DWORD {
  return dakt::bit_cast<DWORD>(value);
}

auto intersect(const RECT& a, const RECT& b) -> RECT {
  return {
   .left   = dakt::max(a.left, b.left),
   .top    = dakt::max(a.top, b.top),
   .right  = dakt::min(a.right, b.right),
   .bottom = dakt::min(a.bottom, b.bottom),
  };
}

/// @returns An image in which every pixel has another color
auto makeGradient() -> Image {
  constexpr D3DCOLOR kAlpha     = 0xFF00'0000U;
  constexpr uint32t  kRedShift  = 16U;
  constexpr uint32t  kBlueShift = 1U;

  Image              image(Color::kBlack);

  for (LONG y = 0; y < kSize; y++) {
    for (LONG x = 0; x < kSize; x++) {
      const auto X   = static_cast<uint32t>(x);
      const auto Y   = static_cast<uint32t>(y);
      image.at(x, y) = kAlpha | (X << (kRedShift + 1U)) | ((X ^ Y) << kBlueShift);
    }
  }

  return image;
}

/// @returns A dynamic texture with an image
auto makeTexture(const Canvas& canvas, const Image& image) -> Com<IDirect3DTexture9> {
  Com<IDirect3DTexture9> texture = canvas.createTexture(D3DUSAGE_DYNAMIC);
  Image                  copy    = image;
  Canvas::write(*texture.ptr(), copy);
  return texture;
}

/// @returns The first level of a texture
auto levelOf(const Com<IDirect3DTexture9>& texture, UINT level = 0U) -> Com<IDirect3DSurface9> {
  Com<IDirect3DSurface9> surface;
  texture->GetSurfaceLevel(level, &surface);
  return surface;
}

// Shaders

/// @brief A vertex in clip space, for the shaders of the test
struct ShaderVertex {
    Vector position = kZero;
    Vector texcoord = kZero;
};

constexpr auto kShaderElements = dakt::to_array<D3DVERTEXELEMENT9>({
 {.Stream     = 0U,
  .Offset     = 0U,
  .Type       = D3DDECLTYPE_FLOAT4,
  .Method     = 0U,
  .Usage      = D3DDECLUSAGE_POSITION,
  .UsageIndex = 0U},
 {.Stream     = 0U,
  .Offset     = 16U,
  .Type       = D3DDECLTYPE_FLOAT4,
  .Method     = 0U,
  .Usage      = D3DDECLUSAGE_TEXCOORD,
  .UsageIndex = 0U},
 D3DDECL_END(),
});

/// @returns The four corners of a rectangle in clip space
auto makeClipQuad(const RECT& rect) -> dakt::array<ShaderVertex, 4> {
  constexpr float kScale = 2.0F / static_cast<float>(kSize);
  // Pixel centers are at whole numbers, so everything moves by half a pixel
  const auto Make        = [](LONG x, LONG y) -> ShaderVertex {
    const float fX = static_cast<float>(x) - kMiddle;
    const float fY = static_cast<float>(y) - kMiddle;
    return {
     .position = {                             (fX * kScale) - 1.0F,1.0F - (fY * kScale),0.0F, 1.0F                 },
     .texcoord = {static_cast<float>(x) / static_cast<float>(kSize),
                  static_cast<float>(y) / static_cast<float>(kSize),
                  0.0F, 1.0F},
    };
  };

  return {Make(rect.left, rect.top),
          Make(rect.right, rect.top),
          Make(rect.left, rect.bottom),
          Make(rect.right, rect.bottom)};
}

/// @brief Draws with shaders from static buffers, with and without indices
void checkShaders(test::Checker& checker, const Canvas& canvas) {
  constexpr uint32t kStride         = sizeof(ShaderVertex);
  // Behind two indices that are not used, and from the second rectangle on
  constexpr auto   kIndices         = dakt::to_array<uint16t>({7U, 7U, 0U, 1U, 2U, 2U, 1U, 3U});
  constexpr Vector kGreen           = {0.0F, 1.0F, 0.0F, 1.0F};
  constexpr Vector kBlue            = {0.0F, 0.0F, 1.0F, 1.0F};
  // Two pixels to the right
  constexpr Vector           kMove  = {4.0F / static_cast<float>(kSize), 0.0F, 0.0F, 0.0F};

  const auto                 First  = makeClipQuad(kInner);
  const auto                 Second = makeClipQuad(kOther);
  dakt::vector<ShaderVertex> vertices(First.begin(), First.end());
  vertices.insert(vertices.end(), Second.begin(), Second.end());

  const auto Vs          = canvas.createVertexShader(test::draw::makeVertexShader());
  const auto Ps          = canvas.createPixelShader(test::draw::makeConstantShader());
  const auto Vertices    = canvas.createVertices(dakt::span<const ShaderVertex>(vertices));
  const auto Indices     = canvas.createIndices(kIndices);
  const auto Declaration = canvas.createDeclaration(kShaderElements);
  const auto Target      = canvas.createTarget();

  canvas.bind(Target.ptr());
  canvas->SetVertexDeclaration(Declaration.ptr());
  canvas->SetVertexShader(Vs.ptr());
  canvas->SetPixelShader(Ps.ptr());
  canvas->SetStreamSource(0U, Vertices.ptr(), 0U, kStride);
  canvas->SetIndices(Indices.ptr());
  canvas->SetVertexShaderConstantF(0U, kZero.data(), 1U);
  canvas->SetPixelShaderConstantF(0U, kGreen.data(), 1U);

  checker.check(canvas->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0U, 2U) == D3D_OK, "without indices");
  canvas->SetPixelShaderConstantF(0U, kBlue.data(), 1U);
  canvas->SetVertexShaderConstantF(0U, kMove.data(), 1U);
  checker.check(canvas->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 4, 0U, 4U, 2U, 2U) == D3D_OK,
                "with indices, a base vertex and a first index");

  RECT moved   = kOther;
  moved.left  += 2;
  moved.right += 2;
  Image expected(Color::kBlack);
  expected.fill(kInner, Color::kGreen).fill(moved, Color::kBlue);
  checker.check(canvas.read(Target.ptr()) == expected, "two rectangles drawn by shaders");

  // From another vertex on
  canvas->SetVertexShaderConstantF(0U, kZero.data(), 1U);
  canvas->DrawPrimitive(D3DPT_TRIANGLESTRIP, 4U, 2U);
  // And the same through the offset of the stream
  canvas->SetStreamSource(0U, Vertices.ptr(), 4U * kStride, kStride);
  canvas->SetPixelShaderConstantF(0U, kGreen.data(), 1U);
  canvas->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0U, 1U);
  const Image Result = canvas.read(Target.ptr());
  checker.check(Result.at(kOther.left, kOther.bottom - 2)
                  == Color::kGreen
                  && Result.at(kOther.right - 1, kOther.bottom - 2)
                  == Color::kBlue,
                "one triangle over the rectangle");

  canvas.reset();
}

/// @brief Draws transformed vertices as the full-screen passes of the game: a vertex shader is set,
///        but must not run
void checkTransformedVertices(test::Checker& checker, const Canvas& canvas) {
  // Would move everything out of the target
  constexpr Vector kFarAway = {9.0F, 9.0F, 0.0F, 0.0F};

  const Image      Gradient = makeGradient();
  const auto       Texture  = makeTexture(canvas, Gradient);
  const auto       Target   = canvas.createTarget();
  const auto       Vs       = canvas.createVertexShader(test::draw::makeVertexShader());
  const auto       Ps       = canvas.createPixelShader(test::draw::makeTextureShader());

  canvas.bind(Target.ptr());
  checker.check(canvas.tryDrawQuad(kInner, Color::kRed) == D3D_OK, "a rectangle with a color");
  Image expected(Color::kBlack);
  checker.check(canvas.read(Target.ptr()) == expected.fill(kInner, Color::kRed),
                "exactly the pixels of the rectangle");

  canvas.showTexture(Texture.ptr());
  canvas.drawQuad(kEverything, Color::kWhite);
  checker.check(canvas.read(Target.ptr()) == Gradient, "every pixel shows its own texel");

  canvas.bind(Target.ptr());
  canvas->SetVertexShader(Vs.ptr());
  canvas->SetVertexShaderConstantF(0U, kFarAway.data(), 1U);
  canvas->SetPixelShader(Ps.ptr());
  canvas->SetPixelShaderConstantF(0U, kZero.data(), 1U);
  canvas->SetPixelShaderConstantF(1U, kZero.data(), 1U);
  canvas.drawQuad(kEverything, Color::kWhite);
  checker.check(canvas.read(Target.ptr()) == Gradient, "transformed vertices bypass the shader");

  // A smaller viewport moves nothing, but cuts off what is outside
  constexpr D3DVIEWPORT9 kViewport = {
   .X = 8U, .Y = 4U, .Width = 30U, .Height = 40U, .MinZ = 0.0F, .MaxZ = 1.0F};
  constexpr RECT kPart = {.left = 8, .top = 4, .right = 38, .bottom = 44};
  canvas.reset();
  canvas.bind(Target.ptr());
  canvas->SetViewport(&kViewport);
  canvas.drawQuad(kInner, Color::kBlue);
  expected.fill(kEverything, Color::kBlack).fill(intersect(kPart, kInner), Color::kBlue);
  checker.check(canvas.read(Target.ptr()) == expected, "a viewport at another place");

  canvas.reset();
}

/// @brief Draws as the loading screens of the game: untransformed vertices with lighting on, whose
///        color comes from the emissive material source
void checkFixedFunction(test::Checker& checker, const Canvas& canvas) {
  struct Vertex {
      float    x     = 0.0F;
      float    y     = 0.0F;
      float    z     = 0.0F;
      D3DCOLOR color = 0U;
      float    u     = 0.0F;
      float    v     = 0.0F;
  };

  constexpr DWORD    kFvf         = D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1;
  constexpr float    kScale       = 2.0F / static_cast<float>(kSize);
  constexpr D3DCOLOR kColor       = 0xFF80'4020U;
  constexpr int      kRounded     = 1;

  // From pixels to clip space
  constexpr D3DMATRIX kProjection = {._11 = kScale,
                                     ._12 = 0.0F,
                                     ._13 = 0.0F,
                                     ._14 = 0.0F,
                                     ._21 = 0.0F,
                                     ._22 = -kScale,
                                     ._23 = 0.0F,
                                     ._24 = 0.0F,
                                     ._31 = 0.0F,
                                     ._32 = 0.0F,
                                     ._33 = 1.0F,
                                     ._34 = 0.0F,
                                     ._41 = -1.0F,
                                     ._42 = 1.0F,
                                     ._43 = 0.0F,
                                     ._44 = 1.0F};
  // Half a pixel, for the pixel centers
  constexpr D3DMATRIX kView       = {._11 = 1.0F,
                                     ._12 = 0.0F,
                                     ._13 = 0.0F,
                                     ._14 = 0.0F,
                                     ._21 = 0.0F,
                                     ._22 = 1.0F,
                                     ._23 = 0.0F,
                                     ._24 = 0.0F,
                                     ._31 = 0.0F,
                                     ._32 = 0.0F,
                                     ._33 = 1.0F,
                                     ._34 = 0.0F,
                                     ._41 = -0.5F,
                                     ._42 = -0.5F,
                                     ._43 = 0.0F,
                                     ._44 = 1.0F};

  const auto          MakeVertex  = [](LONG x, LONG y) -> Vertex {
    return {.x     = static_cast<float>(x),
            .y     = static_cast<float>(y),
            .z     = 0.0F,
            .color = kColor,
            .u     = static_cast<float>(x) / static_cast<float>(kSize),
            .v     = static_cast<float>(y) / static_cast<float>(kSize)};
  };
  const dakt::array<Vertex, 4> Vertices = {MakeVertex(kInner.left, kInner.top),
                                           MakeVertex(kInner.right, kInner.top),
                                           MakeVertex(kInner.left, kInner.bottom),
                                           MakeVertex(kInner.right, kInner.bottom)};

  const auto                   Texture  = makeTexture(canvas, Image(Color::kWhite));
  const auto                   Target   = canvas.createTarget();

  canvas.bind(Target.ptr());
  canvas->SetFVF(kFvf);
  canvas->SetTransform(D3DTS_PROJECTION, &kProjection);
  canvas->SetTransform(D3DTS_VIEW, &kView);
  canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  canvas->SetRenderState(D3DRS_LIGHTING, TRUE);
  canvas->SetRenderState(D3DRS_EMISSIVEMATERIALSOURCE, D3DMCS_COLOR1);
  canvas.showTexture(Texture.ptr());
  canvas->SetTextureStageState(0U, D3DTSS_COLOROP, D3DTOP_MODULATE);

  const auto Draw = [&]() -> Image {
    canvas->Clear(0U, nullptr, D3DCLEAR_TARGET, Color::kBlack, 1.0F, 0U);
    canvas->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2U, Vertices.data(), sizeof(Vertex));
    return canvas.read(Target.ptr());
  };

  Image expected(Color::kBlack);
  expected.fill(kInner, kColor);
  checker.check(Draw().isClose(expected, kRounded), "the color of the vertices is emissive");

  canvas->SetRenderState(D3DRS_EMISSIVEMATERIALSOURCE, D3DMCS_MATERIAL);
  Image dark(Color::kBlack);
  checker.check(Draw() == dark, "without a material source and lights it is black");

  // Three quarters of the color, from the light and the material. The normal is missing, so only
  // ambient light counts.
  constexpr D3DCOLOR kAmbient    = 0x0080'8080U;
  constexpr D3DCOLOR kAmbientLit = 0xFF80'0000U;
  D3DMATERIAL9       material    = {};
  material.Ambient               = {.r = 1.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F};
  canvas->SetMaterial(&material);
  canvas->SetRenderState(D3DRS_AMBIENT, kAmbient);
  expected.fill(kInner, kAmbientLit);
  checker.check(Draw().isClose(expected, kRounded), "ambient light");

  canvas->SetRenderState(D3DRS_LIGHTING, FALSE);
  expected.fill(kInner, kColor);
  checker.check(Draw().isClose(expected, kRounded), "without lighting");

  material = {};
  canvas->SetMaterial(&material);
  canvas.reset();
}

/// @brief Texture stages that write to the temporary register, and more than one stage
void checkTextureStages(test::Checker& checker, const Canvas& canvas) {
  constexpr D3DCOLOR kFactor  = 0xFF00'8000U;

  const Image        Gradient = makeGradient();
  const auto         Texture  = makeTexture(canvas, Gradient);
  const auto         Red      = makeTexture(canvas, Image(Color::kRed));
  const auto         Target   = canvas.createTarget();

  // The result of the last stage is the color, wherever the stage writes it
  canvas.bind(Target.ptr());
  canvas.showTexture(Texture.ptr());
  canvas->SetTextureStageState(0U, D3DTSS_RESULTARG, D3DTA_TEMP);
  canvas.drawQuad(kEverything, Color::kWhite);
  checker.check(canvas.read(Target.ptr()) == Gradient,
                "a single stage that writes to the register");

  // Red from the second texture, plus a constant
  canvas->SetTextureStageState(0U, D3DTSS_RESULTARG, D3DTA_CURRENT);
  canvas->SetTexture(1U, Red.ptr());
  canvas->SetTextureStageState(1U, D3DTSS_COLOROP, D3DTOP_ADD);
  canvas->SetTextureStageState(1U, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  canvas->SetTextureStageState(1U, D3DTSS_COLORARG2, D3DTA_TFACTOR);
  canvas->SetRenderState(D3DRS_TEXTUREFACTOR, kFactor);
  canvas.drawQuad(kEverything, Color::kWhite);
  checker.check(canvas.read(Target.ptr()) == Image(Color::kRed | kFactor), "two stages");

  // Without its texture, a stage that needs it turns off all others
  canvas->SetTexture(1U, nullptr);
  canvas.drawQuad(kEverything, Color::kWhite);
  checker.check(canvas.read(Target.ptr()) == Gradient, "a stage without its texture");

  canvas.reset();
}

/// @brief Samples with several states, and slots without a texture
void checkSampling(test::Checker& checker, const Canvas& canvas) {
  constexpr auto   kRepeat  = static_cast<float>(kHalf);
  constexpr Vector kRed     = {1.0F, 0.0F, 0.0F, 0.0F};

  const Image      Gradient = makeGradient();
  const auto       Texture  = makeTexture(canvas, Gradient);
  const auto       Target   = canvas.createTarget();

  // Coordinates from 0 to 2
  const auto Expect         = [&](auto texelOf) -> Image {
    Image image(Color::kBlack);

    for (LONG y = 0; y < kSize; y++) {
      for (LONG x = 0; x < kSize; x++) {
        image.at(x, y) = texelOf((2 * x) + 1, (2 * y) + 1);
      }
    }

    return image;
  };

  canvas.bind(Target.ptr());
  canvas.showTexture(Texture.ptr());
  canvas.drawQuad(kEverything, Color::kWhite, 0.0F, kRepeat);
  checker.check(canvas.read(Target.ptr()) == Expect([&](LONG x, LONG y) -> D3DCOLOR {
                  return Gradient.at(x % kSize, y % kSize);
                }),
                "repeated");

  canvas->SetSamplerState(0U, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
  canvas->SetSamplerState(0U, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
  canvas.drawQuad(kEverything, Color::kWhite, 0.0F, kRepeat);
  checker.check(canvas.read(Target.ptr()) == Expect([&](LONG x, LONG y) -> D3DCOLOR {
                  return Gradient.at(dakt::min(x, kSize - 1), dakt::min(y, kSize - 1));
                }),
                "clamped");

  canvas->SetSamplerState(0U, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
  canvas->SetSamplerState(0U, D3DSAMP_BORDERCOLOR, Color::kGreen);
  canvas.drawQuad(kEverything, Color::kWhite, 0.0F, kRepeat);
  checker.check(canvas.read(Target.ptr()) == Expect([&](LONG x, LONG y) -> D3DCOLOR {
                  return x < kSize ? Gradient.at(x, dakt::min(y, kSize - 1)) : Color::kGreen;
                }),
                "with a border color");

  // The game has 37 pairs of a shader and a sampler without a texture. It reads as opaque black.
  const auto Ps = canvas.createPixelShader(test::draw::makeTextureShader());
  canvas->SetPixelShader(Ps.ptr());
  canvas->SetPixelShaderConstantF(0U, kRed.data(), 1U);
  canvas->SetPixelShaderConstantF(1U, kZero.data(), 1U);
  canvas->SetTexture(0U, nullptr);
  canvas.drawQuad(kEverything, Color::kWhite);
  checker.check(canvas.read(Target.ptr()) == Image(Color::kRed), "a sampler without a texture");

  canvas.reset();
}

/// @brief The mip maps of render targets, and managed textures, are updated by the next draw
void checkLazyTextures(test::Checker& checker, const Canvas& canvas) {
  const Image Gradient = makeGradient();
  Image       image    = Gradient;
  const auto  Target   = canvas.createTarget();

  const auto  Managed  = canvas.createTexture(0U, D3DPOOL_MANAGED);
  Canvas::write(*Managed.ptr(), image);
  canvas.bind(Target.ptr());
  canvas.showTexture(Managed.ptr());
  canvas.drawQuad(kEverything, Color::kWhite);
  checker.check(canvas.read(Target.ptr()) == Gradient, "a managed texture is uploaded");

  image.fill(kEverything, Color::kBlue);
  Canvas::write(*Managed.ptr(), image);
  canvas.drawQuad(kLeft, Color::kWhite);
  Image expected = Gradient;
  checker.check(canvas.read(Target.ptr()) == expected.fill(kLeft, Color::kBlue),
                "and again when it is bound and changes");

  // Drawn at an eighth of the size, only a smaller level has one color for each pixel
  constexpr LONG kSmall     = 8;
  constexpr RECT kSmallRect = {.left = 0, .top = 0, .right = kSmall, .bottom = kSmall};
  const auto     Mipped     = canvas.createTexture(
    D3DUSAGE_RENDERTARGET | D3DUSAGE_AUTOGENMIPMAP, D3DPOOL_DEFAULT, D3DFMT_A8R8G8B8, kSize, 0U);

  for (const D3DCOLOR Shade : {Color::kRed, Color::kGreen}) {
    canvas.reset();
    canvas.bind(levelOf(Mipped).ptr(), Shade);
    canvas.bind(Target.ptr());
    canvas.showTexture(Mipped.ptr());
    canvas->SetSamplerState(0U, D3DSAMP_MIPFILTER, D3DTEXF_POINT);
    canvas->SetSamplerState(0U, D3DSAMP_MAXMIPLEVEL, 3U);
    canvas.drawQuad(kSmallRect, Color::kWhite, 0.0F, static_cast<float>(kSmall));
    expected.fill(kEverything, Color::kBlack).fill(kSmallRect, Shade);
    checker.check(canvas.read(Target.ptr()) == expected, "mip maps follow the first level");
  }

  canvas.reset();
}

// Output

void checkAlphaTest(test::Checker& checker, const Canvas& canvas) {
  constexpr DWORD   kReference = 192U;
  constexpr uint32t kAlpha     = 24U;
  constexpr LONG    kColumns   = 4;

  struct Column {
      DWORD alpha;
      bool  isDrawn;
  };

  constexpr auto kCases = dakt::to_array<Column>({
   {  .alpha = 0U, .isDrawn = false},
   {.alpha = 191U, .isDrawn = false},
   {.alpha = 192U,  .isDrawn = true},
   {.alpha = 255U,  .isDrawn = true},
  });

  const auto     Target = canvas.createTarget();

  for (const bool bEnabled : {true, false}) {
    canvas.bind(Target.ptr());
    canvas->SetRenderState(D3DRS_ALPHATESTENABLE, bEnabled ? TRUE : FALSE);
    canvas->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    canvas->SetRenderState(D3DRS_ALPHAREF, kReference);

    Image expected(Color::kBlack);
    LONG  left = 0;

    for (const Column& column : kCases) {
      const D3DCOLOR Shade = (column.alpha << kAlpha) | 0xFFFFU;
      const RECT     Part  = {
       .left = left, .top = 0, .right = left + (kSize / kColumns), .bottom = kSize};
      canvas.drawQuad(Part, Shade);
      expected.fill(Part, column.isDrawn || !bEnabled ? Shade : Color::kBlack);
      left = Part.right;
    }

    checker.check(canvas.read(Target.ptr()) == expected, "the alpha test");
  }

  canvas.reset();
}

/// @brief Depth and stencil tests on D24S8, as for the interface of the game
void checkDepthStencil(test::Checker& checker, const Canvas& canvas) {
  constexpr DWORD kAll       = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;
  constexpr DWORD kReference = 5U;

  const auto      Target     = canvas.createTarget();
  const auto      Depth      = canvas.createDepth();

  canvas->SetRenderTarget(0U, Target.ptr());
  canvas->SetDepthStencilSurface(Depth.ptr());
  canvas->Clear(0U, nullptr, kAll, Color::kBlack, 1.0F, 0U);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);

  canvas.drawQuad(kInner, Color::kRed, kMiddle);
  canvas.drawQuad(kOther, Color::kGreen, kFar);
  canvas->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
  canvas.drawQuad(kLeft, Color::kBlue, kNear);
  canvas->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
  // Behind the last one, which did not write any depth
  canvas.drawQuad(kTop, Color::kWhite, kMiddle);

  Image expected(Color::kBlack);
  expected.fill(kOther, Color::kGreen)
    .fill(kInner, Color::kRed)
    .fill(kLeft, Color::kBlue)
    .fill(kTop, Color::kWhite);
  checker.check(canvas.read(Target.ptr()) == expected, "the depth test");

  // Marks a rectangle without drawing, and then draws only there
  canvas->Clear(0U, nullptr, kAll, Color::kBlack, 1.0F, 0U);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
  canvas->SetRenderState(D3DRS_STENCILENABLE, TRUE);
  canvas->SetRenderState(D3DRS_STENCILREF, kReference);
  canvas->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
  canvas->SetRenderState(D3DRS_COLORWRITEENABLE, 0U);
  canvas.drawQuad(kInner, Color::kWhite);
  canvas->SetRenderState(D3DRS_COLORWRITEENABLE,
                         D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_ALPHA);
  canvas->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
  canvas->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
  canvas.drawQuad(kEverything, Color::kWhite);
  expected.fill(kEverything, Color::kBlack).fill(kInner, Color::kRed);
  checker.check(canvas.read(Target.ptr()) == expected, "a stencil mask, and a color write mask");

  canvas.reset();
}

/// @brief Compares with a depth texture in D24S8, as the shadow maps of the game
void checkDepthComparison(test::Checker& checker, const Canvas& canvas) {
  constexpr DWORD kDepth = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER;

  const auto      Map = canvas.createTexture(D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT, D3DFMT_D24S8);
  const auto      Color0  = canvas.createTarget();
  const auto      Target  = canvas.createTarget();
  const auto      Surface = levelOf(Map);
  const auto      Ps      = canvas.createPixelShader(test::draw::makeTextureShader());

  // The left half is near, the right half is far
  canvas->SetRenderTarget(0U, Color0.ptr());
  canvas->SetDepthStencilSurface(Surface.ptr());
  canvas->Clear(0U, nullptr, kDepth, Color::kBlack, kFar, 0U);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  canvas->SetRenderState(D3DRS_COLORWRITEENABLE, 0U);
  canvas.drawQuad(kLeft, Color::kWhite, kNear);

  canvas.reset();
  canvas.bind(Target.ptr());
  canvas->SetTexture(0U, Map.ptr());
  canvas->SetPixelShader(Ps.ptr());
  canvas->SetPixelShaderConstantF(0U, kZero.data(), 1U);

  struct Case {
      float    reference;
      D3DCOLOR left;
      D3DCOLOR right;
  };

  // The comparison gives 1 in all channels if the reference is not behind the depth
  for (const Case& entry : dakt::to_array<Case>({
        {   .reference = 0.1F, .left = Color::kWhite, .right = Color::kWhite},
        {.reference = kMiddle,  .left = Color::kNone, .right = Color::kWhite},
        {   .reference = 0.9F,  .left = Color::kNone,  .right = Color::kNone},
  })) {
    const Vector Reference = {0.0F, 0.0F, entry.reference, 1.0F};
    canvas->SetPixelShaderConstantF(1U, Reference.data(), 1U);
    canvas.drawQuad(kEverything, Color::kWhite);

    Image expected(entry.right);
    checker.check(canvas.read(Target.ptr()) == expected.fill(kLeft, entry.left),
                  "a comparison with the depth texture");
  }

  // The same texture is the depth buffer as well, without writes, and still tests
  constexpr Vector kReference = {0.0F, 0.0F, kMiddle, 1.0F};
  canvas.bind(Target.ptr(), Color::kBlue);
  canvas->SetDepthStencilSurface(Surface.ptr());
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  canvas->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
  canvas->SetPixelShaderConstantF(1U, kReference.data(), 1U);
  canvas.drawQuad(kEverything, Color::kWhite, kMiddle);
  Image expected(Color::kWhite);
  checker.check(canvas.read(Target.ptr()) == expected.fill(kLeft, Color::kBlue),
                "a depth buffer that is only read");

  canvas.reset();
}

/// @brief Reads the texture that is the render target, as the depth of field of the game does
void checkFeedbackLoop(test::Checker& checker, const Canvas& canvas) {
  constexpr uint32t kDraws      = 12U;
  constexpr uint32t kGreenShift = 8U;
  constexpr Vector  kAdd        = {0.0F, kStepValue, 0.0F, 0.0F};

  const auto        Texture     = canvas.createTexture(D3DUSAGE_RENDERTARGET);
  const auto        Surface     = levelOf(Texture);
  const auto        Ps          = canvas.createPixelShader(test::draw::makeTextureShader());

  // Twice, because the image is changed for it at the first time
  for (uint32t round = 0U; round < 2U; round++) {
    canvas.bind(Surface.ptr());
    canvas->SetTexture(0U, Texture.ptr());
    canvas->SetPixelShader(Ps.ptr());
    canvas->SetPixelShaderConstantF(0U, kAdd.data(), 1U);
    canvas->SetPixelShaderConstantF(1U, kZero.data(), 1U);

    // Each draw adds to what the ones before it have written
    for (uint32t i = 0U; i < kDraws; i++) {
      canvas.drawQuad(kInner, Color::kWhite);
    }

    Image expected(Color::kBlack);
    checker.check(canvas.read(Surface.ptr())
                    == expected.fill(kInner, Color::kBlack | ((kDraws * kStep) << kGreenShift)),
                  "every draw sees the ones before it");
    canvas.reset();
  }

  // The second target is not written to, so it can be read without any of this
  const auto Target = canvas.createTarget();
  canvas.bind(Surface.ptr(), Color::kRed);
  canvas.bind(Target.ptr());
  canvas->SetRenderTarget(1U, Surface.ptr());
  canvas.showTexture(Texture.ptr());
  canvas.drawQuad(kInner, Color::kWhite);
  Image expected(Color::kBlack);
  checker.check(canvas.read(Target.ptr())
                  == expected.fill(kInner, Color::kRed)
                  && canvas.read(Surface.ptr())
                  == Image(Color::kRed),
                "a target that is only read");

  canvas.reset();
}

void checkBlending(test::Checker& checker, const Canvas& canvas) {
  constexpr D3DCOLOR kHalfRed = 0x80FF'0000U;
  constexpr D3DCOLOR kMixed   = 0xBF80'007FU;
  constexpr D3DCOLOR kGrey    = 0xFF40'4040U;
  constexpr D3DCOLOR kInverse = 0xFFBF'BFBFU;
  constexpr int      kRounded = 1;

  const auto         Target   = canvas.createTarget();

  canvas.bind(Target.ptr(), Color::kBlue);
  canvas->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
  canvas->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
  canvas->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
  canvas.drawQuad(kInner, kHalfRed);
  Image expected(Color::kBlue);
  checker.check(canvas.read(Target.ptr()).isClose(expected.fill(kInner, kMixed), kRounded),
                "alpha blending");

  canvas.bind(Target.ptr(), Color::kWhite);
  canvas->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
  canvas->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
  canvas->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_REVSUBTRACT);
  canvas->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
  canvas.drawQuad(kInner, kGrey);
  expected.fill(kEverything, Color::kWhite).fill(kInner, kInverse);
  checker.check(canvas.read(Target.ptr()).isClose(expected, kRounded),
                "subtraction with separate alpha");

  // X8R8G8B8 has no alpha, so that of the target counts as 1
  const auto Opaque = canvas.createTarget(D3DMULTISAMPLE_NONE, D3DFMT_X8R8G8B8);
  canvas.reset();
  canvas.bind(Opaque.ptr(), Color::kNone);
  canvas->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
  canvas->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_DESTALPHA);
  canvas->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVDESTALPHA);
  canvas.drawQuad(kInner, Color::kGreen);
  const Image Result = canvas.read(Opaque.ptr(), D3DFMT_X8R8G8B8);
  checker.check((Result.at(kInner.left, kInner.top) & ~Color::kBlack)
                  == (Color::kGreen & ~Color::kBlack)
                  && (Result.at(0, 0) & ~Color::kBlack)
                  == 0U,
                "the alpha of a target without one");

  canvas.reset();
}

/// @brief A target with four samples, which StretchRect resolves
void checkMultisampling(test::Checker& checker, const Canvas& canvas) {
  constexpr DWORD kAll   = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER;

  const auto      Target = canvas.createTarget(D3DMULTISAMPLE_4_SAMPLES);
  const auto      Depth  = canvas.createDepth(kSize, D3DMULTISAMPLE_4_SAMPLES);

  canvas->SetRenderTarget(0U, Target.ptr());
  canvas->SetDepthStencilSurface(Depth.ptr());
  canvas->Clear(0U, nullptr, kAll, Color::kBlack, 1.0F, 0U);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  canvas->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);

  // The upper left half of the target, whose edge crosses the pixels of the diagonal
  canvas->DrawPrimitiveUP(D3DPT_TRIANGLELIST,
                          1U,
                          makeQuad(kEverything, Color::kWhite, kMiddle).data(),
                          sizeof(WindowVertex));
  // Behind it
  canvas.drawQuad(kInner, Color::kRed, kFar);

  const Image Result = canvas.read(Target.ptr());
  Image       behind(Color::kBlack);
  behind.fill(kInner, Color::kRed);
  uint32t wrong = 0U;
  uint32t mixed = 0U;

  for (LONG y = 0; y < kSize; y++) {
    for (LONG x = 0; x < kSize; x++) {
      const LONG     lDiagonal  = x + y - (kSize - 1);
      const D3DCOLOR Expected   = lDiagonal < 0 ? Color::kWhite : behind.at(x, y);
      const bool     bExpected  = Result.at(x, y) == Expected;

      wrong                    += lDiagonal != 0 && !bExpected ? 1U : 0U;
      mixed += lDiagonal == 0 && !bExpected && Result.at(x, y) != Color::kWhite ? 1U : 0U;
    }
  }

  checker.check(wrong == 0U, "whole pixels on both sides of the edge");
  checker.check(mixed == static_cast<uint32t>(kSize), "every pixel of the edge is a mixture");

  // One sample of each pixel: a quarter of the light, which is 137 in sRGB, and of the alpha value
  constexpr DWORD kFirstSample = 1U;
  constexpr int   kRounded     = 1;
  constexpr auto  kQuarter     = D3DCOLOR{0x4089'8989U};
  canvas.bind(Target.ptr(), Color::kNone);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
  canvas->SetRenderState(D3DRS_MULTISAMPLEMASK, kFirstSample);
  canvas.drawQuad(kInner, Color::kWhite);
  Image expected(Color::kNone);
  checker.check(canvas.read(Target.ptr()).isClose(expected.fill(kInner, kQuarter), kRounded),
                "the sample mask");

  canvas.reset();
}

// Clears

void checkClears(test::Checker& checker, const Canvas& canvas) {
  constexpr D3DVIEWPORT9 kViewport = {
   .X = 8U, .Y = 12U, .Width = 40U, .Height = 30U, .MinZ = 0.0F, .MaxZ = 1.0F};
  constexpr RECT kArea = {.left = 8, .top = 12, .right = 48, .bottom = 42};

  struct Case {
      RECT scissor;
      bool useScissor;
  };

  constexpr auto kCases = dakt::to_array<Case>({
   {                                      .scissor = kEverything, .useScissor = false},
   {                                           .scissor = kInner,  .useScissor = true},
   // More to the right than the viewport goes
   {                                           .scissor = kOther,  .useScissor = true},
   // Next to the viewport
   {  .scissor = {.left = 0, .top = 0, .right = 5, .bottom = 64},  .useScissor = true},
   {.scissor = {.left = 50, .top = 0, .right = 64, .bottom = 64},  .useScissor = true},
  });

  constexpr auto kRects = dakt::to_array<D3DRECT>({
   { .x1 = 0,  .y1 = 0, .x2 = 20, .y2 = 20},
   {.x1 = 30, .y1 = -5, .x2 = 90, .y2 = 90},
   {.x1 = 25, .y1 = 30, .x2 = 20, .y2 = 40},
  });

  const auto     Target = canvas.createTarget();

  for (const Case& entry : kCases) {
    const RECT Part = entry.useScissor ? intersect(kArea, entry.scissor) : kArea;

    canvas.bind(Target.ptr());
    canvas->SetViewport(&kViewport);
    canvas->SetScissorRect(&entry.scissor);
    canvas->SetRenderState(D3DRS_SCISSORTESTENABLE, entry.useScissor ? TRUE : FALSE);
    canvas->Clear(0U, nullptr, D3DCLEAR_TARGET, Color::kGreen, 0.0F, 0U);
    canvas->Clear(
      static_cast<DWORD>(kRects.size()), kRects.data(), D3DCLEAR_TARGET, Color::kRed, 0.0F, 0U);
    // A draw is cut off in the same way
    canvas.drawQuad(kTop, Color::kBlue);

    Image expected(Color::kBlack);
    expected.fill(Part, Color::kGreen);

    for (const D3DRECT& rect : kRects) {
      expected.fill(
        intersect(Part, {.left = rect.x1, .top = rect.y1, .right = rect.x2, .bottom = rect.y2}),
        Color::kRed);
    }

    expected.fill(intersect(Part, kTop), Color::kBlue);
    canvas->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    checker.check(canvas.read(Target.ptr()) == expected, "clears in a part of the target");
  }

  // A viewport and a rectangle that are larger than the target
  constexpr D3DVIEWPORT9 kLargeView = {
   .X = 0U, .Y = 0U, .Width = 2U * kSize, .Height = 2U * kSize, .MinZ = 0.0F, .MaxZ = 1.0F};
  constexpr D3DRECT kLargeRect = {.x1 = kHalf, .y1 = kHalf, .x2 = 2 * kSize, .y2 = 2 * kSize};
  canvas.bind(Target.ptr());
  canvas->SetViewport(&kLargeView);
  canvas->Clear(1U, &kLargeRect, D3DCLEAR_TARGET, Color::kRed, 0.0F, 0U);
  Image corner(Color::kBlack);
  checker.check(
    canvas.read(Target.ptr())
      == corner.fill({.left = kHalf, .top = kHalf, .right = kSize, .bottom = kSize}, Color::kRed),
    "a clear past the edge of the target");

  // Depth in the left half only, as the shadow maps of the game
  constexpr D3DVIEWPORT9 kLeftView = {
   .X = 0U, .Y = 0U, .Width = kHalf, .Height = kSize, .MinZ = 0.0F, .MaxZ = 1.0F};
  constexpr D3DVIEWPORT9 kFullView = {
   .X = 0U, .Y = 0U, .Width = kSize, .Height = kSize, .MinZ = 0.0F, .MaxZ = 1.0F};

  const auto Depth = canvas.createDepth();
  canvas.bind(Target.ptr());
  canvas->SetDepthStencilSurface(Depth.ptr());
  canvas->Clear(0U, nullptr, D3DCLEAR_ZBUFFER, 0U, 1.0F, 0U);
  canvas->SetViewport(&kLeftView);
  canvas->Clear(0U, nullptr, D3DCLEAR_ZBUFFER, 0U, kNear, 0U);
  canvas->SetViewport(&kFullView);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  canvas.drawQuad(kEverything, Color::kWhite, kMiddle);
  Image expected(Color::kWhite);
  checker.check(canvas.read(Target.ptr()) == expected.fill(kLeft, Color::kBlack),
                "a clear of half of the depth buffer");

  canvas->SetDepthStencilSurface(nullptr);
  checker.check(canvas->Clear(0U, nullptr, D3DCLEAR_ZBUFFER, 0U, 1.0F, 0U) == D3DERR_INVALIDCALL,
                "depth without a surface");
  canvas.reset();
}

/// @brief A level of a texture as the target, with a depth buffer of the same size
void checkMipTarget(test::Checker& checker, const Canvas& canvas) {
  constexpr RECT kLevel   = {.left = 0, .top = 0, .right = kHalf, .bottom = kHalf};
  constexpr RECT kQuarter = {.left = 0, .top = 0, .right = kHalf / 2, .bottom = kHalf};

  const auto     Texture =
    canvas.createTexture(D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT, D3DFMT_A8R8G8B8, kSize, 2U);
  const auto Level  = levelOf(Texture, 1U);
  const auto Depth  = canvas.createDepth(static_cast<UINT>(kHalf));
  const auto Target = canvas.createTarget();

  canvas->SetRenderTarget(0U, Level.ptr());
  canvas->SetDepthStencilSurface(Depth.ptr());
  canvas->Clear(0U, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, Color::kBlack, 1.0F, 0U);
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  canvas.drawQuad(kQuarter, Color::kRed, kNear);
  canvas.drawQuad(kLevel, Color::kGreen, kMiddle);

  canvas.reset();
  canvas.bind(Target.ptr());
  canvas.showTexture(Texture.ptr());
  canvas->SetSamplerState(0U, D3DSAMP_MIPFILTER, D3DTEXF_POINT);
  canvas->SetSamplerState(0U, D3DSAMP_MAXMIPLEVEL, 1U);
  canvas.drawQuad(kEverything, Color::kWhite);
  Image expected(Color::kGreen);
  checker.check(canvas.read(Target.ptr()) == expected.fill(kLeft, Color::kRed),
                "the depth test on a level of a texture");

  canvas.reset();
}

// Buffers

/// @returns A rectangle of one pixel for an index
auto pixelRect(uint32t index) -> RECT {
  const LONG lX = static_cast<LONG>(index) % kSize;
  const LONG lY = static_cast<LONG>(index) / kSize;
  return {.left = lX, .top = lY, .right = lX + 1, .bottom = lY + 1};
}

/// @returns Another opaque color for each index
auto indexColor(uint32t index) -> D3DCOLOR {
  constexpr uint32t kFactor = 0x9E'3779U;
  constexpr uint32t kMask   = 0xFF'FFFFU;
  return Color::kBlack | ((index * kFactor) & kMask);
}

/// @returns What a target has after one pixel was drawn for each index
auto makeIndexImage(uint32t count) -> Image {
  Image image(Color::kBlack);

  for (uint32t i = 0U; i < count; i++) {
    image.fill(pixelRect(i), indexColor(i));
  }

  return image;
}

constexpr uint32t kPixels = static_cast<uint32t>(kSize) * static_cast<uint32t>(kSize);

/// @brief Draws with data of the application, more than the buffer for it has
void checkUpDraws(test::Checker& checker, const Canvas& canvas) {
  constexpr auto    kIndices16 = dakt::to_array<uint16t>({9U, 10U, 11U, 11U, 10U, 12U});
  constexpr auto    kIndices32 = dakt::to_array<uint32t>({9U, 10U, 11U, 11U, 10U, 12U});
  constexpr uint32t kSkipped   = 9U;
  // Three rounds through the buffer of 1 MiB
  constexpr uint32t kRounds    = 6U;

  const auto        Target     = canvas.createTarget();
  canvas.bind(Target.ptr());

  for (uint32t i = 0U; i < kPixels * kRounds; i++) {
    const uint32t Index = i % kPixels;
    canvas.drawQuad(pixelRect(Index), indexColor(Index));
  }

  checker.check(canvas.read(Target.ptr()) == makeIndexImage(kPixels), "one draw for each pixel");

  // The vertices before the first one are not used
  dakt::vector<WindowVertex> vertices(kSkipped);
  const Quad                 Corners = makeQuad(kInner, Color::kRed);
  vertices.insert(vertices.end(), Corners.begin(), Corners.end());

  for (const bool bLarge : {false, true}) {
    canvas.bind(Target.ptr());
    const HRESULT Result = canvas->DrawIndexedPrimitiveUP(
      D3DPT_TRIANGLELIST,
      kSkipped,
      4U,
      2U,
      bLarge ? static_cast<const void*>(kIndices32.data()) : kIndices16.data(),
      bLarge ? D3DFMT_INDEX32 : D3DFMT_INDEX16,
      vertices.data(),
      sizeof(WindowVertex));
    Image expected(Color::kBlack);
    checker.check(
      Result == D3D_OK && canvas.read(Target.ptr()) == expected.fill(kInner, Color::kRed),
      "indices of the application");
  }

  // Everything in one draw, which needs a buffer of its own
  dakt::vector<WindowVertex> list;
  list.reserve(usize{kPixels} * kIndicesInQuad * 2U);

  for (uint32t i = 0U; i < kPixels * 2U; i++) {
    const Quad Pixel = makeQuad(pixelRect(i % kPixels), indexColor(i % kPixels));

    for (const usize Corner : {0U, 1U, 2U, 2U, 1U, 3U}) {
      list.push_back(Pixel[Corner]);
    }
  }

  canvas.bind(Target.ptr());
  canvas->DrawPrimitiveUP(D3DPT_TRIANGLELIST, kPixels * 4U, list.data(), sizeof(WindowVertex));
  checker.check(canvas.read(Target.ptr()) == makeIndexImage(kPixels), "more than 1 MiB at once");
  checker.check(canvas->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1U, list.data(), 0U)
                  == D3DERR_INVALIDCALL,
                "vertices need a size");

  canvas.reset();
}

/// @brief Writes a dynamic buffer with DISCARD before every draw, as the game does
void checkDiscardedBuffers(test::Checker& checker, const Canvas& canvas) {
  constexpr DWORD   kDynamic = D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY;
  constexpr uint32t kFlush   = 500U;

  const Quad        First    = makeQuad(kEverything, Color::kNone);
  const auto Vertices = canvas.createVertices(dakt::span<const WindowVertex>(First), kDynamic);
  const auto Target   = canvas.createTarget();

  canvas.bind(Target.ptr());
  canvas->SetStreamSource(0U, Vertices.ptr(), 0U, sizeof(WindowVertex));

  for (uint32t i = 0U; i < kPixels; i++) {
    const Quad Pixel = makeQuad(pixelRect(i), indexColor(i));
    Canvas::fill(*Vertices.ptr(), dakt::as_bytes(dakt::span(Pixel)), D3DLOCK_DISCARD);
    canvas->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0U, 2U);

    if (i % kFlush == 0U) {
      canvas->flush();
    }
  }

  checker.check(canvas.read(Target.ptr()) == makeIndexImage(kPixels),
                "every draw has the data that was written before it");
  canvas.reset();
}

/// @brief Buffers in system memory, whose data every draw copies, and managed ones
void checkSystemBuffers(test::Checker& checker, const Canvas& canvas) {
  constexpr auto kIndices   = dakt::to_array<uint16t>({0U, 0U, 0U, 0U, 1U, 2U, 2U, 1U, 3U});
  constexpr UINT kStride    = sizeof(WindowVertex);
  // First vertex of the last rectangle, and more vertices than it has
  constexpr uint8t kLast    = 8U;
  constexpr UINT   kTooMany = 9U;

  struct Kind {
      DWORD   usage;
      D3DPOOL pool;
  };

  dakt::vector<WindowVertex> vertices;

  for (const Quad& part : {makeQuad(kEverything, Color::kRed),
                           makeQuad(kInner, Color::kGreen),
                           makeQuad(kOther, Color::kBlue)}) {
    vertices.insert(vertices.end(), part.begin(), part.end());
  }

  const auto Target = canvas.createTarget();

  for (const Kind& kind : dakt::to_array<Kind>({
        {.usage = D3DUSAGE_DYNAMIC, .pool = D3DPOOL_SYSTEMMEM},
        {              .usage = 0U, .pool = D3DPOOL_SYSTEMMEM},
        {              .usage = 0U,   .pool = D3DPOOL_MANAGED},
  })) {
    const auto Vertices =
      canvas.createVertices(dakt::span<const WindowVertex>(vertices), kind.usage, kind.pool);
    const auto Indices = canvas.createIndices(kIndices, kind.usage, kind.pool);

    canvas.bind(Target.ptr());
    canvas->SetStreamSource(0U, Vertices.ptr(), 0U, kStride);
    canvas->SetIndices(Indices.ptr());
    canvas->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 4, 0U, 4U, 3U, 2U);
    canvas->DrawPrimitive(D3DPT_TRIANGLESTRIP, kLast, 2U);
    // The last rectangle again, with more vertices than there are
    canvas->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, INT{kLast}, 0U, kTooMany, 3U, 2U);

    Image expected(Color::kBlack);
    expected.fill(kInner, Color::kGreen).fill(kOther, Color::kBlue);
    checker.check(canvas.read(Target.ptr()) == expected, "buffers that a draw uploads");

    // Changed while it is bound
    const Quad Changed = makeQuad(kLeft, Color::kWhite);
    Canvas::fill(*Vertices.ptr(), dakt::as_bytes(dakt::span(Changed)), 0U);
    canvas->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0U, 2U);
    checker.check(canvas.read(Target.ptr()) == expected.fill(kLeft, Color::kWhite),
                  "and again after a lock");
    canvas.reset();
  }
}

/// @brief One stream with data for each instance, as the interface of the game
void checkInstances(test::Checker& checker, const Canvas& canvas) {
  constexpr uint32t kInstances   = 4U;
  constexpr auto    kIndices     = dakt::to_array<uint16t>({0U, 1U, 2U, 2U, 1U, 3U});
  constexpr auto    kElements    = dakt::to_array<D3DVERTEXELEMENT9>({
   kShaderElements[0U],
   {.Stream     = 1U,
         .Offset     = 0U,
         .Type       = D3DDECLTYPE_FLOAT4,
         .Method     = 0U,
         .Usage      = D3DDECLUSAGE_TEXCOORD,
         .UsageIndex = 0U},
   D3DDECL_END(),
  });
  // The last one stays: all instances have the same position
  constexpr auto     kColors     = dakt::to_array<Vector>({
   {1.0F, 0.0F, 0.0F, 0.0F},
   {0.0F, 1.0F, 0.0F, 0.0F},
   {0.0F, 0.0F, 1.0F, 0.0F},
   {1.0F, 1.0F, 0.0F, 0.0F},
  });
  constexpr D3DCOLOR kSum        = 0x00FF'FFFFU;

  const auto         Quad4       = makeClipQuad(kInner);
  const auto         Vs          = canvas.createVertexShader(test::draw::makeVertexShader());
  const auto         Ps          = canvas.createPixelShader(test::draw::makeCoordinateShader());
  const auto         Declaration = canvas.createDeclaration(kElements);
  const auto         Indices     = canvas.createIndices(kIndices);
  const auto         Target      = canvas.createTarget();

  for (const DWORD dwUsage : {DWORD{D3DUSAGE_WRITEONLY}, DWORD{D3DUSAGE_DYNAMIC}}) {
    const D3DPOOL Pool = dwUsage == D3DUSAGE_DYNAMIC ? D3DPOOL_SYSTEMMEM : D3DPOOL_DEFAULT;
    // Two rectangles, so that the first vertex is not the first instance
    dakt::vector<ShaderVertex> vertices(4U);
    vertices.insert(vertices.end(), Quad4.begin(), Quad4.end());

    const auto Vertices =
      canvas.createVertices(dakt::span<const ShaderVertex>(vertices), dwUsage, Pool);
    const auto Colors = canvas.createVertices(dakt::span<const Vector>(kColors), dwUsage, Pool);

    canvas.bind(Target.ptr(), Color::kNone);
    canvas->SetVertexDeclaration(Declaration.ptr());
    canvas->SetVertexShader(Vs.ptr());
    canvas->SetPixelShader(Ps.ptr());
    canvas->SetVertexShaderConstantF(0U, kZero.data(), 1U);
    canvas->SetPixelShaderConstantF(0U, kZero.data(), 1U);
    canvas->SetStreamSource(0U, Vertices.ptr(), 0U, sizeof(ShaderVertex));
    canvas->SetStreamSource(1U, Colors.ptr(), 0U, sizeof(Vector));
    canvas->SetStreamSourceFreq(0U, D3DSTREAMSOURCE_INDEXEDDATA | (kInstances - 1U));
    canvas->SetStreamSourceFreq(1U, D3DSTREAMSOURCE_INSTANCEDATA | 1U);
    canvas->SetIndices(Indices.ptr());
    canvas->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    canvas->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
    canvas->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 4, 0U, 4U, 0U, 2U);

    Image expected(Color::kNone);
    checker.check(canvas.read(Target.ptr()) == expected.fill(kInner, kSum),
                  "each of three instances adds its color");
    canvas.reset();
  }
}

/// @brief Depth bias, clip planes, fill mode and culling
void checkRasterizer(test::Checker& checker, const Canvas& canvas) {
  constexpr float kBias  = -0.001F;

  const auto      Target = canvas.createTarget();
  const auto      Depth  = canvas.createDepth();
  constexpr DWORD kAll   = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER;

  canvas->SetRenderTarget(0U, Target.ptr());
  canvas->SetDepthStencilSurface(Depth.ptr());
  canvas->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  canvas->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESS);

  for (const float fBias : {0.0F, kBias}) {
    canvas->Clear(0U, nullptr, kAll, Color::kBlack, 1.0F, 0U);
    canvas->SetRenderState(D3DRS_DEPTHBIAS, fromFloat(0.0F));
    canvas.drawQuad(kInner, Color::kRed, kMiddle);
    canvas->SetRenderState(D3DRS_DEPTHBIAS, fromFloat(fBias));
    canvas.drawQuad(kInner, Color::kGreen, kMiddle);
    Image expected(Color::kBlack);
    checker.check(canvas.read(Target.ptr())
                    == expected.fill(kInner, fBias != 0.0F ? Color::kGreen : Color::kRed),
                  "a depth bias moves a surface in front of an equal one");
  }

  // The vertices of the rectangle are in clockwise order
  for (const D3DCULL Cull : {D3DCULL_NONE, D3DCULL_CW, D3DCULL_CCW}) {
    canvas->Clear(0U, nullptr, kAll, Color::kBlack, 1.0F, 0U);
    canvas->SetRenderState(D3DRS_CULLMODE, Cull);
    canvas.drawQuad(kInner, Color::kWhite);
    Image expected(Color::kBlack);
    checker.check(canvas.read(Target.ptr())
                    == expected.fill(kInner, Cull == D3DCULL_CW ? Color::kBlack : Color::kWhite),
                  "culling");
  }

  // In clip space with a shader: only what is left of the middle
  constexpr Vector kPlane  = {-1.0F, 0.0F, 0.0F, 0.0F};
  const auto       Vs      = canvas.createVertexShader(test::draw::makeVertexShader());
  const auto       Ps      = canvas.createPixelShader(test::draw::makeConstantShader());
  const auto       Layout  = canvas.createDeclaration(kShaderElements);
  constexpr Vector kWhite  = {1.0F, 1.0F, 1.0F, 1.0F};
  const auto       Corners = makeClipQuad(kEverything);
  canvas.reset();
  canvas.bind(Target.ptr());
  canvas->SetVertexDeclaration(Layout.ptr());
  canvas->SetVertexShader(Vs.ptr());
  canvas->SetPixelShader(Ps.ptr());
  canvas->SetVertexShaderConstantF(0U, kZero.data(), 1U);
  canvas->SetPixelShaderConstantF(0U, kWhite.data(), 1U);
  canvas->SetClipPlane(0U, kPlane.data());
  canvas->SetRenderState(D3DRS_CLIPPLANEENABLE, 1U);
  canvas->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2U, Corners.data(), sizeof(ShaderVertex));
  const Image Result = canvas.read(Target.ptr());
  checker.check(
    Result.at(kHalf - 2, 0) == Color::kWhite && Result.at(kHalf + 2, 0) == Color::kBlack,
    "a clip plane");

  canvas.reset();
}

/// @brief A part of the test
struct Scene {
    dakt::string_view name;
    void              (*check)(test::Checker&, const Canvas&);
    bool              usesTextures = false;
};

constexpr auto kScenes = dakt::to_array<Scene>({
 {.name = "shaders", .check = &checkShaders},
 {.name = "alpha test", .check = &checkAlphaTest},
 {.name = "depth and stencil", .check = &checkDepthStencil},
 {.name = "blending", .check = &checkBlending},
 {.name = "multisampling", .check = &checkMultisampling},
 {.name = "clears", .check = &checkClears},
 {.name = "data of the application", .check = &checkUpDraws},
 {.name = "discarded buffers", .check = &checkDiscardedBuffers},
 {.name = "buffers in system memory", .check = &checkSystemBuffers},
 {.name = "instances", .check = &checkInstances},
 {.name = "rasterizer", .check = &checkRasterizer},
 {.name = "transformed vertices", .check = &checkTransformedVertices, .usesTextures = true},
 {.name = "fixed function", .check = &checkFixedFunction, .usesTextures = true},
 {.name = "texture stages", .check = &checkTextureStages, .usesTextures = true},
 {.name = "sampling", .check = &checkSampling, .usesTextures = true},
 {.name = "lazy textures", .check = &checkLazyTextures, .usesTextures = true},
 {.name = "depth comparison", .check = &checkDepthComparison, .usesTextures = true},
 {.name = "feedback loop", .check = &checkFeedbackLoop, .usesTextures = true},
 {.name = "mip level as a target", .check = &checkMipTarget, .usesTextures = true},
});

/// @brief Runs a part of the scenes on a device
/// @param isIncluded Takes a scene
template <typename Predicate>
void checkScenes(test::Checker& checker, RealDevice& real, const Predicate& isIncluded) {
  const DeviceSetup Setup(real.device());
  const Canvas      Target(Setup);

  for (const Scene& scene : kScenes) {
    if (isIncluded(scene)) {
      scene.check(checker, Target);
      real.checkMessages(scene.name);
    }
  }

  Setup->flush();
}

void run(test::Checker& checker) {
  const auto IsLegacy = [](const RealDevice& real) -> bool {
    return test::real::modelOf(*real.device()) == test::real::Model::kLegacy;
  };

  test::real::forEachModel(checker, [&](RealDevice& real) -> void {
    const bool bOnlyPlain = IsLegacy(real) && real.isValidated();
    checkScenes(checker, real, [bOnlyPlain](const Scene& scene) -> bool {
      return !bOnlyPlain || !scene.usesTextures;
    });
  });

  // Every Direct3D 9 shader with a 2D sampler can compare depth, and the one of the fixed function
  // has a 2D, a cube and a volume texture in each slot. Specialization constants select one of
  // them. With descriptor sets the layer checks the bound view against all of them, and reports
  // those that the shader never uses (VUID 06479 and 07752). So these scenes are validated on the
  // other two models, and only their pixels are checked here.
  RealDevice real(checker, {.model = test::real::Model::kLegacy, .validate = false});

  if (IsLegacy(real)) {
    dakt::cout << "  legacy: scenes with textures, not validated\n";
    checkScenes(checker, real, [](const Scene& scene) -> bool { return scene.usesTextures; });
  }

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
