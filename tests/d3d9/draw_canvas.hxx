/// @file draw_canvas.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws into render targets with the Direct3D 9 device, and compares every pixel
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_D3D9_DRAW_CANVAS_HXX
#define SWVK_TESTS_D3D9_DRAW_CANVAS_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <span>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/include.hxx>
#include <d3d9/state.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::draw {

/// Width and height of the render targets
inline constexpr LONG kSize       = 64;
inline constexpr LONG kHalf       = kSize / 2;
inline constexpr RECT kEverything = {.left = 0, .top = 0, .right = kSize, .bottom = kSize};

/// @brief Colors as the format A8R8G8B8 has them
struct Color {
    static constexpr D3DCOLOR kNone  = 0U;
    static constexpr D3DCOLOR kBlack = 0xFF00'0000U;
    static constexpr D3DCOLOR kWhite = 0xFFFF'FFFFU;
    static constexpr D3DCOLOR kRed   = 0xFFFF'0000U;
    static constexpr D3DCOLOR kGreen = 0xFF00'FF00U;
    static constexpr D3DCOLOR kBlue  = 0xFF00'00FFU;
};

/// @brief A vertex that is in window coordinates already, as in the full-screen passes of the game
struct WindowVertex {
    static constexpr DWORD kFvf  = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;

    float                  x     = 0.0F;
    float                  y     = 0.0F;
    float                  z     = 0.0F;
    float                  rhw   = 1.0F;
    D3DCOLOR               color = Color::kWhite;
    float                  u     = 0.0F;
    float                  v     = 0.0F;
};

using Quad = dakt::array<WindowVertex, 4>;

/// @returns A triangle strip that covers exactly the pixels of a rectangle
/// @param rect The rectangle. Pixel centers are at whole numbers in Direct3D 9.
/// @param z Depth of all vertices
/// @param color Color of all vertices
/// @param extent Size of the area that the texture coordinates 0 to 1 cover, in pixels
inline auto makeQuad(const RECT& rect, D3DCOLOR color, float z = 0.0F, float extent = float{kSize})
  -> Quad {
  constexpr float kCenter = 0.5F;
  const auto      Make    = [&](LONG x, LONG y) -> WindowVertex {
    return {
     .x     = static_cast<float>(x) - kCenter,
     .y     = static_cast<float>(y) - kCenter,
     .z     = z,
     .rhw   = 1.0F,
     .color = color,
     .u     = static_cast<float>(x) / extent,
     .v     = static_cast<float>(y) / extent,
    };
  };

  return {Make(rect.left, rect.top),
          Make(rect.right, rect.top),
          Make(rect.left, rect.bottom),
          Make(rect.right, rect.bottom)};
}

/// @brief The expected or the real pixels of a render target
class Image {

  public:
    explicit Image(D3DCOLOR color)
        : m_pixels(static_cast<usize>(kSize) * kSize, color) {}

    [[nodiscard]] auto at(LONG x, LONG y) -> D3DCOLOR& { return m_pixels[indexOf(x, y)]; }

    [[nodiscard]] auto at(LONG x, LONG y) const -> D3DCOLOR { return m_pixels[indexOf(x, y)]; }

    /// @returns The pixels of a row
    [[nodiscard]] auto row(LONG y) -> dakt::span<D3DCOLOR> {
      return dakt::span(m_pixels).subspan(indexOf(0, y), kSize);
    }

    /// @brief Fills the part of a rectangle that is inside of the image
    auto fill(const RECT& rect, D3DCOLOR color) -> Image& {
      for (LONG y = dakt::max(rect.top, LONG{0}); y < dakt::min(rect.bottom, kSize); y++) {
        for (LONG x = dakt::max(rect.left, LONG{0}); x < dakt::min(rect.right, kSize); x++) {
          at(x, y) = color;
        }
      }

      return *this;
    }

    [[nodiscard]] auto operator==(const Image&) const -> bool = default;

    /// @returns Whether no channel of any pixel differs by more than a limit
    [[nodiscard]] auto isClose(const Image& other, int limit) const -> bool {
      return dakt::ranges::equal(m_pixels, other.m_pixels, [limit](D3DCOLOR a, D3DCOLOR b) -> bool {
        using Channels = dakt::array<uint8t, 4>;
        return dakt::ranges::equal(dakt::bit_cast<Channels>(a),
                                   dakt::bit_cast<Channels>(b),
                                   [limit](uint8t c, uint8t d) -> bool {
                                     return dakt::max(c, d) - dakt::min(c, d) <= limit;
                                   });
      });
    }

  private:
    dakt::vector<D3DCOLOR>    m_pixels;

    [[nodiscard]] static auto indexOf(LONG x, LONG y) noexcept -> usize {
      return (static_cast<usize>(y) * static_cast<usize>(kSize)) + static_cast<usize>(x);
    }
};

