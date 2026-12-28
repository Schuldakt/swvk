/// @file swapchain_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Presents, resets and reads back buffers on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <d3d9/present_scene.hxx>
#include <d3d9/window.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/hidden_window.hxx>
#include <support/real_vulkan.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::HiddenWindow;
using test::present9::gameParameters;
using test::present9::Image;
using test::present9::kGameExtent;
using test::present9::Pattern;
using test::present9::Scene;
using test::present9::Vertex;
using test::real::RealDevice;

constexpr VkExtent2D kSmall = {.width = 640U, .height = 360U};
constexpr VkExtent2D kHd    = {.width = 1'280U, .height = 720U};

/// @brief Creates a device through the interface, as an application does
class Application {

  public:
    Application(test::Checker& checker, const RealDevice& real, D3DPRESENT_PARAMETERS& parameters)
        : m_interface(makeCom<D3D9InterfaceEx>(false, real.instance())) {
      const HRESULT Result = m_interface->CreateDevice(0U,
                                                       D3DDEVTYPE_HAL,
                                                       parameters.hDeviceWindow,
                                                       D3DCREATE_HARDWARE_VERTEXPROCESSING,
                                                       &parameters,
                                                       &m_device);
      checker.check(Result == D3D_OK && m_device != nullptr, "the device is created");
    }

    [[nodiscard]] auto operator->() const noexcept -> IDirect3DDevice9* { return m_device.ptr(); }

    [[nodiscard]] auto device() const noexcept -> IDirect3DDevice9& { return *m_device.ptr(); }

  private:
    Com<D3D9InterfaceEx>  m_interface;
    Com<IDirect3DDevice9> m_device;
};

/// @brief The game: many frames, then other sizes and sample counts, then the first ones again
void checkGame(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t     kFrames       = 300U;
  constexpr uint32t     kResetFrames  = 60U;
  constexpr uint32t     kInterval     = 50U;
  constexpr uint32t     kResetCompare = 20U;

  const HiddenWindow    Window(kGameExtent);
  D3DPRESENT_PARAMETERS parameters = gameParameters(Window.handle());
  const Application     App(checker, real, parameters);
  Scene                 scene(checker, App.device(), Window);

  scene.checkTargets(parameters);
  scene.checkBlack(kGameExtent);
  scene.run(kGameExtent, kFrames, kInterval);
  scene.checkTriangle(kGameExtent, true);

  struct Mode {
      VkExtent2D          extent;
      D3DMULTISAMPLE_TYPE samples;
  };

  for (const Mode& mode : {
        Mode{     .extent = kSmall,      .samples = D3DMULTISAMPLE_NONE},
        Mode{        .extent = kHd, .samples = D3DMULTISAMPLE_8_SAMPLES},
        Mode{        .extent = kHd, .samples = D3DMULTISAMPLE_2_SAMPLES},
        Mode{.extent = kGameExtent, .samples = D3DMULTISAMPLE_4_SAMPLES},
  }) {
    parameters = gameParameters(Window.handle(), mode.extent, mode.samples);
    scene.reset(parameters);
    scene.checkBlack(mode.extent);
    scene.run(mode.extent, kResetFrames, kResetCompare);
    scene.checkTriangle(mode.extent, mode.samples != D3DMULTISAMPLE_NONE);
  }
}

/// @brief A reset that fails, and the way out
void checkFailedReset(test::Checker& checker, const RealDevice& real) {
  const HiddenWindow     Window(kSmall);
  D3DPRESENT_PARAMETERS  parameters = gameParameters(Window.handle(), kSmall);
  const Application      App(checker, real, parameters);
  Scene                  scene(checker, App.device(), Window);
  Com<IDirect3DSurface9> held = scene.backBuffer();

  checker.check(App->Reset(&parameters) == D3DERR_INVALIDCALL, "a back buffer is still in use");
  checker.check(App->TestCooperativeLevel() == D3DERR_DEVICENOTRESET, "the device has to be reset");
  checker.check(App->Present(nullptr, nullptr, nullptr, nullptr) == D3DERR_DEVICELOST,
                "nothing is presented");

  held = nullptr;
  scene.reset(parameters);
  scene.run(kSmall, 4U, 2U);
}

/// @brief Swap effects with buffers that rotate, and a copy for the front buffer
void checkSwapEffects(test::Checker& checker, const RealDevice& real) {
  constexpr UINT        kMaxCount = 3U;

  const HiddenWindow    Window(kSmall);
  D3DPRESENT_PARAMETERS parameters = gameParameters(Window.handle(), kSmall, D3DMULTISAMPLE_NONE);
  const Application     App(checker, real, parameters);
  Scene                 scene(checker, App.device(), Window);

  for (UINT count = 1U; count <= kMaxCount; count++) {
    for (const D3DSWAPEFFECT Effect : {D3DSWAPEFFECT_FLIP, D3DSWAPEFFECT_DISCARD}) {
      if (Effect == D3DSWAPEFFECT_DISCARD && count == 1U) {
        continue;
      }

      parameters                 = gameParameters(Window.handle(), kSmall, D3DMULTISAMPLE_NONE);
      parameters.SwapEffect      = Effect;
      parameters.BackBufferCount = count;
      scene.reset(parameters);
      scene.checkRotation(kSmall, count);
    }
  }

  // The contents stay
  for (const D3DSWAPEFFECT Effect : {D3DSWAPEFFECT_COPY, D3DSWAPEFFECT_DISCARD}) {
    parameters            = gameParameters(Window.handle(), kSmall, D3DMULTISAMPLE_NONE);
    parameters.SwapEffect = Effect;
    scene.reset(parameters);

    const Pattern Frame(kSmall, 1U);
    const Image   Copy(App.device(), kSmall);
    Frame.fill(App.device(), scene.backBuffer().ptr());
    App->Present(nullptr, nullptr, nullptr, nullptr);
    App->GetRenderTargetData(scene.backBuffer().ptr(), Copy.surface());
    checker.check(Copy.read() == Frame.pixels(), "the back buffer keeps its contents");

    // The next one can get the same memory
    scene.reset(parameters);
    scene.checkBlack(kSmall);
  }
}

/// @brief The front buffer in other sizes and formats, at the place of the window
void checkFrontBuffer(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent2D  kLarge    = {.width = 800U, .height = 500U};
  constexpr POINT       kPosition = {.x = 100, .y = 60};
  constexpr POINT       kOutside  = {.x = -50, .y = -30};

  const HiddenWindow    Window(kSmall);
  D3DPRESENT_PARAMETERS parameters = gameParameters(Window.handle(), kSmall);
  const Application     App(checker, real, parameters);
  const Scene           Target(checker, App.device(), Window);
  const Pattern         Frame(kSmall, 1U);

  Frame.fill(App.device(), Target.backBuffer().ptr());
  App->Present(nullptr, nullptr, nullptr, nullptr);

  const dakt::vector<D3DCOLOR> Pixels = Frame.pixels();

  for (const POINT& position : {POINT{}, kPosition, kOutside}) {
    // Moves the window, which stays hidden
    ::SetWindowPos(Window.handle(),
                   nullptr,
                   position.x,
                   position.y,
                   0,
                   0,
                   SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    for (const VkExtent2D& extent : {
          kLarge, VkExtent2D{.width = 200U, .height = 100U}
    }) {
      const Image Screen(App.device(), extent);
      checker.check(App->GetFrontBufferData(0U, Screen.surface()) == D3D_OK, "other size");

      const dakt::vector<D3DCOLOR> Actual = Screen.read();
      usize                        wrong  = Actual.empty() ? 1U : 0U;

      for (usize i = 0U; i < Actual.size(); i++) {
        const auto X = static_cast<LONG>(i % extent.width) - position.x;
        const auto Y = static_cast<LONG>(i / extent.width) - position.y;
        const bool bInside =
          X >= 0 && Y >= 0 && dakt::cmp_less(X, kSmall.width) && dakt::cmp_less(Y, kSmall.height);
        const D3DCOLOR Expected =
          bInside ? Pixels[(static_cast<usize>(Y) * kSmall.width) + static_cast<usize>(X)] : 0U;
        wrong += Actual[i] != Expected ? 1U : 0U;
      }

      checker.check(wrong == 0U, "the front buffer is where the window is");
    }
  }

  // Formats that hold the same bits are copied, whatever the position of the window
  const Image Similar(App.device(), kSmall, D3DFMT_X8R8G8B8);
  checker.check(
    App->GetFrontBufferData(0U, Similar.surface()) == D3D_OK && Similar.read() == Pixels,
    "similar format");
}

/// @brief The front buffer of a multisampled back buffer has the edges that @c StretchRect gives
void checkFrontBufferEdges(test::Checker& checker, const RealDevice& real) {
  constexpr D3DCOLOR kBlack    = 0xFF00'0000U;
  constexpr D3DCOLOR kWhite    = 0xFFFF'FFFFU;
  // Half of the light, which is 128 where stored values are averaged
  constexpr D3DCOLOR    kLight = 0xFFBC'BCBCU;

  const HiddenWindow    Window(kSmall);
  D3DPRESENT_PARAMETERS parameters = gameParameters(Window.handle(), kSmall);
  const Application     App(checker, real, parameters);
  const Scene           Target(checker, App.device(), Window);

  const dakt::array     Triangle = {
   Vertex{                            .x = 0.0F,                              .y = 0.0F, .color = kWhite},
   Vertex{.x = static_cast<float>(kSmall.width),                              .y = 0.0F, .color = kWhite},
   Vertex{                            .x = 0.0F, .y = static_cast<float>(kSmall.height), .color = kWhite},
  };

  App->Clear(0U, nullptr, D3DCLEAR_TARGET, kBlack, 1.0F, 0U);
  App->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
  App->SetRenderState(D3DRS_LIGHTING, FALSE);
  App->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  App->SetFVF(Vertex::kFormat);
  checker.check(App->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1U, Triangle.data(), sizeof(Vertex))
                  == D3D_OK,
                "draw a triangle");

  Com<IDirect3DSurface9> resolved;
  App->CreateRenderTarget(kSmall.width,
                          kSmall.height,
                          D3DFMT_A8R8G8B8,
                          D3DMULTISAMPLE_NONE,
                          0U,
                          FALSE,
                          &resolved,
                          nullptr);
  App->StretchRect(Target.backBuffer().ptr(), nullptr, resolved.ptr(), nullptr, D3DTEXF_NONE);

  const Image Expected(App.device(), kSmall);
  App->GetRenderTargetData(resolved.ptr(), Expected.surface());
  const dakt::vector<D3DCOLOR> Pixels = Expected.read();
  checker.check(dakt::ranges::contains(Pixels, kLight), "edges with half of the light");

  // A format with the same bits is not placed where the window is
  const Image Front(App.device(), kSmall);
  App->Present(nullptr, nullptr, nullptr, nullptr);
  checker.check(App->GetFrontBufferData(0U, Front.surface()) == D3D_OK && Front.read() == Pixels,
                "the same edges in the front buffer");
}

/// @brief Parts of a window are presented without Vulkan
void checkPartialPresent(test::Checker& checker, const RealDevice& real) {
  constexpr RECT        kPart = {.left = 10, .top = 20, .right = 200, .bottom = 150};

  const HiddenWindow    Window(kSmall);
  D3DPRESENT_PARAMETERS parameters = gameParameters(Window.handle(), kSmall);
  const Application     App(checker, real, parameters);
  Scene                 scene(checker, App.device(), Window);

  for (const D3DMULTISAMPLE_TYPE Samples : {D3DMULTISAMPLE_4_SAMPLES, D3DMULTISAMPLE_NONE}) {
    parameters = gameParameters(Window.handle(), kSmall, Samples);
    scene.reset(parameters);
    scene.run(kSmall, 2U, 2U);
    checker.check(App->Present(nullptr, &kPart, nullptr, nullptr) == D3D_OK, "a part");
    checker.check(App->Present(&kPart, &kPart, nullptr, nullptr) == D3D_OK, "a part of both");
    scene.run(kSmall, 2U, 2U);
  }
}

/// @brief Counts what the window procedure tells a swap chain
class Owner final : public D3D9WindowOwner {

  public:
    int                activations = 0;

    [[nodiscard]] auto allowsWindowChanges() const -> bool override { return false; }
    [[nodiscard]] auto hasOtherHeads() const -> bool override { return false; }
    [[nodiscard]] auto getActiveRect() const -> RECT override { return {}; }

    void               notifyWindowActivated(HWND /*window*/, bool activated) override {
      activations += activated ? 1 : 0;
    }
};

constexpr UINT    kMessage = WM_APP + 1U;
constexpr LRESULT kAnswer  = 1'234;

auto CALLBACK applicationProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
  return message == kMessage ? kAnswer : ::DefWindowProcW(window, message, wparam, lparam);
}

