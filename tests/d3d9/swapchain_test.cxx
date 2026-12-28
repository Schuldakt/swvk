/// @file swapchain_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks back buffers, presenting and the queries of swap chains on the fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/include.hxx>
#include <d3d9/swapchain.hxx>
#include <d3d9/swapchain_setup.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_presenter.hxx>
#include <support/hidden_window.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/stats.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace display   = test::display;
namespace presenter = test::fake::presenter;
using test::present9::World;
using test::present9::zeroed;

/// @returns The image of a back buffer, which tells the buffers apart when they rotate
auto imageOf(const World& world, UINT index) -> const D3D9CommonTexture* {
  return getSurface(world.backBuffer(index).ptr())->getCommonTexture();
}

/// @brief Waits until everything that was presented has reached the driver
auto countPresents(const World& world) -> usize {
  world->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  world->getSwvkDevice()->waitForIdle();
  const auto Lock = presenter::lock();
  return presenter::state().presents.size();
}

/// @returns The present mode of the last frame
auto lastMode(const World& world) -> VkPresentModeKHR {
  dakt::ignore    = countPresents(world);
  const auto Lock = presenter::lock();
  return presenter::state().swapchains.back()->info.presentMode;
}

void checkCreation(test::Checker& checker) {
  {
    World                 world;
    D3DPRESENT_PARAMETERS parameters = world.parameters();
    checker.check(world.create(&parameters) == D3D_OK, "the parameters of the game");

    const D3D9CommonTexture* pImage = imageOf(world, 0U);
    checker.check(pImage->desc().isBackBuffer
                    && pImage->desc().multiSample
                    == D3DMULTISAMPLE_4_SAMPLES
                    && pImage->getImage()->info().sampleCount
                    == VK_SAMPLE_COUNT_4_BIT,
                  "a multisampled back buffer");
    checker.check(world->getLosableCounter() == 2U, "back buffer and depth buffer block a reset");

    Com<IDirect3DSwapChain9>     container;
    Com<IDirect3DDevice9>        device;
    const Com<IDirect3DSurface9> Back = world.backBuffer();
    checker.check(Back->GetContainer(__uuidof(IDirect3DSwapChain9),
                                     static_cast<void**>(static_cast<void*>(&container)))
                    == S_OK
                    && container
                    == world.swapChain(),
                  "the swap chain is the container");
    checker.check(container->GetDevice(&device)
                    == D3D_OK
                    && device
                    == static_cast<IDirect3DDevice9*>(world.device()),
                  "the device of the swap chain");

    checker.check(world.present() == D3D_OK && countPresents(world) == 1U, "a frame");
    checker.check(presenter::state().surfaces.size()
                    == 1U
                    && presenter::state().surfaces.front()->window
                    == world.window(),
                  "the surface of the window");
  }

  checker.check(test::present9::isClean(), "nothing is left behind");
}

/// @brief What the application may leave open
void checkNormalization(test::Checker& checker) {
  World                 world;
  D3DPRESENT_PARAMETERS parameters  = world.parameters();
  auto                  ofSwapChain = zeroed<D3DPRESENT_PARAMETERS>();
  parameters.BackBufferWidth        = 0U;
  parameters.BackBufferHeight       = 0U;
  parameters.BackBufferCount        = 0U;
  parameters.BackBufferFormat       = D3DFMT_UNKNOWN;
  parameters.hDeviceWindow          = nullptr;

  checker.check(world.create(&parameters) == D3D_OK, "open parameters");
  checker.check(parameters.BackBufferWidth
                  == display::kWindowSize.width
                  && parameters.BackBufferHeight
                  == display::kWindowSize.height,
                "size of the window");
  checker.check(parameters.BackBufferCount == 1U, "one back buffer");
  checker.check(parameters.BackBufferFormat == D3DFMT_X8R8G8B8, "default format");
  checker.check(parameters.hDeviceWindow == world.window(), "the focus window");

  checker.check(world.swapChain()->GetPresentParameters(&ofSwapChain)
                  == D3D_OK
                  && ofSwapChain.BackBufferWidth
                  == parameters.BackBufferWidth
                  && ofSwapChain.hDeviceWindow
                  == parameters.hDeviceWindow,
                "the swap chain reports the same");
  checker.check(world.swapChain()->GetPresentParameters(nullptr) == D3DERR_INVALIDCALL,
                "no output");

  // Only one dimension is open
  constexpr UINT kWidth       = 320U;
  parameters                  = world.parameters();
  parameters.BackBufferWidth  = kWidth;
  parameters.BackBufferHeight = 0U;
  checker.check(world->Reset(&parameters)
                  == D3D_OK
                  && parameters.BackBufferWidth
                  == kWidth
                  && parameters.BackBufferHeight
                  == display::kWindowSize.height,
                "height of the window");

  ::SetEnvironmentVariableA("SWVK_FORCE_WINDOWED", "1");
  parameters = world.fullscreenParameters();
  checker.check(world->Reset(&parameters)
                  == D3D_OK
                  && parameters.Windowed
                  == TRUE
                  && display::takeLog().empty(),
                "full screen mode is not entered");
  ::SetEnvironmentVariableA("SWVK_FORCE_WINDOWED", nullptr);
}