/// @returns Bytecode as the interface takes it
inline auto functionOf(const dxbc_spv::sm3::test::Bytecode& code) -> const DWORD* {
  return static_cast<const DWORD*>(static_cast<const void*>(code.reader().getData().data()));
}

/// @brief The device with the state after a reset, and what every test needs
class Canvas {

  public:
    /// @param setup The device, which has to outlive this object
    explicit Canvas(const DeviceSetup& setup)
        : m_setup(&setup) {
      reset();
    }

    [[nodiscard]] auto operator->() const noexcept -> D3D9DeviceEx* { return m_setup->device(); }

    [[nodiscard]] auto device() const noexcept -> D3D9DeviceEx* { return m_setup->device(); }

    /// @brief Unbinds everything, and sets all states to their values after a reset
    void reset() const {
      constexpr uint32t kFirstState  = 7U;
      constexpr uint32t kLastState   = 209U;
      constexpr float   kPointLimit  = 64.0F;

      D3D9DeviceEx&     device       = *m_setup->device();
      D3D9RenderStates  renderStates = {};
      setDefaultRenderStates(renderStates, false, kPointLimit);

      for (uint32t i = kFirstState; i <= kLastState; i++) {
        device.SetRenderState(dakt::bit_cast<D3DRENDERSTATETYPE>(i), renderStates[i]);
      }

      dakt::array<D3D9TextureStageState, caps::kTextureStageCount> stages = {};
      setDefaultTextureStages(stages);

      for (uint32t stage = 0U; stage < stages.size(); stage++) {
        for (uint32t i = 0U; i < kD3D9TextureStageStateCount; i++) {
          device.SetTextureStageState(
            stage, dakt::bit_cast<D3DTEXTURESTAGESTATETYPE>(i + 1U), stages[stage][i]);
        }
      }

      dakt::array<D3D9SamplerState, kD3D9SamplerCount> samplers = {};
      setDefaultSamplerStates(samplers);

      for (uint32t sampler = 0U; sampler < caps::kMaxTexturesPs; sampler++) {
        device.SetTexture(sampler, nullptr);

        for (uint32t i = 1U; i < kD3D9SamplerStateCount; i++) {
          device.SetSamplerState(
            sampler, dakt::bit_cast<D3DSAMPLERSTATETYPE>(i), samplers[sampler][i]);
        }
      }

      for (uint32t i = 0U; i < caps::kMaxStreams; i++) {
        device.SetStreamSource(i, nullptr, 0U, 0U);
        device.SetStreamSourceFreq(i, 1U);
      }

      for (uint32t i = 1U; i < caps::kMaxSimultaneousRenderTargets; i++) {
        device.SetRenderTarget(i, nullptr);
      }

      device.SetDepthStencilSurface(nullptr);
      device.SetVertexShader(nullptr);
      device.SetPixelShader(nullptr);
      device.SetIndices(nullptr);
      device.SetFVF(WindowVertex::kFvf);
      // The texture of the first stage would turn it off
      device.SetTextureStageState(0U, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
      device.SetTextureStageState(0U, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    }

    /// @brief Makes the fixed function draw the first texture without its neighbors
    void showTexture(IDirect3DBaseTexture9* texture) const {
      D3D9DeviceEx& device = *m_setup->device();
      device.SetTexture(0U, texture);
      device.SetTextureStageState(0U, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
      device.SetTextureStageState(0U, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    }

    [[nodiscard]] auto createTarget(D3DMULTISAMPLE_TYPE samples = D3DMULTISAMPLE_NONE,
                                    D3DFORMAT           format  = D3DFMT_A8R8G8B8) const
      -> Com<IDirect3DSurface9> {
      Com<IDirect3DSurface9> surface;
      m_setup->device()->CreateRenderTarget(
        kSize, kSize, format, samples, 0U, FALSE, &surface, nullptr);
      return surface;
    }

    [[nodiscard]] auto createDepth(UINT                size    = kSize,
                                   D3DMULTISAMPLE_TYPE samples = D3DMULTISAMPLE_NONE) const
      -> Com<IDirect3DSurface9> {
      Com<IDirect3DSurface9> surface;
      m_setup->device()->CreateDepthStencilSurface(
        size, size, D3DFMT_D24S8, samples, 0U, FALSE, &surface, nullptr);
      return surface;
    }

    [[nodiscard]] auto createTexture(DWORD     usage,
                                     D3DPOOL   pool   = D3DPOOL_DEFAULT,
                                     D3DFORMAT format = D3DFMT_A8R8G8B8,
                                     UINT      size   = kSize,
                                     UINT      levels = 1U) const -> Com<IDirect3DTexture9> {
      Com<IDirect3DTexture9> texture;
      m_setup->device()->CreateTexture(size, size, levels, usage, format, pool, &texture, nullptr);
      return texture;
    }

    /// @brief Copies an image to the first level of a texture that can be locked
    static void write(IDirect3DTexture9& texture, Image& image) {
      D3DLOCKED_RECT locked = {};

      if (texture.LockRect(0U, &locked, nullptr, 0U) == D3D_OK) {
        for (LONG y = 0; y < kSize; y++) {
          dakt::memcpy(
            dakt::next(static_cast<dakt::byte*>(locked.pBits), ptrdifft{y} * locked.Pitch),
            image.row(y).data(),
            image.row(y).size_bytes());
        }

        texture.UnlockRect(0U);
      }
    }

    /// @returns The pixels of a render target of the same size, which may be multisampled
    [[nodiscard]] auto read(IDirect3DSurface9* target, D3DFORMAT format = D3DFMT_A8R8G8B8) const
      -> Image {
      D3D9DeviceEx&          device = *m_setup->device();

      Image                  result(Color::kNone);

      Com<IDirect3DSurface9> resolved;
      Com<IDirect3DSurface9> memory;
      device.CreateRenderTarget(
        kSize, kSize, format, D3DMULTISAMPLE_NONE, 0U, FALSE, &resolved, nullptr);
      device.StretchRect(target, nullptr, resolved.ptr(), nullptr, D3DTEXF_NONE);
      device.CreateOffscreenPlainSurface(kSize, kSize, format, D3DPOOL_SYSTEMMEM, &memory, nullptr);

      D3DLOCKED_RECT locked = {};

      if (device.GetRenderTargetData(resolved.ptr(), memory.ptr())
          == D3D_OK
          && memory->LockRect(&locked, nullptr, D3DLOCK_READONLY)
          == D3D_OK) {
        for (LONG y = 0; y < kSize; y++) {
          dakt::memcpy(
            result.row(y).data(),
            dakt::next(static_cast<const dakt::byte*>(locked.pBits), ptrdifft{y} * locked.Pitch),
            result.row(y).size_bytes());
        }

        memory->UnlockRect();
      }

      return result;
    }

    /// @brief Draws a rectangle of transformed vertices with the current state
    void
    drawQuad(const RECT& rect, D3DCOLOR color, float z = 0.0F, float extent = float{kSize}) const {
      (void)tryDrawQuad(rect, color, z, extent);
    }

    /// @copybrief drawQuad
    /// @returns The result of the draw
    [[nodiscard]] auto
    tryDrawQuad(const RECT& rect, D3DCOLOR color, float z = 0.0F, float extent = float{kSize}) const
      -> HRESULT {
      const Quad Vertices = makeQuad(rect, color, z, extent);
      return m_setup->device()->DrawPrimitiveUP(
        D3DPT_TRIANGLESTRIP, 2U, Vertices.data(), sizeof(WindowVertex));
    }

    /// @brief Binds a target without a depth buffer, and clears it
    void bind(IDirect3DSurface9* target, D3DCOLOR color = Color::kBlack) const {
      D3D9DeviceEx& device = *m_setup->device();
      device.SetRenderTarget(0U, target);
      device.Clear(0U, nullptr, D3DCLEAR_TARGET, color, 1.0F, 0U);
    }

    [[nodiscard]] auto createVertexShader(const dxbc_spv::sm3::test::Bytecode& code) const
      -> Com<IDirect3DVertexShader9> {
      Com<IDirect3DVertexShader9> shader;
      m_setup->device()->CreateVertexShader(functionOf(code), &shader);
      return shader;
    }

    [[nodiscard]] auto createPixelShader(const dxbc_spv::sm3::test::Bytecode& code) const
      -> Com<IDirect3DPixelShader9> {
      Com<IDirect3DPixelShader9> shader;
      m_setup->device()->CreatePixelShader(functionOf(code), &shader);
      return shader;
    }

    [[nodiscard]] auto createDeclaration(dakt::span<const D3DVERTEXELEMENT9> elements) const
      -> Com<IDirect3DVertexDeclaration9> {
      Com<IDirect3DVertexDeclaration9> declaration;
      m_setup->device()->CreateVertexDeclaration(elements.data(), &declaration);
      return declaration;
    }

    /// @brief Creates a vertex buffer with contents
    template <typename T>
    [[nodiscard]] auto createVertices(dakt::span<const T> vertices,
                                      DWORD               usage = D3DUSAGE_WRITEONLY,
                                      D3DPOOL             pool  = D3DPOOL_DEFAULT) const
      -> Com<IDirect3DVertexBuffer9> {
      Com<IDirect3DVertexBuffer9> buffer;
      m_setup->device()->CreateVertexBuffer(
        static_cast<UINT>(vertices.size_bytes()), usage, 0U, pool, &buffer, nullptr);
      fill(*buffer.ptr(), dakt::as_bytes(vertices), 0U);
      return buffer;
    }

    /// @brief Creates a buffer with indices of 16 bits
    [[nodiscard]] auto createIndices(dakt::span<const uint16t> indices,
                                     DWORD                     usage = D3DUSAGE_WRITEONLY,
                                     D3DPOOL                   pool  = D3DPOOL_DEFAULT) const
      -> Com<IDirect3DIndexBuffer9> {
      Com<IDirect3DIndexBuffer9> buffer;
      m_setup->device()->CreateIndexBuffer(
        static_cast<UINT>(indices.size_bytes()), usage, D3DFMT_INDEX16, pool, &buffer, nullptr);
      fill(*buffer.ptr(), dakt::as_bytes(indices), 0U);
      return buffer;
    }

    /// @brief Writes to a vertex or index buffer from its start
    template <typename Buffer>
    static void fill(Buffer& buffer, dakt::span<const dakt::byte> data, DWORD flags) {
      void* pData = nullptr;

      if (buffer.Lock(0U, 0U, &pData, flags) == D3D_OK) {
        dakt::memcpy(pData, data.data(), data.size());
        buffer.Unlock();
      }
    }

  private:
    const DeviceSetup* m_setup;
};

// Shaders. The names say what the result is.

inline constexpr uint32t kModel3 = 3U;

/// @returns A vertex shader that copies the position and the first texture coordinates, and adds
///          c0 to the position
inline auto makeVertexShader() -> dxbc_spv::sm3::test::Bytecode {
  using namespace dxbc_spv::sm3;
  using namespace dxbc_spv::sm3::test;

  Bytecode code(ShaderType::kVertex, kModel3, 0U);
  code
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kTexCoord, 0U), makeDst(RegisterType::kInput, 1U)})
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kOutput, 0U)})
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kTexCoord, 0U), makeDst(RegisterType::kOutput, 1U)})
    .add(OpCode::kAdd,
         {makeDst(RegisterType::kOutput, 0U),
          makeSrc(RegisterType::kInput, 0U),
          makeSrc(RegisterType::kConst, 0U)})
    .add(OpCode::kMov, {makeDst(RegisterType::kOutput, 1U), makeSrc(RegisterType::kInput, 1U)});
  return code.end();
}

