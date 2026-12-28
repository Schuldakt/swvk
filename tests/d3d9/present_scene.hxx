/// @file present_scene.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Fills, presents, resets and reads back buffers through the interface of a device
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_D3D9_PRESENT_SCENE_HXX
#define SWVK_TESTS_D3D9_PRESENT_SCENE_HXX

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
#include <d3d9/include.hxx>
#include <support/check.hxx>
#include <support/hidden_window.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Only uses the interfaces of Direct3D 9, so that it works with a device from the DLL as well.
namespace test::present9 {

/// @returns A structure of Direct3D 9 with every byte zero, also if 0 is no value of an enumeration
/// in
///          it
template <typename T> [[nodiscard]] auto zeroed() noexcept -> T {
  return dakt::bit_cast<T>(dakt::array<dakt::byte, sizeof(T)>{});
}

/// The back buffer of the game
inline constexpr VkExtent2D kGameExtent = {.width = 3'440U, .height = 1'440U};

/// @returns The parameters that the game creates its device with
[[nodiscard]] inline auto
gameParameters(HWND                window,
               VkExtent2D          extent  = kGameExtent,
               D3DMULTISAMPLE_TYPE samples = D3DMULTISAMPLE_4_SAMPLES) noexcept
  -> D3DPRESENT_PARAMETERS {
  return {
   .BackBufferWidth            = extent.width,
   .BackBufferHeight           = extent.height,
   .BackBufferFormat           = D3DFMT_A8R8G8B8,
   .BackBufferCount            = 1U,
   .MultiSampleType            = samples,
   .MultiSampleQuality         = 0U,
   .SwapEffect                 = D3DSWAPEFFECT_DISCARD,
   .hDeviceWindow              = window,
   .Windowed                   = TRUE,
   .EnableAutoDepthStencil     = TRUE,
   .AutoDepthStencilFormat     = D3DFMT_D24S8,
   .Flags                      = 0U,
   .FullScreen_RefreshRateInHz = 0U,
   .PresentationInterval       = D3DPRESENT_INTERVAL_IMMEDIATE,
  };
}

/// @brief A surface in system memory, read as one number for each pixel
class Image {

  public:
    Image(IDirect3DDevice9& device, VkExtent2D extent, D3DFORMAT format = D3DFMT_A8R8G8B8)
        : m_extent(extent) {
      device.CreateOffscreenPlainSurface(
        extent.width, extent.height, format, D3DPOOL_SYSTEMMEM, &m_surface, nullptr);
    }

    [[nodiscard]] auto surface() const noexcept -> IDirect3DSurface9* { return m_surface.ptr(); }

    [[nodiscard]] auto extent() const noexcept -> VkExtent2D { return m_extent; }

    /// @brief Waits for the GPU and gets all pixels, without gaps between the rows
    [[nodiscard]] auto read() const -> dakt::vector<D3DCOLOR> {
      dakt::vector<D3DCOLOR> pixels(usize{m_extent.width} * m_extent.height);
      D3DLOCKED_RECT         locked = {};

      if (FAILED(m_surface->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
        return {};
      }

      const dakt::span<const char> Bytes(static_cast<const char*>(locked.pBits),
                                         static_cast<usize>(locked.Pitch) * m_extent.height);

      for (uint32t y = 0U; y < m_extent.height; y++) {
        const usize Row = usize{y} * m_extent.width;
        dakt::memcpy(&pixels[Row],
                     Bytes.subspan(usize{y} * static_cast<usize>(locked.Pitch)).data(),
                     m_extent.width * sizeof(D3DCOLOR));
      }

      m_surface->UnlockRect();
      return pixels;
    }

  private:
    VkExtent2D             m_extent;
    Com<IDirect3DSurface9> m_surface;
};

/// @brief A transformed vertex, as the game uses for its full-screen passes
struct Vertex {
    static constexpr DWORD kFormat = D3DFVF_XYZRHW | D3DFVF_DIFFUSE;

    float                  x       = 0.0F;
    float                  y       = 0.0F;
    float                  z       = 0.0F;
    float                  rhw     = 1.0F;
    D3DCOLOR               color   = 0U;
};

/// @brief Tiles whose colors depend on a number, so that every frame looks different
class Pattern {

  public:
    Pattern(VkExtent2D extent, uint32t seed) noexcept
        : m_extent(extent)
        , m_seed(seed) {}

