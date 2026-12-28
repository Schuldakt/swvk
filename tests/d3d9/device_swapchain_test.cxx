/// @file device_swapchain_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks resets, device loss, full screen mode and cursors of the device on the fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/include.hxx>
#include <d3d9/state.hxx>
#include <d3d9/swapchain_setup.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_presenter.hxx>
#include <support/hidden_window.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace display = test::display;
namespace memory  = test::fake::memory;
using test::HiddenWindow;
using test::d3d9::Access;
using test::present9::World;
using test::present9::zeroed;

using Log            = dakt::vector<dakt::string>;

constexpr UINT kSize = 64U;

/// @brief Something that every graphics option of the game can change
void checkResetSizes(test::Checker& checker) {
  struct Mode {
      UINT                width;
      UINT                height;
      D3DFORMAT           format;
      D3DMULTISAMPLE_TYPE samples;
      BOOL                depth;
  };

  constexpr auto kModes = dakt::to_array<Mode>({
   { .width   = 320U,
    .height  = 200U,
    .format  = D3DFMT_A8R8G8B8,
    .samples = D3DMULTISAMPLE_NONE,
    .depth   = TRUE },
   { .width   = 640U,
    .height  = 480U,
    .format  = D3DFMT_X8R8G8B8,
    .samples = D3DMULTISAMPLE_4_SAMPLES,
    .depth   = TRUE },
   {.width   = 1024U,
    .height  = 768U,
    .format  = D3DFMT_R5G6B5,
    .samples = D3DMULTISAMPLE_4_SAMPLES,
    .depth   = FALSE},
   { .width   = 640U,
    .height  = 480U,
    .format  = D3DFMT_X1R5G5B5,
    .samples = D3DMULTISAMPLE_NONE,
    .depth   = FALSE},
   { .width   = 640U,
    .height  = 480U,
    .format  = D3DFMT_A2R10G10B10,
    .samples = D3DMULTISAMPLE_NONE,
    .depth   = TRUE },
  });

  {
    World world;
    world.create();

    for (const Mode& mode : kModes) {
      D3DPRESENT_PARAMETERS parameters  = world.parameters();
      parameters.BackBufferWidth        = mode.width;
      parameters.BackBufferHeight       = mode.height;
      parameters.BackBufferFormat       = mode.format;
      parameters.MultiSampleType        = mode.samples;
      parameters.EnableAutoDepthStencil = mode.depth;
      checker.check(world->Reset(&parameters) == D3D_OK, "reset");

      auto                   desc     = zeroed<D3DSURFACE_DESC>();
      D3DVIEWPORT9           viewport = {};
      Com<IDirect3DSurface9> depth;
      DWORD                  depthTest = 0U;
      world.backBuffer()->GetDesc(&desc);
      world->GetViewport(&viewport);
      world->GetRenderState(D3DRS_ZENABLE, &depthTest);

      checker.check(desc.Width
                      == mode.width
                      && desc.Height
                      == mode.height
                      && desc.Format
                      == mode.format
                      && desc.MultiSampleType
                      == mode.samples
                      && viewport.Width
                      == mode.width,
                    "back buffer");
      checker.check(world->GetDepthStencilSurface(&depth)
                      == (mode.depth != FALSE ? D3D_OK : D3DERR_NOTFOUND),
                    "depth buffer");
      checker.check((depthTest == D3DZB_TRUE) == (mode.depth != FALSE), "depth test");

      if (depth != nullptr) {
        depth->GetDesc(&desc);
        checker.check(desc.Width == mode.width && desc.MultiSampleType == mode.samples,
                      "the depth buffer fits");
      }

      checker.check(world.present() == D3D_OK, "present");
    }
  }

  checker.check(test::present9::isClean(), "nothing is left behind");
}

void checkInvalidParameters(test::Checker& checker) {
  World world;
  world.create();

  // Nothing happens at all
  checker.check(world->Reset(nullptr) == D3DERR_INVALIDCALL, "no parameters");
  checker.check(world->TestCooperativeLevel() == D3D_OK && world.backBuffer() != nullptr,
                "the device still works");

  constexpr UINT kTooMany   = 4U;

  const auto     TryInvalid = [&](const auto& change) -> void {
    D3DPRESENT_PARAMETERS parameters = world.parameters();
    change(parameters);
    checker.check(world->Reset(&parameters) == D3DERR_INVALIDCALL, "invalid parameters");
    checker.check(world->TestCooperativeLevel() == D3DERR_DEVICENOTRESET,
                  "the device is not reset");

    parameters = world.parameters();
    checker.check(world->Reset(&parameters) == D3D_OK && world->TestCooperativeLevel() == D3D_OK,
                  "a valid reset");
  };

  TryInvalid([](D3DPRESENT_PARAMETERS& parameters) -> void {
    parameters.SwapEffect = D3DSWAPEFFECT_FLIPEX;
  });
  TryInvalid(
    [](D3DPRESENT_PARAMETERS& parameters) -> void { parameters.BackBufferCount = kTooMany; });
  TryInvalid(
    [](D3DPRESENT_PARAMETERS& parameters) -> void { parameters.BackBufferFormat = D3DFMT_DXT1; });
  TryInvalid([](D3DPRESENT_PARAMETERS& parameters) -> void {
    parameters.Windowed        = FALSE;
    parameters.BackBufferWidth = 0U;
  });
}