/// @returns A pixel shader with the color c0
inline auto makeConstantShader() -> dxbc_spv::sm3::test::Bytecode {
  using namespace dxbc_spv::sm3;
  using namespace dxbc_spv::sm3::test;

  Bytecode code(ShaderType::kPixel, kModel3, 0U);
  code.add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), makeSrc(RegisterType::kConst, 0U)});
  return code.end();
}

/// @returns A pixel shader with the texture coordinates plus c0 as the color
inline auto makeCoordinateShader() -> dxbc_spv::sm3::test::Bytecode {
  using namespace dxbc_spv::sm3;
  using namespace dxbc_spv::sm3::test;

  Bytecode code(ShaderType::kPixel, kModel3, 0U);
  code
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kTexCoord, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kAdd,
         {makeDst(RegisterType::kColorOut, 0U),
          makeSrc(RegisterType::kInput, 0U),
          makeSrc(RegisterType::kConst, 0U)});
  return code.end();
}

/// @returns A pixel shader with the texture s0 plus c0 as the color. The z coordinate for the
///          texture, which is what depth is compared with, is c1.
/// @param isExplicit Whether the level of detail is c1.w, with @c texldl
inline auto makeTextureShader(bool isExplicit = false) -> dxbc_spv::sm3::test::Bytecode {
  using namespace dxbc_spv::sm3;
  using namespace dxbc_spv::sm3::test;

  constexpr WriteMask kXy = ComponentBit::kX | ComponentBit::kY;
  constexpr WriteMask kZw = ComponentBit::kZ | ComponentBit::kW;

  Bytecode            code(ShaderType::kPixel, kModel3, 0U);
  code
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kTexCoord, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kDcl,
         {makeTextureType(TextureType::kTexture2D), makeDst(RegisterType::kSampler, 0U)})
    .add(OpCode::kMov, {makeDst(RegisterType::kTemp, 0U, kXy), makeSrc(RegisterType::kInput, 0U)})
    .add(OpCode::kMov, {makeDst(RegisterType::kTemp, 0U, kZw), makeSrc(RegisterType::kConst, 1U)})
    .add(isExplicit ? OpCode::kTexLdl : OpCode::kTexLd,
         {makeDst(RegisterType::kTemp, 1U),
          makeSrc(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kSampler, 0U)})
    .add(OpCode::kAdd,
         {makeDst(RegisterType::kColorOut, 0U),
          makeSrc(RegisterType::kTemp, 1U),
          makeSrc(RegisterType::kConst, 0U)});
  return code.end();
}

} // namespace test::draw

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_D3D9_DRAW_CANVAS_HXX