    /// @brief Draws the pattern without drawing
    void fill(IDirect3DDevice9& device, IDirect3DSurface9* surface) const {
      for (uint32t y = 0U; y < kRows; y++) {
        for (uint32t x = 0U; x < kColumns; x++) {
          const RECT Tile = {
           .left   = static_cast<LONG>(edge(x, kColumns, m_extent.width)),
           .top    = static_cast<LONG>(edge(y, kRows, m_extent.height)),
           .right  = static_cast<LONG>(edge(x + 1U, kColumns, m_extent.width)),
           .bottom = static_cast<LONG>(edge(y + 1U, kRows, m_extent.height)),
          };

          device.ColorFill(surface, &Tile, color(x, y));
        }
      }
    }

    /// @brief Draws the pattern with triangles, in front of others that must not be seen
    void draw(IDirect3DDevice9& device) const {
      constexpr float kNear   = 0.25F;
      constexpr float kFar    = 0.75F;
      constexpr float kHalf   = 0.5F;
      constexpr DWORD kStages = D3DTA_DIFFUSE;

      device.SetTextureStageState(0U, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
      device.SetTextureStageState(0U, D3DTSS_COLORARG1, kStages);
      device.SetTextureStageState(0U, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      device.SetTextureStageState(0U, D3DTSS_ALPHAARG1, kStages);
      device.SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      device.SetFVF(Vertex::kFormat);
      device.Clear(
        0U, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0U, 1.0F, 0U);

      for (const float fDepth : {kNear, kFar}) {
        for (uint32t y = 0U; y < kRows; y++) {
          for (uint32t x = 0U; x < kColumns; x++) {
            // Pixel centers are at whole numbers
            const auto Edge = [](uint32t index, uint32t count, uint32t size) -> float {
              return static_cast<float>(edge(index, count, size)) - kHalf;
            };
            const float    fLeft    = Edge(x, kColumns, m_extent.width);
            const float    fTop     = Edge(y, kRows, m_extent.height);
            const float    fRight   = Edge(x + 1U, kColumns, m_extent.width);
            const float    fBottom  = Edge(y + 1U, kRows, m_extent.height);
            const D3DCOLOR Color    = fDepth == kNear ? color(x, y) : ~color(x, y);

            const auto     Vertices = dakt::to_array<Vertex>({
             { .x = fLeft,    .y = fTop, .z = fDepth, .color = Color},
             {.x = fRight,    .y = fTop, .z = fDepth, .color = Color},
             { .x = fLeft, .y = fBottom, .z = fDepth, .color = Color},
             {.x = fRight, .y = fBottom, .z = fDepth, .color = Color},
            });
            device.DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2U, Vertices.data(), sizeof(Vertex));
          }
        }
      }
    }

    /// @returns All pixels of the pattern
    [[nodiscard]] auto pixels() const -> dakt::vector<D3DCOLOR> {
      dakt::vector<D3DCOLOR> result;
      result.reserve(usize{m_extent.width} * m_extent.height);

      for (uint32t y = 0U; y < kRows; y++) {
        dakt::vector<D3DCOLOR> row;

        for (uint32t x = 0U; x < kColumns; x++) {
          row.resize(edge(x + 1U, kColumns, m_extent.width), color(x, y));
        }

        for (uint32t i = edge(y, kRows, m_extent.height); i < edge(y + 1U, kRows, m_extent.height);
             i++) {
          result.insert(result.end(), row.begin(), row.end());
        }
      }

      return result;
    }

  private:
    static constexpr uint32t  kColumns = 4U;
    static constexpr uint32t  kRows    = 3U;

    VkExtent2D                m_extent;
    uint32t                   m_seed;

    [[nodiscard]] static auto edge(uint32t index, uint32t count, uint32t size) noexcept -> uint32t {
      return index * size / count;
    }

    [[nodiscard]] auto color(uint32t x, uint32t y) const noexcept -> D3DCOLOR {
      constexpr uint32t kFactor = 0x9E37'79B1U;
      constexpr uint32t kTiles  = kColumns * kRows;
      return ((m_seed * kTiles) + (y * kColumns) + x + 1U) * kFactor;
    }
};

/// @brief Goes through frames and resets of a device
class Scene {

  public:
    Scene(Checker& checker, IDirect3DDevice9& device, const HiddenWindow& window)
        : m_checker(&checker)
        , m_device(&device)
        , m_window(&window) {}

    /// @returns A back buffer of the device
    [[nodiscard]] auto backBuffer(UINT index = 0U) const -> Com<IDirect3DSurface9> {
      Com<IDirect3DSurface9> surface;
      m_checker->check(m_device->GetBackBuffer(0U, index, D3DBACKBUFFER_TYPE_MONO, &surface)
                         == D3D_OK
                         && surface
                         != nullptr,
                       "back buffer");
      return surface;
    }