/// @brief Enters and leaves full screen mode several times, as far as the window procedure goes
///
/// The driver of Nvidia puts a procedure of its own on top of ours, and leaves it there. With
/// upstream, the application then gets no messages in windowed mode, and the second time in full
/// screen mode ends with a stack overflow. Nothing is done to the window here.
void checkWindowProc(test::Checker& checker, const RealDevice& real) {
  constexpr int      kRounds = 3;

  const HiddenWindow Window(kSmall);
  Owner              owner;
  ::SetWindowLongPtrW(Window.handle(), GWLP_WNDPROC, dakt::bit_cast<LONG_PTR>(&applicationProc));

  for (int i = 0; i < kRounds; i++) {
    hookWindowProc(Window.handle(), owner);

    {
      D3DPRESENT_PARAMETERS parameters = gameParameters(Window.handle(), kSmall);
      const Application     App(checker, real, parameters);
      Scene                 scene(checker, App.device(), Window);
      scene.run(kSmall, 4U, 4U);

      ::SendMessageW(Window.handle(), WM_ACTIVATEAPP, TRUE, 0);
      checker.check(owner.activations == i + 1, "the swap chain is told");
      checker.check(::SendMessageW(Window.handle(), kMessage, 0U, 0) == kAnswer, "full screen");
      resetWindowProc(Window.handle());
      checker.check(::SendMessageW(Window.handle(), kMessage, 0U, 0) == kAnswer, "windowed");
    }

    checker.check(::SendMessageW(Window.handle(), kMessage, 0U, 0) == kAnswer, "no device");
  }
}