/// @brief Presents once, and then until every buffer is back where it was
void checkRotation(test::Checker& checker, const World& world, UINT count, bool rotates) {
  dakt::vector<const D3D9CommonTexture*> before;
  dakt::vector<Com<IDirect3DSurface9>>   surfaces;

  for (UINT i = 0U; i < count; i++) {
    before.push_back(imageOf(world, i));
    surfaces.push_back(world.backBuffer(i));
  }

  checker.check(world.present() == D3D_OK, "present");

  for (UINT i = 0U; i < count; i++) {
    const D3D9CommonTexture* pImage = imageOf(world, i);
    checker.check(world.backBuffer(i) == surfaces[i], "the surfaces stay");

    if (!rotates) {
      checker.check(pImage == before[i], "nothing moves");
    } else if (i + 1U < count) {
      checker.check(pImage == before[i + 1U], "the next one moves up");
    } else {
      checker.check(!dakt::ranges::contains(before, pImage), "the old front buffer");
    }
  }

  // One more than there are back buffers, with the front buffer
  for (UINT i = 0U; i < count; i++) {
    dakt::ignore = world.present();
  }

  checker.check(imageOf(world, 0U) == before[0U] && imageOf(world, count - 1U) == before.back(),
                "all around");
}

/// @brief Which back buffers there are, and how they move
void checkSwapEffects(test::Checker& checker) {
  struct Case {
      D3DSWAPEFFECT effect;
      UINT          count;
      bool          rotates;
  };

  constexpr auto kCases = dakt::to_array<Case>({
   {.effect = D3DSWAPEFFECT_DISCARD, .count = 1U, .rotates = false},
   {.effect = D3DSWAPEFFECT_DISCARD, .count = 2U,  .rotates = true},
   {.effect = D3DSWAPEFFECT_DISCARD, .count = 3U,  .rotates = true},
   {   .effect = D3DSWAPEFFECT_FLIP, .count = 1U,  .rotates = true},
   {   .effect = D3DSWAPEFFECT_FLIP, .count = 2U,  .rotates = true},
   {   .effect = D3DSWAPEFFECT_FLIP, .count = 3U,  .rotates = true},
   {   .effect = D3DSWAPEFFECT_COPY, .count = 1U, .rotates = false},
  });

  for (const char* szConfig : {"", "d3d9.extraFrontbuffer = True"}) {
    World world(szConfig);
    world.create();
    const bool bExtra = !dakt::string_view(szConfig).empty();

    for (const Case& test : kCases) {
      D3DPRESENT_PARAMETERS parameters  = world.parameters();
      parameters.SwapEffect             = test.effect;
      parameters.BackBufferCount        = test.count;
      parameters.EnableAutoDepthStencil = FALSE;
      checker.check(world->Reset(&parameters) == D3D_OK, "reset");
      checker.check(world->getLosableCounter() == test.count + (test.rotates || bExtra ? 1U : 0U),
                    "number of buffers");
      checkRotation(checker, world, test.count, test.rotates);
    }
  }
}

