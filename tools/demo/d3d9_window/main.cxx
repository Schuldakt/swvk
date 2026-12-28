/// @file main.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shows an animated scene in a window with the built d3d9.dll
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <ratio>
#include <span>
#include <string>
#include <string_view>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <core/flags>
#include <d3d9/include.hxx>
#include <d3d9_window/bitmap.hxx>
#include <d3d9_window/options.hxx>
#include <d3d9_window/report.hxx>
#include <d3d9_window/scene.hxx>
#include <d3d9_window/window.hxx>
#include <util/library.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

namespace {

using Clock                  = dakt::chrono::steady_clock;

/// The sample counts that the key M goes through
constexpr auto kSampleCounts = dakt::to_array<uint32t>({0U, 2U, 4U, 8U});

/// What --reset-every goes through
struct Mode {
    Extent  size;
    uint32t samples  = 0U;
    bool    useVsync = false;
};

constexpr auto kModes = dakt::to_array<Mode>({
 {.size = {.width = 1'280U, .height = 720U}, .samples = 4U},
 {.size = {.width = 960U, .height = 540U}, .samples = 0U},
 {.size = {.width = 1'600U, .height = 900U}, .samples = 2U, .useVsync = true},
 {.size = {.width = 801U, .height = 601U}, .samples = 8U},
 {.size = {.width = 1'280U, .height = 720U}, .samples = 0U},
});

/// @brief Counts frames and measures their time
class FrameTimer {

  public:
    /// @returns The text for the title of the window, twice per second
    [[nodiscard]] auto nextFrame() -> dakt::optional<dakt::string> {
      constexpr dakt::chrono::milliseconds kInterval(500);

      m_frames                      += 1U;
      const Clock::duration Elapsed  = Clock::now() - m_start;

      if (Elapsed < kInterval) {
        return dakt::nullopt;
      }

      const double dSeconds = dakt::chrono::duration<double>(Elapsed).count();
      const auto   Frames   = static_cast<double>(m_frames);
      m_frames              = 0U;
      m_start               = Clock::now();
      return dakt::format(
        "{:.0f} FPS, {:.2f} ms", Frames / dSeconds, dSeconds * dakt::milli::den / Frames);
    }

  private:
    Clock::time_point m_start  = Clock::now();
    uint32t           m_frames = 0U;
};

/// @returns The path of a module that is loaded
[[nodiscard]] auto getModulePath(HMODULE module) -> dakt::filesystem::path {
  constexpr usize kMaxPath = 1'024U;
  dakt::wstring   result(kMaxPath, L'\0');
  result.resize(::GetModuleFileNameW(module, result.data(), DWORD{kMaxPath}));
  return result;
}

/// @returns The full path of the DLL to load
[[nodiscard]] auto findDll(const Options& options) -> dakt::filesystem::path {
  if (options.useSystemD3D9) {
    dakt::wstring directory(MAX_PATH, L'\0');
    directory.resize(::GetSystemDirectoryW(directory.data(), MAX_PATH));
    return dakt::filesystem::path(directory) / "d3d9.dll";
  }

  if (!options.dll.empty()) {
    return dakt::filesystem::absolute(options.dll);
  }

  const dakt::filesystem::path Beside = getModulePath(nullptr).parent_path() / "d3d9.dll";
  return dakt::filesystem::exists(Beside) ? Beside : dakt::filesystem::path(SWVK_DEMO_D3D9_DLL);
}

/// @brief The window, the device and the main loop
class Application {

  public:
    Application(Report& report, const Options& options)
        : m_report(&report)
        , m_options(&options)
        , m_window(options.size)
        , m_samples(options.samples)
        , m_vsync(options.useVsync) {}

    /// @brief Loads the DLL and creates the device
    /// @returns Whether there is something to show
    [[nodiscard]] auto initialize() -> bool {
      using Create                      = IDirect3D9*(WINAPI*)(UINT);

      const dakt::filesystem::path Path = findDll(*m_options);
      // It stays loaded until the program ends
      HMODULE Library                   = ::LoadLibraryW(Path.c_str());

      if (!m_report->require(Library != nullptr, "load d3d9.dll")) {
        return false;
      }

      const dakt::filesystem::path Loaded = getModulePath(Library);
      dakt::cout << "Loaded " << Loaded.string() << '\n';

      if (!m_report->require(dakt::filesystem::equivalent(Loaded, Path),
                             "load the d3d9.dll that was asked for")) {
        return false;
      }

      auto* pfnCreate = util::procAddress<Create>(Library, "Direct3DCreate9");

      if (!m_report->require(pfnCreate != nullptr, "find Direct3DCreate9")) {
        return false;
      }

      // The function has already counted the reference
      *&m_interface = pfnCreate(D3D_SDK_VERSION);
      return m_report->require(m_interface != nullptr, "Direct3DCreate9") && createDevice();
    }

    void run() {
      const Clock::time_point Start = Clock::now();
      FrameTimer              timer;

      while (handleCommands() && !isDone()) {
        if (!prepareFrame()) {
          constexpr DWORD kPause = 10U;
          ::Sleep(kPause);
          continue;
        }

        renderFrame(dakt::chrono::duration<float>(Clock::now() - Start).count());

        if (const auto Title = timer.nextFrame()) {
          showTitle(*Title);
        }
      }

      const double dSeconds = dakt::chrono::duration<double>(Clock::now() - Start).count();
      dakt::cout << dakt::format("{} frames in {:.1f} s, {} resets, {} failed calls\n",
                                 m_frame,
                                 dSeconds,
                                 m_resets,
                                 m_report->failures());
    }

  private:
    Report*               m_report;
    const Options*        m_options;
    Window                m_window;
    Com<IDirect3D9>       m_interface;
    Com<IDirect3DDevice9> m_device;
    /// Uses the device, so it has to be destroyed first
    dakt::unique_ptr<Scene> m_scene;

    /// Size of the back buffer
    Extent  m_extent;
    uint32t m_samples             = 0U;
    bool    m_vsync               = false;
    bool    m_hud                 = false;
    bool    m_fullscreen          = false;
    bool    m_borderless          = false;
    /// Whether the device needs a reset although the size is right
    bool               m_outdated = false;
    uint32t            m_frame    = 0U;
    uint32t            m_resets   = 0U;

    [[nodiscard]] auto isDone() const noexcept -> bool {
      return m_options->frames != 0U && m_frame == m_options->frames;
    }

    /// @returns The parameters that the game creates its device with, apart from the options
    [[nodiscard]] auto getParameters() const noexcept -> D3DPRESENT_PARAMETERS {
      return {
       .BackBufferWidth            = m_extent.width,
       .BackBufferHeight           = m_extent.height,
       .BackBufferFormat           = D3DFMT_A8R8G8B8,
       .BackBufferCount            = 1U,
       .MultiSampleType            = static_cast<D3DMULTISAMPLE_TYPE>(m_samples),
       .MultiSampleQuality         = 0U,
       .SwapEffect                 = D3DSWAPEFFECT_DISCARD,
       .hDeviceWindow              = m_window.handle(),
       .Windowed                   = m_fullscreen ? FALSE : TRUE,
       .EnableAutoDepthStencil     = TRUE,
       .AutoDepthStencilFormat     = D3DFMT_D24S8,
       .Flags                      = 0U,
       .FullScreen_RefreshRateInHz = 0U,
       .PresentationInterval =
         m_vsync ? DWORD{D3DPRESENT_INTERVAL_ONE} : DWORD{D3DPRESENT_INTERVAL_IMMEDIATE},
      };
    }

    [[nodiscard]] auto createDevice() -> bool {
      if (!m_fullscreen) {
        m_extent = m_window.clientSize();
      }

      D3DPRESENT_PARAMETERS parameters = getParameters();

      if (!m_report->check(m_interface->CreateDevice(D3DADAPTER_DEFAULT,
                                                     D3DDEVTYPE_HAL,
                                                     m_window.handle(),
                                                     D3DCREATE_HARDWARE_VERTEXPROCESSING,
                                                     &parameters,
                                                     &m_device),
                           "CreateDevice")) {
        return false;
      }

      m_scene = dakt::make_unique<Scene>(*m_report, *m_device.ptr());
      return true;
    }

    /// @returns Whether the device can be used again
    auto reset() -> bool {
      D3DPRESENT_PARAMETERS parameters = getParameters();
      m_scene->releaseTargets();
      m_outdated = !m_report->check(m_device->Reset(&parameters), "Reset");

      if (m_outdated) {
        return false;
      }

      m_resets += 1U;
      m_scene->createTargets();
      return true;
    }

    /// @brief Does what the user asked for since the last frame
    /// @returns Whether the demo goes on
    [[nodiscard]] auto handleCommands() -> bool {
      const dakt::Flags<Command> Commands = m_window.processMessages();

      if (Commands.test(Command::kToggleVsync)) {
        m_vsync    = !m_vsync;
        m_outdated = true;
      }

      if (Commands.test(Command::kNextSampleCount)) {
        selectNextSampleCount();
      }

      if (Commands.test(Command::kToggleBorderless) && !m_fullscreen) {
        toggleBorderless();
      }

      if (Commands.test(Command::kToggleFullscreen)) {
        toggleFullscreen();
      }

      return !Commands.test(Command::kQuit) && (!Commands.test(Command::kToggleHud) || toggleHud());
    }

    void selectNextSampleCount() {
      const auto Current =
        dakt::ranges::distance(kSampleCounts.begin(), dakt::ranges::find(kSampleCounts, m_samples));

      for (usize i = 1U; i <= kSampleCounts.size(); i++) {
        const uint32t Samples =
          kSampleCounts[(static_cast<usize>(Current) + i) % kSampleCounts.size()];

        if (isSupported(Samples)) {
          m_samples  = Samples;
          m_outdated = true;
          return;
        }
      }
    }

    [[nodiscard]] auto isSupported(uint32t samples) const -> bool {
      return dakt::ranges::all_of(dakt::to_array<D3DFORMAT>({D3DFMT_A8R8G8B8, D3DFMT_D24S8}),
                                  [this, samples](D3DFORMAT format) -> bool {
                                    return SUCCEEDED(m_interface->CheckDeviceMultiSampleType(
                                      D3DADAPTER_DEFAULT,
                                      D3DDEVTYPE_HAL,
                                      format,
                                      TRUE,
                                      static_cast<D3DMULTISAMPLE_TYPE>(samples),
                                      nullptr));
                                  });
    }

    /// @brief Creates the device again, since the HUD is set up together with it
    /// @returns Whether there is a device
    [[nodiscard]] auto toggleHud() -> bool {
      m_hud = !m_hud;
      ::SetEnvironmentVariableW(L"SWVK_HUD",
                                m_hud ? L"version,devinfo,api,fps,frametimes,submissions,"
                                        L"drawcalls,pipelines,memory,compiler"
                                      : nullptr);
      m_scene  = nullptr;
      m_device = nullptr;
      return createDevice();
    }

    void toggleBorderless() {
      m_borderless = !m_borderless;

      // The size of the window changes, which resets the device
      if (m_borderless) {
        m_window.savePlacement();
        m_window.coverMonitor();
      } else {
        m_window.restorePlacement();
      }
    }

    /// @brief Enters exclusive full screen mode with the current display mode, or leaves it
    void toggleFullscreen() {
      if (m_fullscreen) {
        m_fullscreen = false;
        // The window still covers the monitor, so this is the size of a borderless window
        reset();
        m_window.restorePlacement();
        return;
      }

      D3DDISPLAYMODE mode = {};

      if (!m_report->check(m_interface->GetAdapterDisplayMode(D3DADAPTER_DEFAULT, &mode),
                           "GetAdapterDisplayMode")) {
        return;
      }

      if (!m_borderless) {
        m_window.savePlacement();
      }

      m_borderless = false;
      m_fullscreen = true;
      m_extent     = {.width = mode.Width, .height = mode.Height};
      reset();
    }

    /// @brief Resets the device if the window, an option or another program requires it
    /// @returns Whether a frame can be drawn now
    [[nodiscard]] auto prepareFrame() -> bool {
      if (m_options->resetEvery != 0U && m_frame != 0U && m_frame % m_options->resetEvery == 0U) {
        const Mode& Next = dakt::span(kModes)[(m_frame / m_options->resetEvery) % kModes.size()];
        m_window.setClientSize(Next.size);
        m_samples  = Next.samples;
        m_vsync    = Next.useVsync;
        m_outdated = true;
      }

      if (m_window.isSizing()) {
        return false;
      }

      if (!m_fullscreen) {
        const Extent Size = m_window.clientSize();

        if (Size.width == 0U || Size.height == 0U) {
          return false;
        }

        m_outdated = m_outdated || Size != m_extent;
        m_extent   = Size;
      }

      const HRESULT State = m_device->TestCooperativeLevel();

      // Another program has the screen
      if (State == D3DERR_DEVICELOST) {
        return false;
      }

      return (State == D3D_OK && !m_outdated) || reset();
    }

    void renderFrame(float seconds) {
      constexpr float kFramesPerSecond = 60.0F;

      // Runs with a number of frames can be compared with each other
      const float fTime =
        m_options->frames != 0U ? static_cast<float>(m_frame) / kFramesPerSecond : seconds;

      m_scene->render(fTime, m_extent);
      m_frame += 1U;

      if (isDone() && !m_options->screenshot.empty()) {
        saveBackBuffer(*m_report, *m_device.ptr(), m_options->screenshot);
      }

      const HRESULT Result = m_device->Present(nullptr, nullptr, nullptr, nullptr);

      // Happens when the user leaves full screen mode, and prepareFrame() takes care of it
      if (Result != D3DERR_DEVICELOST) {
        m_report->check(Result, "Present");
      }

      if (isDone() && !m_options->windowShot.empty()) {
        // Until the desktop shows the frame
        constexpr DWORD kPause = 250U;
        ::Sleep(kPause);
        saveWindow(*m_report, m_window.handle(), m_options->windowShot);
      }
    }

    void showTitle(const dakt::string& speed) const {
      const dakt::string Title = dakt::format("{} D3D9 demo - {} - {}x{}, {}x MSAA, vsync {}",
                                              m_options->useSystemD3D9 ? "Microsoft" : "SWVK",
                                              speed,
                                              m_extent.width,
                                              m_extent.height,
                                              m_samples,
                                              m_vsync ? "on" : "off");
      ::SetWindowTextA(m_window.handle(), Title.c_str());
    }
};

[[nodiscard]] auto run(dakt::span<const char* const> arguments) -> int {
  const dakt::optional<Options> Parsed = parseOptions(arguments);

  if (!Parsed) {
    dakt::cerr << kHelp;
    return EXIT_FAILURE;
  }

  if (Parsed->frames == 0U) {
    dakt::cout << kHelp;
  }

  // Pixels of the window are pixels of the screen
  ::SetProcessDPIAware();

  Report report;

  {
    Application application(report, *Parsed);

    if (application.initialize()) {
      application.run();
    }
  }

  return report.failures() == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK

auto main(int argc, char** argv) -> int {
  try {
    const dakt::span<const char* const> Arguments(argv, static_cast<usize>(argc));
    return dakt::swvk::demo::run(Arguments.subspan(1U));
  } catch (const dakt::exception& error) {
    dakt::fputs(error.what(), stderr);
  } catch (...) {
    dakt::fputs("Unknown error", stderr);
  }

  return EXIT_FAILURE;
}