    /// @brief Checks what a new device or a reset leaves behind
    void checkTargets(const D3DPRESENT_PARAMETERS& parameters) const {
      const Com<IDirect3DSurface9> Back = backBuffer();
      Com<IDirect3DSurface9>       target;
      Com<IDirect3DSurface9>       depth;
      auto                         desc     = zeroed<D3DSURFACE_DESC>();
      D3DVIEWPORT9                 viewport = {};
      RECT                         scissor  = {};

      m_checker->check(m_device->GetRenderTarget(0U, &target) == D3D_OK && target == Back,
                       "the back buffer is the render target");
      m_checker->check(Back->GetDesc(&desc)
                         == D3D_OK
                         && desc.Width
                         == parameters.BackBufferWidth
                         && desc.Height
                         == parameters.BackBufferHeight
                         && desc.Format
                         == parameters.BackBufferFormat
                         && desc.MultiSampleType
                         == parameters.MultiSampleType,
                       "properties of the back buffer");
      m_checker->check(m_device->GetDepthStencilSurface(&depth)
                         == D3D_OK
                         && depth->GetDesc(&desc)
                         == D3D_OK
                         && desc.Width
                         == parameters.BackBufferWidth
                         && desc.Height
                         == parameters.BackBufferHeight
                         && desc.Format
                         == parameters.AutoDepthStencilFormat
                         && desc.MultiSampleType
                         == parameters.MultiSampleType,
                       "properties of the depth buffer");

      m_device->GetViewport(&viewport);
      m_device->GetScissorRect(&scissor);
      m_checker->check(viewport.Width
                         == parameters.BackBufferWidth
                         && viewport.Height
                         == parameters.BackBufferHeight
                         && dakt::cmp_equal(scissor.right, parameters.BackBufferWidth)
                         && dakt::cmp_equal(scissor.bottom, parameters.BackBufferHeight),
                       "viewport and scissor rectangle");
      m_checker->check(m_device->TestCooperativeLevel() == D3D_OK, "the device can be used");
    }

    /// @brief Checks that new back buffers are black
    void checkBlack(VkExtent2D extent) const {
      const Image Front(*m_device, extent);
      m_checker->check(m_device->GetFrontBufferData(0U, Front.surface()) == D3D_OK, "front buffer");

      const dakt::vector<D3DCOLOR> Pixels = Front.read();
      m_checker->check(
        !Pixels.empty()
          && dakt::ranges::all_of(Pixels, [](D3DCOLOR color) -> bool { return color == 0U; }),
        "new back buffers are black");
    }

    /// @brief Presents frames that all look different, and compares some of them
    /// @param extent Size of the back buffer
    /// @param count Number of frames
    /// @param interval Every how many frames the contents are compared
    void run(VkExtent2D extent, uint32t count, uint32t interval) {
      const Image Front(*m_device, extent);
      const Image Copy(*m_device, extent);
      uint32t     presented = 0U;

      for (uint32t i = 1U; i <= count; i++) {
        HiddenWindow::processMessages();

        m_seed += 1U;
        const Pattern                Frame(extent, m_seed);
        const Com<IDirect3DSurface9> Back = backBuffer();

        m_device->BeginScene();

        if (i % 4U < 2U) {
          Frame.draw(*m_device);
        } else {
          Frame.fill(*m_device, Back.ptr());
        }

        m_device->EndScene();

        const bool bCompare = i % interval == 0U;

        if (bCompare) {
          m_checker->check(readTarget(*Back.ptr(), Copy) == Frame.pixels(), "back buffer contents");
        }

        presented += m_device->Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK ? 1U : 0U;

        if (bCompare) {
          m_checker->check(m_device->GetFrontBufferData(0U, Front.surface())
                             == D3D_OK
                             && Front.read()
                             == Frame.pixels(),
                           "front buffer contents");
        }
      }

      m_checker->check(presented == count, "every frame is presented");
    }

    /// @brief Draws a triangle whose long edge goes through pixels, and looks at the edge
    /// @param extent Size of the back buffer
    /// @param isSmooth Whether the back buffer is multisampled
    void checkTriangle(VkExtent2D extent, bool isSmooth) const {
      constexpr D3DCOLOR           kWhite = ~D3DCOLOR{0U};

      const Image                  Copy(*m_device, extent);
      const Com<IDirect3DSurface9> Back    = backBuffer();
      const auto                   Width   = static_cast<float>(extent.width);
      const auto                   Height  = static_cast<float>(extent.height);
      const auto                   Corners = dakt::to_array<Vertex>({
       {.x = -0.5F,  .y = -0.5F, .color = kWhite},
       {.x = Width,  .y = -0.5F, .color = kWhite},
       {.x = -0.5F, .y = Height, .color = kWhite},
      });

      // Sets the states
      Pattern(extent, 0U).draw(*m_device);
      m_device->Clear(0U, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0U, 1.0F, 0U);
      m_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1U, Corners.data(), sizeof(Vertex));