/// @brief A reset is only possible without resources in the default pool
void checkLosableResources(test::Checker& checker) {
  World                 world;
  D3DPRESENT_PARAMETERS parameters = world.parameters();
  world.create();

  Com<IDirect3DTexture9> texture;
  Com<IDirect3DTexture9> managed;
  world->CreateTexture(kSize, kSize, 1U, 0U, D3DFMT_DXT5, D3DPOOL_DEFAULT, &texture, nullptr);
  world->CreateTexture(kSize, kSize, 1U, 0U, D3DFMT_DXT5, D3DPOOL_MANAGED, &managed, nullptr);
  world->SetTexture(0U, texture.ptr());

  checker.check(world->Reset(&parameters) == D3DERR_INVALIDCALL, "a texture is left");
  checker.check(
    world->TestCooperativeLevel() == D3DERR_DEVICENOTRESET && world.present() == D3DERR_DEVICELOST,
    "lost until the next reset");

  // The back buffers are gone, but everything can still be called
  IDirect3DSurface9* pSurface = world.backBuffer().ptr();
  checker.check(pSurface == nullptr, "no back buffer");
  checker.check(world->GetBackBuffer(0U, 0U, D3DBACKBUFFER_TYPE_MONO, &pSurface) == D3D_OK,
                "and no error");
  Com<IDirect3DSurface9> system;
  world->CreateOffscreenPlainSurface(
    kSize, kSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &system, nullptr);
  checker.check(world->GetFrontBufferData(0U, system.ptr()) == D3DERR_DEVICELOST,
                "no front buffer");

  D3DPRESENT_PARAMETERS    other = world.parameters();
  Com<IDirect3DSwapChain9> additional;
  checker.check(world->CreateAdditionalSwapChain(&other, &additional) == D3DERR_DEVICELOST,
                "no other swap chain");

  // The first reset has unbound it
  texture = nullptr;
  checker.check(world->Reset(&parameters) == D3D_OK && world.present() == D3D_OK, "released");

  World lenient("d3d9.countLosableResources = False");
  lenient.create();
  lenient->CreateTexture(kSize, kSize, 1U, 0U, D3DFMT_DXT5, D3DPOOL_DEFAULT, &texture, nullptr);
  parameters = lenient.parameters();
  checker.check(lenient->Reset(&parameters) == D3D_OK, "nobody counts");
  texture = nullptr;
}

/// @brief A reset without enough memory leaves a device that can be reset
void checkOutOfMemory(test::Checker& checker) {
  for (const bool bExtended : {false, true}) {
    World                 world("", bExtended);
    D3DPRESENT_PARAMETERS parameters = world.parameters();
    world.create();

    // Fails for the back buffer, and then only for the depth buffer
    for (const uint32t Successful : {0U, 1U}) {
      parameters                          = world.parameters();
      parameters.EnableAutoDepthStencil   = TRUE;
      memory::state().createImageFailures = 0U;
      parameters.BackBufferCount          = 1U;

      if (Successful == 0U) {
        memory::state().createImageFailures = 1U;
      } else {
        // The driver has no such depth buffer
        parameters.AutoDepthStencilFormat = D3DFMT_A8R8G8B8;
      }

      const HRESULT Result = world->Reset(&parameters);
      checker.check(FAILED(Result), "the reset fails");
      checker.check(world->TestCooperativeLevel() == (bExtended ? D3D_OK : D3DERR_DEVICENOTRESET),
                    "state of the device");
      checker.check(world.present() == (bExtended ? D3D_OK : D3DERR_DEVICELOST), "present");

      if (bExtended && Successful == 0U) {
        Com<IDirect3DSurface9> system;
        world->CreateOffscreenPlainSurface(
          kSize, kSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &system, nullptr);
        checker.check(world->GetFrontBufferData(0U, system.ptr()) == D3DERR_INVALIDCALL,
                      "there is no front buffer");
      }

      parameters = world.parameters();
      checker.check(world->Reset(&parameters)
                      == D3D_OK
                      && world.present()
                      == D3D_OK
                      && world->getLosableCounter()
                      == 2U,
                    "the next reset works");
    }
  }
}