/// @brief A second swap chain with its own window, which goes away while the GPU is busy
void checkAdditional(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t     kRounds = 10U;

  const HiddenWindow    Window(kHd);
  const HiddenWindow    Second(kSmall);
  D3DPRESENT_PARAMETERS parameters = gameParameters(Window.handle(), kHd);
  const Application     App(checker, real, parameters);
  Scene                 scene(checker, App.device(), Window);

  for (uint32t i = 0U; i < kRounds; i++) {
    D3DPRESENT_PARAMETERS    other = gameParameters(Second.handle(), kSmall);
    Com<IDirect3DSwapChain9> additional;
    checker.check(App->CreateAdditionalSwapChain(&other, &additional) == D3D_OK,
                  "additional swap chain");

    Com<IDirect3DSurface9> back;
    additional->GetBackBuffer(0U, D3DBACKBUFFER_TYPE_MONO, &back);

    const Pattern Frame(kSmall, i);
    const Image   Front(App.device(), kSmall);
    Frame.fill(App.device(), back.ptr());
    checker.check(additional->Present(nullptr, nullptr, nullptr, nullptr, 0U) == D3D_OK,
                  "present the additional swap chain");
    App->GetFrontBufferData(0U, Front.surface());
    checker.check(Front.read() == Frame.pixels(), "the front buffer of what was presented last");

    scene.run(kHd, 2U, 2U);

    // A frame that the GPU has not finished
    Frame.fill(App.device(), back.ptr());
    additional->Present(nullptr, nullptr, nullptr, nullptr, 0U);
  }

  scene.reset(parameters);
  scene.run(kHd, 4U, 2U);
}

/// @brief Devices one after the other for the same window
void checkRepeatedly(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t  kDevices = 10U;
  const HiddenWindow Window(kHd);

  for (uint32t i = 0U; i < kDevices; i++) {
    D3DPRESENT_PARAMETERS parameters = gameParameters(Window.handle(), kHd);
    const Application     App(checker, real, parameters);
    Scene                 scene(checker, App.device(), Window);
    scene.run(kHd, 4U, 4U);
  }
}

void run(test::Checker& checker) {
  // With everything that the HUD can show, which draws on top of the frame
  for (const char* szHud : {"", "full"}) {
    ::SetEnvironmentVariableA("SWVK_HUD", szHud);

    test::real::forEachModel(checker, [&checker](RealDevice& real) -> void {
      for (const auto& check : {checkGame,
                                checkFailedReset,
                                checkSwapEffects,
                                checkFrontBuffer,
                                checkFrontBufferEdges,
                                checkPartialPresent,
                                checkWindowProc,
                                checkAdditional,
                                checkRepeatedly}) {
        check(checker, real);
        test::checkPresentMessages(checker, real);
      }
    });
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