      const dakt::vector<D3DCOLOR> Pixels  = readTarget(*Back.ptr(), Copy);
      usize                        wrong   = Pixels.empty() ? 1U : 0U;
      usize                        partial = 0U;

      for (usize i = 0U; i < Pixels.size(); i++) {
        const usize Row      = i / extent.width;
        const auto  X        = static_cast<float>(i % extent.width);
        const auto  Y        = static_cast<float>(Row);
        const float fSide    = (X / Width) + (Y / Height) - 1.0F;
        // Farther from the edge than a pixel
        const float fMargin  = (2.0F / Width) + (2.0F / Height);

        partial             += Pixels[i] != 0U && Pixels[i] != kWhite ? 1U : 0U;
        wrong += (fSide < -fMargin && Pixels[i] != kWhite) || (fSide > fMargin && Pixels[i] != 0U)
                   ? 1U
                   : 0U;
      }

      m_checker->check(wrong == 0U, "inside and outside of a triangle");
      m_checker->check((partial != 0U) == isSmooth, "only multisampling makes the edge smooth");
      m_checker->check(m_device->Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK, "present");
    }

    /// @brief Resizes the window and resets the device
    void reset(D3DPRESENT_PARAMETERS& parameters) const {
      m_window->resize(
        {.width = parameters.BackBufferWidth, .height = parameters.BackBufferHeight});
      m_checker->check(m_device->Reset(&parameters) == D3D_OK, "reset");
      checkTargets(parameters);
    }

    /// @brief Checks that the back buffers rotate with a swap effect that has several
    void checkRotation(VkExtent2D extent, uint32t bufferCount) {
      const Image Front(*m_device, extent);
      const Image Copy(*m_device, extent);

      // The front buffer takes part
      const uint32t         Total = bufferCount + 1U;
      dakt::vector<Pattern> contents;

      for (uint32t i = 0U; i < Total; i++) {
        contents.emplace_back(extent, m_seed + i + 1U);
        contents.back().fill(*m_device, backBuffer().ptr());
        m_checker->check(m_device->Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK,
                         "present");
      }

      m_seed += Total;

      for (uint32t i = 0U; i < Total * 2U; i++) {
        // The image that was presented last is the front buffer, and the one before that the last
        // back buffer
        m_checker->check(m_device->GetFrontBufferData(0U, Front.surface())
                           == D3D_OK
                           && Front.read()
                           == contents.back().pixels(),
                         "the front buffer is what was presented last");

        for (uint32t j = 0U; j < bufferCount; j++) {
          m_checker->check(readTarget(*backBuffer(j).ptr(), Copy) == contents[j].pixels(),
                           "order of the back buffers");
        }

        m_device->Present(nullptr, nullptr, nullptr, nullptr);
        dakt::ranges::rotate(contents, dakt::next(contents.begin()));
      }
    }

  private:
    Checker*            m_checker;
    IDirect3DDevice9*   m_device;
    const HiddenWindow* m_window;
    uint32t             m_seed = 0U;

    /// @brief Reads a render target, and resolves it first if necessary
    [[nodiscard]] auto readTarget(IDirect3DSurface9& target, const Image& image) const
      -> dakt::vector<D3DCOLOR> {
      auto desc = zeroed<D3DSURFACE_DESC>();
      target.GetDesc(&desc);

      Com<IDirect3DSurface9> resolved;
      IDirect3DSurface9*     pSource = &target;

      if (desc.MultiSampleType != D3DMULTISAMPLE_NONE) {
        m_device->CreateRenderTarget(
          desc.Width, desc.Height, desc.Format, D3DMULTISAMPLE_NONE, 0U, FALSE, &resolved, nullptr);
        m_device->StretchRect(&target, nullptr, resolved.ptr(), nullptr, D3DTEXF_NONE);
        pSource = resolved.ptr();
      }

      m_checker->check(m_device->GetRenderTargetData(pSource, image.surface()) == D3D_OK,
                       "read a render target");
      return image.read();
    }
};

} // namespace test::present9

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_D3D9_PRESENT_SCENE_HXX