/// @brief Memory for the back buffer, but not for the depth buffer as well
void checkNoDepthBuffer(test::Checker& checker) {
  constexpr UINT         kLarge      = 4'096U;
  constexpr VkDeviceSize kLocalLimit = 120U * memory::kMib;
  constexpr VkDeviceSize kHostLimit  = 40U * memory::kMib;

  World                  world;
  world.create();

  D3DPRESENT_PARAMETERS parameters = world.parameters();
  parameters.BackBufferWidth       = kLarge;
  parameters.BackBufferHeight      = kLarge;
  parameters.MultiSampleType       = D3DMULTISAMPLE_NONE;
  memory::state().heapLimits       = {kLocalLimit, kHostLimit};

  checker.check(world->Reset(&parameters)
                  == D3DERR_OUTOFVIDEOMEMORY
                  && world->TestCooperativeLevel()
                  == D3DERR_DEVICENOTRESET,
                "no memory for the depth buffer");
  memory::state().heapLimits.clear();
  checker.check(world->Reset(&parameters) == D3D_OK, "there is more memory now");
}

/// @brief With the option for late surfaces, every reset gives a window a new one
void checkDeferredSurface(test::Checker& checker) {
  for (const bool bDeferred : {false, true}) {
    World world(bDeferred ? "d3d9.deferSurfaceCreation = True" : "");
    world.create();

    for (int i = 1; i <= 3; i++) {
      checker.check(world.present() == D3D_OK && world.present() == D3D_OK, "present");
      checker.check(test::fake::presenter::state().surfacesCreated == (bDeferred ? i : 1),
                    "number of surfaces");
      D3DPRESENT_PARAMETERS parameters = world.parameters();
      world->Reset(&parameters);
    }
  }
}

/// @returns The streams that have a buffer in the context, and bit 16 for the index buffer
auto boundBuffers(const World& world) -> uint32t {
  constexpr uint32t kIndexBit = 1U << caps::kMaxStreams;
  uint32t           result    = 0U;

  Access(world.device()).emit([&result](SwvkContext* context) -> void {
    const auto& vi = test::context::Access(*context).state().vi;
    result         = vi.indexBuffer.length() != 0U ? kIndexBit : 0U;

    for (uint32t i = 0U; i < caps::kMaxStreams; i++) {
      result |= vi.vertexBuffers[i].length() != 0U ? 1U << i : 0U;
    }
  });
  world->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  return result;
}

