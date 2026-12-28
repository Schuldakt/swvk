/// @file dll_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Loads the built d3d9.dll as the game does and goes through the game's first calls
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface_queries.hxx>
#include <d3d9/present_scene.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/hidden_window.hxx>
#include <support/real_vulkan.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>
#include <wsi/monitor.hxx>

// This program does not link against the DLL or the system's d3d9.dll. The part of the backend that
// the test helpers need is a copy of its own, with its own logger.

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance(dakt::string_view{});

namespace {

constexpr auto kDevice  = D3DDEVTYPE_HAL;
constexpr auto kDisplay = D3DFMT_X8R8G8B8;

struct Export {
    const char* name    = nullptr;
    uint16t     ordinal = 0U;
};

/// What DXVK exports in a 64-bit build
constexpr auto kExports = dakt::to_array<Export>({
 {                                   .name = nullptr,     .ordinal = 16U},
 {                     .name = "Direct3DCreate9On12",     .ordinal = 20U},
 {                   .name = "Direct3DCreate9On12Ex",     .ordinal = 21U},
 {          .name = "Direct3DShaderValidatorCreate9",     .ordinal = 24U},
 {                               .name = "PSGPError",     .ordinal = 25U},
 {                       .name = "PSGPSampleTexture",     .ordinal = 26U},
 {                      .name = "D3DPERF_BeginEvent",     .ordinal = 27U},
 {                        .name = "D3DPERF_EndEvent",     .ordinal = 28U},
 {                       .name = "D3DPERF_GetStatus",     .ordinal = 29U},
 {                .name = "D3DPERF_QueryRepeatFrame",     .ordinal = 30U},
 {                       .name = "D3DPERF_SetMarker",     .ordinal = 31U},
 {                      .name = "D3DPERF_SetOptions",     .ordinal = 32U},
 {                       .name = "D3DPERF_SetRegion",     .ordinal = 33U},
 {                           .name = "DebugSetLevel",     .ordinal = 34U},
 {                            .name = "DebugSetMute",     .ordinal = 35U},
 {.name = "Direct3D9EnableMaximizedWindowedModeShim",     .ordinal = 36U},
 {                         .name = "Direct3DCreate9",     .ordinal = 37U},
 {                       .name = "Direct3DCreate9Ex",     .ordinal = 38U},
 {                                   .name = nullptr, .ordinal = 28'257U},
 {                                   .name = nullptr, .ordinal = 28'258U},
});

/// @brief The DLL, loaded by its path
class LoadedDll {

  public:
    explicit LoadedDll(const dakt::filesystem::path& path)
        : m_module(::LoadLibraryW(path.c_str())) {}

    ~LoadedDll() { unload(); }

    LoadedDll(const LoadedDll&)                    = delete;
    LoadedDll(LoadedDll&&)                         = delete;
    auto operator=(const LoadedDll&) -> LoadedDll& = delete;
    auto operator=(LoadedDll&&) -> LoadedDll&      = delete;

    void unload() noexcept {
      if (m_module != nullptr) {
        ::FreeLibrary(m_module);
        m_module = nullptr;
      }
    }

    [[nodiscard]] auto handle() const noexcept -> HMODULE { return m_module; }

    [[nodiscard]] auto path() const -> dakt::filesystem::path {
      constexpr usize kMaxPath = 1'024U;
      dakt::wstring   result(kMaxPath, L'\0');
      result.resize(::GetModuleFileNameW(m_module, result.data(), DWORD{kMaxPath}));
      return result;
    }

    template <typename Fn> [[nodiscard]] auto find(const char* name) const noexcept -> Fn {
      return util::procAddress<Fn>(m_module, name);
    }

  private:
    HMODULE m_module = nullptr;
};

auto readLines(const dakt::filesystem::path& path) -> dakt::vector<dakt::string> {
  dakt::vector<dakt::string> lines;
  dakt::ifstream             stream(path);

  for (dakt::string line; dakt::getline(stream, line);) {
    lines.push_back(line);
  }

  return lines;
}

auto containsText(const dakt::vector<dakt::string>& lines, dakt::string_view text) -> bool {
  return dakt::ranges::any_of(
    lines, [text](const dakt::string& line) -> bool { return line.contains(text); });
}

/// @returns Whether a line of the log is a warning or an error, apart from the one that says that
/// the
///          validation layer is on
auto isProblem(const dakt::string& line) -> bool {
  return (line.starts_with("warn:") || line.starts_with("error:"))
         && !line.contains("Debug Utils are enabled");
}

/// @brief Compares what the DLL has found out about the display with the system
///
/// The driver knows no refresh rate while the monitor sleeps, although Windows still reports the
/// one of the mode. Everything else has to work the same way in both cases.
void checkRefreshRate(test::Checker& checker, const dakt::vector<dakt::string>& lines) {
  constexpr dakt::string_view kRate = "Presenter: Reported refresh rate: ";

  const auto                  Count = [&lines](dakt::string_view text) -> ptrdifft {
    return dakt::ranges::count_if(
      lines, [text](const dakt::string& line) -> bool { return line.contains(text); });
  };

  const auto    SwapChains = Count("Presenter: Actual swapchain properties:");
  const auto    Timed      = Count("Presenter: Using present stage");
  const auto    Unknown    = Count(dakt::format("{}Unknown", kRate));
  const auto    Mode       = wsi::getCurrentDisplayMode(wsi::getDefaultMonitor());
  const uint32t Rate = Mode ? Mode->refreshRate.numerator / Mode->refreshRate.denominator : 0U;

  dakt::cout << dakt::format(
    "Windows reports {} Hz; the driver knew the refresh rate for {} of {} swap chains\n",
    Rate,
    Timed - Unknown,
    SwapChains);

  checker.check(SwapChains != 0 && Count(kRate) == Timed, "each swap chain asks for the rate once");
}

void checkExports(test::Checker& checker, const LoadedDll& dll) {
  for (const Export& item : kExports) {
    // The low word of the "name" can be an ordinal
    const char* szOrdinal    = dakt::bit_cast<const char*>(uintptrt{item.ordinal});
    auto*       pfnByOrdinal = ::GetProcAddress(dll.handle(), szOrdinal);

    checker.check(pfnByOrdinal != nullptr, "exported ordinal");
    checker.check(item.name == nullptr || ::GetProcAddress(dll.handle(), item.name) == pfnByOrdinal,
                  "exported name");
  }
}

void checkOtherExports(test::Checker& checker, const LoadedDll& dll) {
  using SetOptions      = void(WINAPI*)(DWORD);
  using GetNumber       = int(WINAPI*)();
  using CreateValidator = IUnknown*(WINAPI*)();
  using CreateEx        = HRESULT(WINAPI*)(UINT, IDirect3D9Ex**);

  // The one call of the game
  dll.find<SetOptions>("D3DPERF_SetOptions")(1U);
  checker.check(dll.find<GetNumber>("D3DPERF_GetStatus")() == 0, "nobody looks at the markers");
  checker.check(dll.find<GetNumber>("D3DPERF_EndEvent")() == -1, "no event");
  checker.check(dll.find<GetNumber>("D3DPERF_QueryRepeatFrame")() == 0, "no frame to repeat");
  checker.check(dll.find<GetNumber>("DebugSetLevel")() == 0, "debug level");

  IUnknown* pValidator = dll.find<CreateValidator>("Direct3DShaderValidatorCreate9")();
  checker.check(pValidator != nullptr && pValidator->Release() == 0U, "validator");

  auto*             pfnCreateEx = dll.find<CreateEx>("Direct3DCreate9Ex");
  Com<IDirect3D9Ex> interfaceEx;
  checker.check(pfnCreateEx(D3D_SDK_VERSION, nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(pfnCreateEx(D3D_SDK_VERSION, &interfaceEx) == D3D_OK && interfaceEx != nullptr,
                "Ex interface");
}

/// @brief The questions of the game before it creates its device
void checkQueries(test::Checker& checker, IDirect3D9& d3d9) {
  D3DADAPTER_IDENTIFIER9 identifier = {};
  auto                   caps = dakt::bit_cast<D3DCAPS9>(dakt::array<uint8t, sizeof(D3DCAPS9)>{});
  D3DDISPLAYMODE         mode = {};

  checker.check(d3d9.GetAdapterIdentifier(0U, 0U, &identifier) == D3D_OK, "identifier");
  checker.check(d3d9.GetDeviceCaps(0U, kDevice, &caps) == D3D_OK, "caps");
  checker.check(caps.VertexShaderVersion
                  == D3DVS_VERSION(3, 0)
                  && caps.PixelShaderVersion
                  == D3DPS_VERSION(3, 0),
                "shader model 3");

  const UINT uiModes = d3d9.GetAdapterModeCount(0U, kDisplay);

  for (UINT i = 0U; i < uiModes; i++) {
    checker.check(d3d9.EnumAdapterModes(0U, kDisplay, i, &mode) == D3D_OK, "display mode");
  }

  checker.check(d3d9.GetAdapterDisplayMode(0U, &mode) == D3D_OK, "current display mode");

  const auto System = wsi::getCurrentDisplayMode(wsi::getDefaultMonitor());
  checker.check(
    !System
      || (mode.Width == System->width && mode.Height == System->height && mode.RefreshRate != 1U),
    "it is the one of the system");

  for (const BOOL bWindowed : {FALSE, TRUE}) {
    checker.check(d3d9.CheckDeviceType(0U, kDevice, kDisplay, D3DFMT_A8R8G8B8, bWindowed) == D3D_OK,
                  "device type");
    checker.check(d3d9.CheckDepthStencilMatch(0U, kDevice, kDisplay, D3DFMT_A8R8G8B8, D3DFMT_D24S8)
                    == D3D_OK,
                  "depth format");

    // What Vulkan requires. All answers are checked by interface_real_test.cxx.
    for (const D3DFORMAT Format : {D3DFMT_A8R8G8B8, D3DFMT_D24S8}) {
      DWORD dwLevels = 0U;
      checker.check(d3d9.CheckDeviceMultiSampleType(
                      0U, kDevice, Format, bWindowed, D3DMULTISAMPLE_4_SAMPLES, &dwLevels)
                      == D3D_OK
                      && dwLevels
                      == 1U,
                    "4 samples");
    }
  }

  for (const test::FormatQuery& query : test::kFormatQueries) {
    checker.check(
      d3d9.CheckDeviceFormat(0U, kDevice, kDisplay, query.usage, query.type, query.format)
        != D3DERR_INVALIDCALL,
      "format");
  }
}

/// @brief Creates the device of the game, presents, and changes the graphics options
/// @param frames Number of frames to present
void checkDevice(test::Checker& checker, IDirect3D9& d3d9, uint32t frames) {
  constexpr VkExtent2D     kOther        = {.width = 1'920U, .height = 1'080U};
  constexpr uint32t        kCompare      = 50U;
  constexpr uint32t        kOtherFrames  = 20U;
  constexpr uint32t        kOtherCompare = 10U;

  const test::HiddenWindow Window(test::present9::kGameExtent);
  D3DPRESENT_PARAMETERS    parameters = test::present9::gameParameters(Window.handle());

  IDirect3DDevice9*        pDevice    = nullptr;
  const HRESULT            Result     = d3d9.CreateDevice(
    0U, kDevice, Window.handle(), D3DCREATE_HARDWARE_VERTEXPROCESSING, &parameters, &pDevice);

  checker.check(Result == D3D_OK && pDevice != nullptr, "the device of the game is created");

  if (pDevice == nullptr) {
    return;
  }

  {
    test::present9::Scene scene(checker, *pDevice, Window);
    scene.checkTargets(parameters);
    scene.checkBlack(test::present9::kGameExtent);
    scene.run(test::present9::kGameExtent, frames, kCompare);
    scene.checkTriangle(test::present9::kGameExtent, true);

    parameters = test::present9::gameParameters(Window.handle(), kOther, D3DMULTISAMPLE_NONE);
    scene.reset(parameters);
    scene.run(kOther, kOtherFrames, kOtherCompare);

    parameters = test::present9::gameParameters(Window.handle());
    scene.reset(parameters);
    scene.run(test::present9::kGameExtent, kOtherFrames, kOtherCompare);
  }

  checker.check(pDevice->Release() == 0U, "nothing else refers to the device");
}

void run(test::Checker& checker) {
  using Create = IDirect3D9*(WINAPI*)(UINT);

  // Overlays and capture tools install layers that are loaded into every program
  ::SetEnvironmentVariableA("VK_LOADER_LAYERS_DISABLE", "~implicit~");

  const Rc<vk::LibraryFn> Library = makeRc<vk::LibraryFn>();
  test::real::detail::requireDriver(Library);
  const bool                   bValidated = test::real::detail::hasValidationLayer(*Library);

  const dakt::filesystem::path LogDirectory(SWVK_TESTS_LOG_DIR);
  const dakt::filesystem::path LogFile = LogDirectory / "real_d3d9_dll_test_d3d9.log";
  dakt::filesystem::remove(LogFile);

  ::SetEnvironmentVariableA("SWVK_LOG_PATH", SWVK_TESTS_LOG_DIR);
  ::SetEnvironmentVariableA("SWVK_LOG_LEVEL", "info");
  ::SetEnvironmentVariableA("SWVK_DEBUG", "validation");
  ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", "0");
  ::SetEnvironmentVariableA("SWVK_CONFIG", "");

  const dakt::filesystem::path Path(SWVK_TESTS_D3D9_DLL);
  LoadedDll                    dll(Path);
  checker.check(dll.handle() != nullptr, "the DLL can be loaded");

  if (dll.handle() == nullptr) {
    return;
  }

  checker.check(dakt::filesystem::equivalent(dll.path(), Path), "it is not the one of the system");
  checkExports(checker, dll);
  checkOtherExports(checker, dll);

  auto* pfnCreate = dll.find<Create>("Direct3DCreate9");

  // The game creates several, one of them after the device
  for (const uint32t Frames : {300U, 50U}) {
    IDirect3D9* pInterface = pfnCreate(D3D_SDK_VERSION);
    checker.check(pInterface != nullptr, "interface");

    if (pInterface == nullptr) {
      return;
    }

    checkQueries(checker, *pInterface);
    checkDevice(checker, *pInterface, Frames);
    checker.check(pInterface->Release() == 0U, "nothing else refers to the interface");
  }

  dll.unload();
  checker.check(::GetModuleHandleW(Path.c_str()) == nullptr, "the DLL can be unloaded");

  // The backend writes the messages of the validation layer to the log
  const dakt::vector<dakt::string> Lines = readLines(LogFile);
  checker.check(!Lines.empty(), "the DLL has written a log");
  checker.check(!bValidated || containsText(Lines, test::real::kValidationLayer),
                "the validation layer was loaded");

  checkRefreshRate(checker, Lines);

  for (const dakt::string& line : Lines) {
    if (isProblem(line)) {
      test::real::totals().messages += 1U;
      dakt::cerr << line << '\n';
      checker.check(false, "no warnings, errors and validation messages");
    }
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