void checkArguments(test::Checker& checker) {
  constexpr UINT kSize = 64U;

  World          world;
  world.create();

  auto* pUnchanged = dakt::bit_cast<IDirect3DSurface9*>(uintptrt{1U});
  auto* pSurface   = pUnchanged;

  checker.check(world->GetBackBuffer(0U, 0U, D3DBACKBUFFER_TYPE_MONO, nullptr)
                  == D3DERR_INVALIDCALL,
                "no output");
  checker.check(world->GetBackBuffer(0U, 1U, D3DBACKBUFFER_TYPE_MONO, &pSurface)
                  == D3DERR_INVALIDCALL
                  && pSurface
                  == nullptr,
                "a back buffer that does not exist");
  checker.check(world->GetBackBuffer(1U, 0U, D3DBACKBUFFER_TYPE_MONO, &pSurface)
                  == D3DERR_INVALIDCALL,
                "a swap chain that does not exist");

  IDirect3DSwapChain9* pSwapChain = nullptr;
  checker.check(world->GetSwapChain(0U, nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(world->GetSwapChain(1U, &pSwapChain) == D3DERR_INVALIDCALL, "no second one");
  checker.check(world->GetNumberOfSwapChains() == 1U, "only the implicit one");

  Com<IUnknown> unknown;
  void**        ppUnknown = static_cast<void**>(static_cast<void*>(&unknown));
  checker.check(world.swapChain()->QueryInterface(__uuidof(IUnknown), nullptr) == E_POINTER,
                "no output");
  checker.check(world.swapChain()->QueryInterface(__uuidof(IDirect3DSwapChain9Ex), ppUnknown)
                  == E_NOINTERFACE,
                "only an Ex device has it");

  // The front buffer only goes to system memory
  Com<IDirect3DSurface9> target;
  Com<IDirect3DSurface9> system;
  Com<IDirect3DSurface9> compressed;
  world->CreateRenderTarget(
    kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0U, FALSE, &target, nullptr);
  world->CreateOffscreenPlainSurface(
    kSize, kSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &system, nullptr);
  world->CreateOffscreenPlainSurface(
    kSize, kSize, D3DFMT_DXT1, D3DPOOL_SYSTEMMEM, &compressed, nullptr);

  checker.check(world->GetFrontBufferData(0U, nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(world->GetFrontBufferData(1U, system.ptr()) == D3DERR_INVALIDCALL, "no swap chain");
  checker.check(world->GetFrontBufferData(0U, target.ptr()) == D3DERR_INVALIDCALL, "wrong pool");
  checker.check(world->GetFrontBufferData(0U, compressed.ptr()) == D3DERR_INVALIDCALL,
                "a format that cannot be drawn to");
  checker.check(world->GetFrontBufferData(0U, system.ptr()) == D3D_OK, "system memory");
}

void checkIntervals(test::Checker& checker) {
  struct Case {
      UINT             interval;
      DWORD            flags;
      VkPresentModeKHR mode;
  };

  constexpr auto kCases = dakt::to_array<Case>({
   {  .interval = D3DPRESENT_INTERVAL_DEFAULT,.flags = 0U,.mode = VK_PRESENT_MODE_FIFO_KHR                                                           },
   {      .interval = D3DPRESENT_INTERVAL_ONE, .flags = 0U,      .mode = VK_PRESENT_MODE_FIFO_KHR},
   {.interval = D3DPRESENT_INTERVAL_IMMEDIATE, .flags = 0U, .mode = VK_PRESENT_MODE_IMMEDIATE_KHR},
   {      .interval = D3DPRESENT_INTERVAL_ONE,
    .flags    = D3DPRESENT_FORCEIMMEDIATE,
    .mode     = VK_PRESENT_MODE_IMMEDIATE_KHR                                                    },
  });

  for (const char* szConfig : {"", "d3d9.presentInterval = 1", "d3d9.presentInterval = 0"}) {
    World                   world(szConfig);
    const dakt::string_view Config(szConfig);
    world.create();

    for (const Case& test : kCases) {
      D3DPRESENT_PARAMETERS parameters = world.parameters();
      parameters.PresentationInterval  = test.interval;
      checker.check(world->Reset(&parameters) == D3D_OK, "reset");
      checker.check(world->PresentEx(nullptr, nullptr, nullptr, nullptr, test.flags) == D3D_OK,
                    "present");

      VkPresentModeKHR expected = test.mode;

      if (!Config.empty()) {
        expected = Config.ends_with('1') ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
      }

      checker.check(lastMode(world) == expected, "present mode");
    }
  }
}

/// @brief The rest of a frame and the copy to the window are one submission if nothing waits for
/// the display
void checkSubmissions(test::Checker& checker) {
  World world;
  world.create();

  const auto CountOfFrame = [&world](UINT interval) -> uint64t {
    const auto Count = [&world] -> uint64t {
      dakt::ignore = countPresents(world);
      return world->getSwvkDevice()->getStatCounters().getCtr(SwvkStatCounter::kQueueSubmitCount);
    };

    D3DPRESENT_PARAMETERS parameters = world.parameters();
    parameters.PresentationInterval  = interval;
    dakt::ignore                     = world->Reset(&parameters);

    // The first one creates the Vulkan swap chain
    dakt::ignore                     = world.present();
    const uint64t Before             = Count();
    dakt::ignore                     = world.present();
    return Count() - Before;
  };

  checker.check(CountOfFrame(D3DPRESENT_INTERVAL_IMMEDIATE) == 1U, "one submission");
  checker.check(CountOfFrame(D3DPRESENT_INTERVAL_ONE) == 2U,
                "the frame does not wait for the display");
}

/// @brief Windows of other sizes, other windows, and parts of a window
void checkWindows(test::Checker& checker) {
  const test::HiddenWindow Other({.width = 64U, .height = 64U});

  World                    world;
  D3DPRESENT_PARAMETERS    parameters = world.parameters();
  parameters.MultiSampleType          = D3DMULTISAMPLE_NONE;
  world.create(&parameters);

  checker.check(world->Present(nullptr, nullptr, Other.handle(), nullptr) == D3D_OK,
                "another window");
  checker.check(countPresents(world) == 1U && presenter::state().surfacesCreated == 2,
                "it gets a surface of its own");
  checker.check(world.present()
                  == D3D_OK
                  && world->Present(nullptr, nullptr, Other.handle(), nullptr)
                  == D3D_OK
                  && countPresents(world)
                  == 3U
                  && presenter::state().surfacesCreated
                  == 2,
                "both surfaces stay");

  // A part of the window goes through GDI, everything else does not
  const RECT Part  = {.left = 10, .top = 10, .right = 50, .bottom = 50};
  const RECT Whole = {
   .left   = 0,
   .top    = 0,
   .right  = static_cast<LONG>(display::kWindowSize.width),
   .bottom = static_cast<LONG>(display::kWindowSize.height),
  };
  checker.check(world->Present(nullptr, &Part, nullptr, nullptr) == D3D_OK, "a part of the window");
  checker.check(countPresents(world) == 3U, "nothing is presented by the driver");
  checker.check(
    world->Present(&Part, &Whole, nullptr, nullptr) == D3D_OK && countPresents(world) == 4U,
    "a part of the back buffer");

  // A multisampled back buffer is resolved for GDI, and the application cannot lock it
  D3DLOCKED_RECT locked = {};
  checker.check(world.backBuffer()->LockRect(&locked, nullptr, 0U)
                  == D3D_OK
                  && world.backBuffer()->UnlockRect()
                  == D3D_OK,
                "lock the back buffer");
  parameters = world.parameters();
  world->Reset(&parameters);
  checker.check(world.backBuffer()->LockRect(&locked, nullptr, 0U) == D3DERR_INVALIDCALL,
                "lock a multisampled back buffer");
  checker.check(world->Present(nullptr, &Part, nullptr, nullptr) == D3D_OK,
                "a part of the window from a multisampled back buffer");
  checker.check(world->getLosableCounter() == 2U, "the copy is gone");

  // No swap chain can be created for a minimized window
  presenter::state().capabilities.currentExtent = {};
  display::state().windowSize                   = {};
  const usize Before                            = countPresents(world);
  parameters                                    = world.parameters();
  world->Reset(&parameters);
  const test::HiddenWindow Minimized({.width = 64U, .height = 64U});
  checker.check(world->Present(nullptr, nullptr, Minimized.handle(), nullptr)
                  == D3D_OK
                  && countPresents(world)
                  == Before,
                "a minimized window");
}

void checkFrameLatency(test::Checker& checker) {
  struct Case {
      UINT    value;
      HRESULT result;
      UINT    latency;
  };

  World world("", true);
  world.create();

  UINT latency = 0U;
  checker.check(world->GetMaximumFrameLatency(nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(world->GetMaximumFrameLatency(&latency) == D3D_OK && latency == 3U, "default");

  constexpr auto kCases = dakt::to_array<Case>({
   { .value = 1U,             .result = D3D_OK,  .latency = 1U},
   {.value = 20U,             .result = D3D_OK, .latency = 20U},
   {.value = 30U,             .result = D3D_OK, .latency = 20U},
   {.value = 31U, .result = D3DERR_INVALIDCALL, .latency = 20U},
   { .value = 0U,             .result = D3D_OK,  .latency = 3U},
  });

  for (const Case& test : kCases) {
    checker.check(world->SetMaximumFrameLatency(test.value) == test.result, "set");
    world->GetMaximumFrameLatency(&latency);
    checker.check(latency == test.latency, "get");
    checker.check(world.present() == D3D_OK, "present");
  }
}

void checkDisplayMode(test::Checker& checker) {
  constexpr UINT     kRefreshRate = 144U;

  World              world("", true);
  D3DDISPLAYMODE     mode     = {};
  D3DDISPLAYMODEEX   modeEx   = {};
  D3DDISPLAYROTATION rotation = D3DDISPLAYROTATION_90;
  D3DRASTER_STATUS   raster   = {};
  world.create();

  checker.check(world->GetDisplayMode(0U, nullptr)
                  == D3DERR_INVALIDCALL
                  && world->GetDisplayMode(1U, &mode)
                  == D3DERR_INVALIDCALL,
                "wrong arguments");
  checker.check(world->GetDisplayMode(0U, &mode)
                  == D3D_OK
                  && mode.Width
                  == display::kDesktop.width
                  && mode.Height
                  == display::kDesktop.height
                  && mode.RefreshRate
                  == kRefreshRate
                  && mode.Format
                  == D3DFMT_X8R8G8B8,
                "display mode");

  checker.check(world->GetDisplayModeEx(0U, nullptr, nullptr)
                  == D3DERR_INVALIDCALL
                  && world->GetDisplayModeEx(0U, &modeEx, nullptr)
                  == D3DERR_INVALIDCALL,
                "no output, and a structure without its size");
  modeEx.Size = sizeof(modeEx);
  checker.check(world->GetDisplayModeEx(0U, &modeEx, &rotation)
                  == D3D_OK
                  && modeEx.Width
                  == display::kDesktop.width
                  && rotation
                  == D3DDISPLAYROTATION_IDENTITY,
                "extended display mode");

  checker.check(world->GetRasterStatus(0U, nullptr)
                  == D3DERR_INVALIDCALL
                  && world->GetRasterStatus(1U, &raster)
                  == D3DERR_INVALIDCALL
                  && world->GetRasterStatus(0U, &raster)
                  == D3D_OK,
                "raster status");

  // The mode of the desktop stands in for the current one
  display::state().failQuery = true;
  checker.check(world->GetDisplayMode(0U, &mode) == D3D_OK && mode.RefreshRate == kRefreshRate,
                "the system does not know the current mode");

  display::monitors().count = 0U;
  mode.Width                = 1U;
  checker.check(world->GetDisplayMode(0U, &mode)
                  == D3DERR_INVALIDCALL
                  && mode.Width
                  == 0U
                  && world->GetRasterStatus(0U, &raster)
                  == D3DERR_INVALIDCALL,
                "there is no monitor");

  UINT            count = 1U;
  D3DPRESENTSTATS stats = {};
  stats.PresentCount    = 1U;
  const auto* pExtended =
    dynamic_cast<IDirect3DSwapChain9Ex*>(static_cast<IUnknown*>(world.swapChain().ptr()));
  checker.check(pExtended != nullptr, "extended interface");
  Com<IDirect3DSwapChain9Ex> extended;
  world.swapChain()->QueryInterface(__uuidof(IDirect3DSwapChain9Ex),
                                    static_cast<void**>(static_cast<void*>(&extended)));
  checker.check(extended->GetLastPresentCount(&count) == D3D_OK && count == 0U, "stub");
  checker.check(extended->GetPresentStats(&stats) == D3D_OK && stats.PresentCount == 0U, "stub");
  checker.check(
    world->WaitForVBlank(0U) == D3D_OK && world->WaitForVBlank(1U) == D3DERR_INVALIDCALL, "stub");
}

/// @brief The line has to go from the top to the bottom once for each refresh, for any mode
void checkRasterStatus(test::Checker& checker) {
  using Time               = HighResolutionClock::time_point;
  constexpr int64t kSecond = 1'000'000'000;
  constexpr int64t kStart  = 987'654'321'000;
  constexpr int64t kSteps  = 5'000;
  constexpr UINT   kBlank  = 20U;

  for (const UINT uiHeight : {480U, 1'440U, 2'160U, 4'320U}) {
    for (const UINT uiRate : {0U, 1U, 24U, 60U, 144U, 480U, 1'000U}) {
      D3DDISPLAYMODEEX mode = {};
      mode.Height           = uiHeight;
      mode.RefreshRate      = uiRate;

      const int64t Frame    = kSecond / int64t{uiRate > 1U ? uiRate : 60U};
      const int64t First    = kStart / Frame * Frame;
      bool         isRight  = true;

      for (int64t i = 0; i < kSteps; i++) {
        const int64t           Offset = Frame * i / kSteps;
        const D3DRASTER_STATUS Status = D3D9SwapChainEx::computeRasterStatus(
          mode, Time(dakt::chrono::nanoseconds(First + Offset)));

        const auto Line = static_cast<UINT>(Offset * int64t{uiHeight + kBlank} / Frame);
        isRight         = isRight
                          && (Status.InVBlank != FALSE)
                          == (Line >= uiHeight)
                          && Status.ScanLine
                          == (Line >= uiHeight ? 0U : Line);
      }

      checker.check(isRight, "position of the beam");
    }
  }
}

void checkGammaRamp(test::Checker& checker) {
  constexpr uint32t kMax = 0xFFFFU;
  constexpr WORD    kKey = 0x1234U;

  World             world;
  world.create();

  D3DGAMMARAMP ramp   = {};
  D3DGAMMARAMP actual = {};
  world->GetGammaRamp(0U, &ramp);
  const dakt::span<WORD, 256U> Red(ramp.red);

  bool                         isIdentity = true;

  for (uint32t i = 0U; i < Red.size(); i++) {
    const auto Value = static_cast<WORD>(usize{i} * kMax / (Red.size() - 1U));
    isIdentity       = isIdentity
                       && Red[i]
                       == Value
                       && dakt::span(ramp.green)[i]
                       == Value
                       && dakt::span(ramp.blue)[i]
                       == Value;
  }

  checker.check(isIdentity, "a new swap chain has no gamma ramp");

  Red[1U] = kKey;
  world->SetGammaRamp(0U, 0U, &ramp);
  world->GetGammaRamp(0U, &actual);
  checker.check(dakt::span(actual.red)[1U] == Red[0U + 1U], "one color is still valid");

  // Flat, falling, and with a jump
  D3DGAMMARAMP invalid = {};
  world->SetGammaRamp(0U, 0U, &invalid);
  dakt::span(invalid.red).back()   = 1U;
  dakt::span(invalid.green)[2U]    = 2U;
  dakt::span(invalid.green).back() = 1U;
  dakt::span(invalid.blue).back()  = WORD{kMax};
  dakt::span(invalid.red)[2U]      = 2U;
  world->SetGammaRamp(0U, 0U, &invalid);
  world->SetGammaRamp(0U, 0U, nullptr);
  world->SetGammaRamp(1U, 0U, &invalid);
  world->GetGammaRamp(0U, nullptr);
  world->GetGammaRamp(1U, &invalid);
  world->GetGammaRamp(0U, &actual);
  checker.check(dakt::span(actual.red)[1U] == kKey, "invalid ramps are ignored");
}

auto run() -> int {
  test::Checker checker;
  test::present9::install();

  checkCreation(checker);
  checkNormalization(checker);
  checkSwapEffects(checker);
  checkArguments(checker);
  checkIntervals(checker);
  checkSubmissions(checker);
  checkWindows(checker);
  checkFrameLatency(checker);
  checkDisplayMode(checker);
  checkRasterStatus(checker);
  checkGammaRamp(checker);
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