/// @brief After a reset, the state is that of a new device
void checkState(test::Checker& checker) {
  constexpr DWORD   kFetch4On     = MAKEFOURCC('G', 'E', 'T', '4');
  constexpr DWORD   kReference    = 0x80U;
  constexpr UINT    kStride       = 16U;
  constexpr auto    kPointSize    = dakt::bit_cast<DWORD>(4.0F);
  constexpr auto    kPointSizeMin = dakt::bit_cast<DWORD>(2.0F);
  constexpr auto    kPointSizeMax = dakt::bit_cast<DWORD>(3.0F);
  constexpr uint32t kStreams      = 0x1'0003U;

  World             world;
  World             fresh;
  world.create();
  fresh.create();
  const Access                Actual(world.device());

  Com<IDirect3DVertexBuffer9> vertices;
  Com<IDirect3DIndexBuffer9>  indices;
  Com<IDirect3DTexture9>      texture;
  Com<IDirect3DTexture9>      target;
  world->CreateVertexBuffer(kSize, 0U, 0U, D3DPOOL_MANAGED, &vertices, nullptr);
  world->CreateIndexBuffer(kSize, 0U, D3DFMT_INDEX16, D3DPOOL_MANAGED, &indices, nullptr);
  world->CreateTexture(kSize, kSize, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture, nullptr);
  world->CreateTexture(
    kSize, kSize, 1U, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &target, nullptr);

  // Everything that has more than one copy
  world->BeginScene();
  Com<IDirect3DSurface9> level;
  target->GetSurfaceLevel(0U, &level);
  world->SetRenderTarget(0U, level.ptr());
  world->SetTexture(0U, target.ptr());
  world->SetTexture(D3DVERTEXTEXTURESAMPLER0, texture.ptr());
  world->SetStreamSource(0U, vertices.ptr(), 0U, kStride);
  world->SetStreamSource(1U, vertices.ptr(), 0U, kStride);
  world->SetStreamSourceFreq(0U, D3DSTREAMSOURCE_INDEXEDDATA | 4U);
  world->SetStreamSourceFreq(1U, D3DSTREAMSOURCE_INSTANCEDATA | 1U);
  world->SetIndices(indices.ptr());
  world->SetSamplerState(0U, D3DSAMP_MIPMAPLODBIAS, kFetch4On);
  world->SetSamplerState(0U, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
  world->SetTextureStageState(0U, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_PROJECTED);
  world->SetRenderState(D3DRS_SPECULARENABLE, TRUE);
  world->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
  world->SetRenderState(D3DRS_ALPHAREF, kReference);
  world->SetRenderState(D3DRS_TEXTUREFACTOR, kReference);
  world->SetRenderState(D3DRS_POINTSIZE, kPointSize);
  world->SetRenderState(D3DRS_POINTSIZE_MIN, kPointSizeMin);
  world->SetRenderState(D3DRS_POINTSIZE_MAX, kPointSizeMax);
  world->SetRenderState(D3DRS_COLORWRITEENABLE, 0U);
  world->SetRenderState(D3DRS_ZFUNC, D3DCMP_NEVER);
  constexpr dakt::array<float, 4U> kPlane = {1.0F, 0.0F, 0.0F, 1.0F};
  world->SetClipPlane(0U, kPlane.data());

  checker.check(boundBuffers(world) == kStreams, "all buffers are bound");
  checker.check(Actual.streams().instanced == 2U && Actual.textures().fetch4SamplerState == 1U,
                "the state is tracked");

  level  = nullptr;
  target = nullptr;
  Actual.dirty().clrAll();
  D3DPRESENT_PARAMETERS parameters = world.parameters();
  checker.check(world->Reset(&parameters) == D3D_OK, "reset");

  const Direct3DState9& state    = world->getState();
  const Direct3DState9& expected = fresh->getState();

  checker.check(*state.renderStates == *expected.renderStates, "render states");
  checker.check(*state.samplerStates == *expected.samplerStates, "sampler states");
  checker.check(*state.textureStages == *expected.textureStages, "texture stages");
  checker.check(*state.clipPlanes == *expected.clipPlanes, "clip planes");
  checker.check(state.streamFreq == expected.streamFreq, "stream frequencies");
  checker.check(state.textures[0U].get()
                  == nullptr
                  && state.indices
                  == nullptr
                  && state.vertexBuffers[1U].vertexBuffer
                  == nullptr,
                "nothing is bound");
  checker.check(boundBuffers(world) == 0U, "nor in the context");
  checker.check(world->BeginScene() == D3D_OK, "the scene has ended");

  const Access                   Fresh(fresh.device());
  const D3D9TextureSlotTracking& tracking = Actual.textures();
  checker.check(Actual.streams().instanced == 0U && Actual.streams().bound == 0U, "streams");
  checker.check(tracking.fetch4SamplerState
                  == 0U
                  && tracking.projected
                  == 0U
                  && tracking.bound
                  == 0U
                  && tracking.hazardRt
                  == 0U,
                "textures");
  checker.check(tracking.samplerStateDirty == (1U << kD3D9SamplerCount) - 1U, "samplers");

  const auto SameBytes = [](const auto& a, const auto& b) -> bool {
    return dakt::ranges::equal(dakt::as_bytes(dakt::span(&a, 1U)),
                               dakt::as_bytes(dakt::span(&b, 1U)));
  };
  checker.check(SameBytes(Actual.pushData(), Fresh.pushData()), "push data");
  checker.check(SameBytes(Actual.specData(), Fresh.specData()), "specialization constants");

  using enum D3D9DeviceDirtyFlag;
  D3D9DeviceDirtyFlags all;
  all.set(kFramebuffer,
          kClipPlanes,
          kDepthStencilState,
          kBlendState,
          kRasterizerState,
          kDepthBias,
          kAlphaTestState,
          kInputLayout,
          kViewportScissor,
          kMultiSampleState,
          kFog,
          kFfVertexData,
          kFfVertexBlend,
          kFfPixelShader,
          kSharedPixelShaderData,
          kPointScale,
          kPushDataShared,
          kPushDataVs,
          kPushDataFfvs,
          kPushDataFfps);
  checker.check((Actual.dirty() & all) == all, "the next draw binds everything");
}

/// Only the depth range is not the default one
constexpr D3DVIEWPORT9 kViewport = {
 .X = 1U, .Y = 2U, .Width = 100U, .Height = 50U, .MinZ = 0.25F, .MaxZ = 0.5F};

/// @brief A D3D9Ex device keeps its state
void checkExtended(test::Checker& checker) {
  World                  world("", true);
  D3DPRESENT_PARAMETERS  parameters = world.parameters();
  Com<IDirect3DTexture9> texture;
  world.create();
  world->CreateTexture(kSize, kSize, 1U, 0U, D3DFMT_DXT5, D3DPOOL_DEFAULT, &texture, nullptr);

  world->SetRenderState(D3DRS_ZFUNC, D3DCMP_NEVER);
  world->SetTexture(0U, texture.ptr());
  world->SetViewport(&kViewport);
  world->BeginScene();

  const auto CheckKept = [&]() -> void {
    DWORD        value    = 0U;
    D3DVIEWPORT9 viewport = {};
    world->GetRenderState(D3DRS_ZFUNC, &value);
    world->GetViewport(&viewport);
    checker.check(value == D3DCMP_NEVER && world->getState().textures[0U].get() == texture.ptr(),
                  "the state stays");
    checker.check(viewport.X
                    == 0U
                    && viewport.Width
                    == parameters.BackBufferWidth
                    && viewport.MinZ
                    == kViewport.MinZ
                    && viewport.MaxZ
                    == kViewport.MaxZ,
                  "and so does the range of the viewport");
  };

  checker.check(world->Reset(&parameters) == D3D_OK, "resources do not matter");
  CheckKept();
  checker.check(world->BeginScene() == D3DERR_INVALIDCALL, "the scene goes on");
  checker.check(world->ResetEx(&parameters, nullptr) == D3D_OK, "the other method");
  CheckKept();

  D3DDISPLAYMODEEX mode = {};
  checker.check(world->ResetEx(&parameters, &mode)
                  == D3DERR_INVALIDCALL
                  && world->ResetEx(nullptr, nullptr)
                  == D3DERR_INVALIDCALL
                  && world->TestCooperativeLevel()
                  == D3D_OK,
                "a mode for a window, and no parameters");
}

/// @returns What entering full screen mode does
auto enterLog(HWND window, UINT width, UINT height, UINT refreshRate = 0U) -> Log {
  const dakt::string Name = display::nameOf(window);
  return {
   dakt::format("mode 0 {}x{} {}", width, height, refreshRate),
   dakt::format("save {} true", Name),
   dakt::format("enter 0 {}", Name),
  };
}

/// @returns What leaving full screen mode does
auto leaveLog(HWND window) -> Log {
  const dakt::string Name = display::nameOf(window);
  return {
   "restore modes",
   dakt::format("leave {} of {}", Name, Name),
   dakt::format("restore {} of {} false", Name, Name),
  };
}

auto operator+(Log a, const Log& b) -> Log {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

void checkFullscreen(test::Checker& checker) {
  constexpr UINT        kWidth       = 1'920U;
  constexpr UINT        kHeight      = 1'080U;
  constexpr UINT        kRefreshRate = 60U;

  const HiddenWindow    Second({.width = kSize, .height = kSize});
  World                 world;
  D3DPRESENT_PARAMETERS parameters = world.parameters();
  world.create();
  checker.check(display::takeLog().empty(), "a window is left alone");

  const auto Reset = [&](const D3DPRESENT_PARAMETERS& wanted) -> Log {
    parameters = wanted;
    checker.check(world->Reset(&parameters) == D3D_OK, "reset");
    checker.check(world.present() == D3D_OK, "present");
    return display::takeLog();
  };

  const D3DPRESENT_PARAMETERS Windowed = world.parameters();
  D3DPRESENT_PARAMETERS       full     = world.fullscreenParameters();
  checker.check(Reset(full)
                  == enterLog(world.window(), full.BackBufferWidth, full.BackBufferHeight),
                "enter full screen mode");

  full.BackBufferWidth            = kWidth;
  full.BackBufferHeight           = kHeight;
  full.FullScreen_RefreshRateInHz = kRefreshRate;
  checker.check(Reset(full)
                  == Log{dakt::format("mode 0 {}x{} {}", kWidth, kHeight, kRefreshRate),
                         dakt::format("update 0 {} true", display::nameOf(world.window()))},
                "another display mode");

  full.hDeviceWindow = Second.handle();
  checker.check(Reset(full)
                  == leaveLog(world.window())
                  + enterLog(Second.handle(), kWidth, kHeight, kRefreshRate),
                "another window");
  checker.check(Reset(Windowed) == leaveLog(Second.handle()),
                "to windowed mode in another window: only the old one changes");
  checker.check(Reset(Windowed).empty(), "windowed all the time");

  // A frame for another window does not change which one covers the screen
  checker.check(Reset(full) == enterLog(Second.handle(), kWidth, kHeight, kRefreshRate), "enter");
  checker.check(world->Present(nullptr, nullptr, world.window(), nullptr) == D3D_OK, "present");
  checker.check(Reset(Windowed) == leaveLog(Second.handle()), "the right window is restored");

  // No additional swap chains now
  dakt::ignore                   = Reset(full);
  D3DPRESENT_PARAMETERS    other = world.parameters();
  Com<IDirect3DSwapChain9> additional;
  checker.check(world->CreateAdditionalSwapChain(&other, &additional) == D3DERR_INVALIDCALL,
                "not in full screen mode");

  world.destroy();
  checker.check(display::takeLog() == Log{"restore modes"}, "the display mode is restored");
}

void checkFullscreenErrors(test::Checker& checker) {
  World                 world;
  D3DPRESENT_PARAMETERS parameters = world.fullscreenParameters();
  world.create();

  display::state().failSetMode = true;
  checker.check(world->Reset(&parameters)
                  == D3DERR_INVALIDCALL
                  && world->TestCooperativeLevel()
                  == D3DERR_DEVICENOTRESET
                  && display::takeLog().empty(),
                "a display mode that does not exist");

  // The first window leaves full screen mode, and the second cannot enter it
  display::state().failSetMode = false;
  world->Reset(&parameters);
  dakt::ignore = display::takeLog();

  {
    const HiddenWindow Second({.width = kSize, .height = kSize});
    display::state().failSetMode = true;
    parameters.hDeviceWindow     = Second.handle();
    checker.check(world->Reset(&parameters) == D3DERR_INVALIDCALL, "the second window");
    checker.check(display::takeLog() == leaveLog(world.window()), "the first one is a window now");

    display::state().failSetMode = false;
    checker.check(world->Reset(&parameters) == D3D_OK, "try again");
    checker.check(
      display::takeLog()
        == enterLog(Second.handle(), parameters.BackBufferWidth, parameters.BackBufferHeight),
      "it has to be entered completely");
  }

  // The window is gone, the display mode is not
  parameters = world.parameters();
  checker.check(world->Reset(&parameters) == D3D_OK && display::takeLog() == Log{"restore modes"},
                "the window was destroyed");

  // The device cannot be created at all
  World                 second;
  D3DPRESENT_PARAMETERS full   = second.fullscreenParameters();
  display::state().failSetMode = true;
  bool threw                   = false;

  try {
    dakt::ignore = second.create(&full);
  } catch (const SwvkError&) {
    threw = true;
  }

  checker.check(threw, "no swap chain");
}

/// @brief The device is lost when its window loses the focus, if the option is set
void checkDeviceLoss(test::Checker& checker) {
  for (const bool bEnabled : {false, true}) {
    World                 world(bEnabled ? "d3d9.deviceLossOnFocusLoss = True" : "");
    D3DPRESENT_PARAMETERS parameters = world.fullscreenParameters();
    checker.check(world.create(&parameters) == D3D_OK, "full screen");

    ::SendMessageW(world.window(), WM_ACTIVATEAPP, FALSE, 0);
    checker.check(world->TestCooperativeLevel() == (bEnabled ? D3DERR_DEVICELOST : D3D_OK),
                  "the focus is lost");
    checker.check(world.present() == (bEnabled ? D3DERR_DEVICELOST : D3D_OK), "present");

    ::SendMessageW(world.window(), WM_ACTIVATEAPP, TRUE, 0);
    checker.check(world->TestCooperativeLevel() == (bEnabled ? D3DERR_DEVICENOTRESET : D3D_OK),
                  "the focus is back");

    // Goes to the place of the back buffer
    RECT rect = {};
    ::GetWindowRect(world.window(), &rect);
    checker.check(rect.left
                    == 0
                    && rect.top
                    == 0
                    && dakt::cmp_equal(rect.right, parameters.BackBufferWidth)
                    && dakt::cmp_equal(rect.bottom, parameters.BackBufferHeight),
                  "place of the window");

    checker.check(world->Reset(&parameters)
                    == D3D_OK
                    && world->TestCooperativeLevel()
                    == D3D_OK
                    && world.present()
                    == D3D_OK,
                  "reset");

    // Nobody listens to a window that is not in full screen mode
    parameters = world.parameters();
    world->Reset(&parameters);
    ::SendMessageW(world.window(), WM_ACTIVATEAPP, FALSE, 0);
    checker.check(world->TestCooperativeLevel() == D3D_OK, "a window");
  }
}

void checkAdditional(test::Checker& checker) {
  const HiddenWindow Second({.width = kSize, .height = kSize});

  {
    World                 world;
    D3DPRESENT_PARAMETERS parameters = world.parameters();
    world.create();
    dakt::ignore = world.present();

    Com<IDirect3DSwapChain9> additional;
    parameters.hDeviceWindow           = Second.handle();
    parameters.EnableAutoDepthStencil  = FALSE;
    const D3DPRESENT_PARAMETERS Wanted = parameters;

    checker.check(world->CreateAdditionalSwapChain(nullptr, &additional)
                    == D3DERR_INVALIDCALL
                    && world->CreateAdditionalSwapChain(&parameters, nullptr)
                    == D3DERR_INVALIDCALL,
                  "missing arguments");
    parameters.Windowed = FALSE;
    checker.check(world->CreateAdditionalSwapChain(&parameters, &additional) == D3DERR_INVALIDCALL,
                  "not for full screen");

    parameters = Wanted;
    checker.check(world->CreateAdditionalSwapChain(&parameters, &additional) == D3D_OK, "create");
    checker.check(world->GetNumberOfSwapChains() == 1U, "it does not count");
    checker.check(world->getLosableCounter() == 4U, "it blocks a reset, and so does its buffer");
    checker.check(additional->Present(nullptr, nullptr, nullptr, nullptr, 0U) == D3D_OK, "present");

    D3DPRESENT_PARAMETERS ofDevice = world.parameters();
    checker.check(world->Reset(&ofDevice) == D3DERR_INVALIDCALL, "it has to be released first");

    // GetFrontBufferData must not find it any more
    additional = nullptr;
    checker.check(world->Reset(&ofDevice) == D3D_OK, "released");
    Com<IDirect3DSurface9> system;
    world->CreateOffscreenPlainSurface(
      kSize, kSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &system, nullptr);
    checker.check(world->GetFrontBufferData(0U, system.ptr()) == D3D_OK, "the implicit one");

    // Takes the window away from the implicit one, which gets a new surface with the next frame
    parameters = world.parameters();
    checker.check(world->CreateAdditionalSwapChain(&parameters, &additional)
                    == D3D_OK
                    && world->SetMaximumFrameLatency(1U)
                    == D3D_OK,
                  "the window of the device");
    checker.check(test::fake::presenter::state().surfaces.size() == 1U, "one surface for a window");
    additional = nullptr;
    checker.check(world.present() == D3D_OK, "the window is free again");

    // Not enough memory
    memory::state().createImageFailures = 1U;
    parameters                          = Wanted;
    checker.check(world->CreateAdditionalSwapChain(&parameters, &additional)
                    == D3DERR_NOTAVAILABLE
                    && additional
                    == nullptr
                    && world->getLosableCounter()
                    == 2U,
                  "out of memory");
  }

  checker.check(test::present9::isClean(), "nothing is left behind");
}

/// @brief One device for two displays
void checkAdapterGroup(test::Checker& checker) {
  constexpr DWORD    kFlags = D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_ADAPTERGROUP_DEVICE;

  const HiddenWindow Second({.width = kSize, .height = kSize});

  {
    World world;
    world.makeAdapterGroup();
    dakt::array<D3DPRESENT_PARAMETERS, 2U> heads = {
     world.fullscreenParameters(),
     world.fullscreenParameters(),
    };
    heads[1U].hDeviceWindow = Second.handle();

    checker.check(world.create(heads.data(), kFlags) == D3D_OK, "two heads");
    checker.check(world->GetNumberOfSwapChains()
                    == 2U
                    && world.swapChain(1U)
                    != nullptr
                    && world.swapChain(2U)
                    == nullptr,
                  "two swap chains");

    const dakt::string Name = display::nameOf(Second.handle());
    checker.check(
      display::takeLog()
        == enterLog(world.window(), heads[0U].BackBufferWidth, heads[0U].BackBufferHeight)
        + Log{dakt::format("save {} true", Name), dakt::format("enter 1 {}", Name)},
      "only the first one changes the display mode");
    checker.check(world.present() == D3D_OK, "present");

    // The second window goes over its whole monitor
    RECT rect = {};
    ::SendMessageW(Second.handle(), WM_ACTIVATEAPP, FALSE, 0);
    ::SendMessageW(Second.handle(), WM_ACTIVATEAPP, TRUE, 0);
    ::GetWindowRect(Second.handle(), &rect);
    checker.check(dakt::cmp_equal(rect.left, display::kDesktop.width), "the second monitor");

    checker.check(world->Reset(heads.data()) == D3D_OK && world.present() == D3D_OK, "reset");
    heads[1U].BackBufferWidth = kSize;
    checker.check(world->Reset(heads.data()) == D3DERR_INVALIDCALL, "the heads have to match");
  }

  checker.check(test::present9::isClean(), "nothing is left behind");
}

void checkCursor(test::Checker& checker) {
  constexpr UINT  kCursor   = 32U;
  constexpr UINT  kOdd      = 48U;
  constexpr UINT  kWide     = 4'096U;
  constexpr POINT kPosition = {.x = 20, .y = 10};

  World           world;
  world.create();

  const auto Create = [&](UINT width, UINT height, D3DFORMAT format) -> Com<IDirect3DSurface9> {
    Com<IDirect3DSurface9> surface;
    world->CreateOffscreenPlainSurface(width, height, format, D3DPOOL_SYSTEMMEM, &surface, nullptr);
    return surface;
  };

  const auto Set = [&](const Com<IDirect3DSurface9>& surface, UINT x, UINT y) -> HRESULT {
    return world->SetCursorProperties(x, y, surface.ptr());
  };

  const auto Small = Create(kCursor, kCursor, D3DFMT_A8R8G8B8);
  const auto Large = Create(kSize, kSize, D3DFMT_A8R8G8B8);

  checker.check(Set(nullptr, 0U, 0U) == D3DERR_INVALIDCALL, "no image");
  checker.check(Set(Create(kCursor, kCursor, D3DFMT_X8R8G8B8), 0U, 0U) == D3DERR_INVALIDCALL,
                "wrong format");
  checker.check(Set(Create(kOdd, kCursor, D3DFMT_A8R8G8B8), 0U, 0U) == D3DERR_INVALIDCALL,
                "no power of two");
  checker.check(Set(Create(kWide, kCursor, D3DFMT_A8R8G8B8), 0U, 0U) == D3DERR_INVALIDCALL,
                "wider than the display");
  checker.check(Set(Small, kCursor, 0U)
                  == D3DERR_INVALIDCALL
                  && Set(Small, 0U, kCursor)
                  == D3DERR_INVALIDCALL
                  && Set(Small, kCursor - 1U, kCursor - 1U)
                  == D3D_OK,
                "hot spot");
  checker.check(world->ShowCursor(TRUE) == FALSE && world->ShowCursor(FALSE) == TRUE, "show it");

  // The level that is passed counts, not the first one of its texture
  Com<IDirect3DTexture9> texture;
  Com<IDirect3DSurface9> level;
  world->CreateTexture(kSize, kSize, 2U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &texture, nullptr);
  texture->GetSurfaceLevel(1U, &level);
  checker.check(Set(level, kCursor, 0U) == D3DERR_INVALIDCALL && Set(level, 0U, 0U) == D3D_OK,
                "level of a texture");

  D3DLOCKED_RECT locked = {};
  texture->LockRect(0U, &locked, nullptr, 0U);
  checker.check(Set(level, 0U, 0U) == D3D_OK, "another level is locked");
  texture->UnlockRect(0U);
  texture->LockRect(1U, &locked, nullptr, 0U);
  checker.check(Set(level, 0U, 0U) == D3DERR_INVALIDCALL, "the level is locked");
  texture->UnlockRect(1U);

  // Drawn by the swap chain in full screen mode, unless it is small. Only then the position can be
  // set here, since it would move the real mouse otherwise.
  D3DPRESENT_PARAMETERS parameters = world.fullscreenParameters();
  world->Reset(&parameters);
  checker.check(world->ShowCursor(TRUE) == FALSE && world->ShowCursor(TRUE) == FALSE,
                "a reset removes the cursor");
  checker.check(Set(Large, 1U, 2U) == D3D_OK, "a large cursor");
  world->ShowCursor(TRUE);
  world->SetCursorPosition(kPosition.x, kPosition.y, 0U);
  checker.check(world.present() == D3D_OK, "present with a cursor");

  world->Reset(&parameters);
  checker.check(world.present() == D3D_OK && world.present() == D3D_OK, "it is cleared");
}

auto run() -> int {
  test::Checker checker;
  test::present9::install();

  checkResetSizes(checker);
  checkInvalidParameters(checker);
  checkLosableResources(checker);
  checkOutOfMemory(checker);
  checkNoDepthBuffer(checker);
  checkDeferredSurface(checker);
  checkState(checker);
  checkExtended(checker);
  checkFullscreen(checker);
  checkFullscreenErrors(checker);
  checkDeviceLoss(checker);
  checkAdditional(checker);
  checkAdapterGroup(checker);
  checkCursor(checker);
  checker.check(test::present9::isClean(), "nothing is left behind");

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
