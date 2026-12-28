/// @file display_state_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the frontend while the monitor sleeps, is being switched or does not exist
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <string_view>
#include <tuple>

#include <com/include.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <d3d9/swapchain_setup.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_presenter.hxx>
#include <swtor-vk/cs.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace display   = test::display;
namespace presenter = test::fake::presenter;
using test::present9::World;

constexpr auto kFormat      = D3DFMT_X8R8G8B8;
constexpr UINT kDesktopRate = 144U;

/// @brief Every format can be drawn to. Display modes are only listed for such formats.
VKAPI_ATTR void VKAPI_CALL getFormatProperties(VkPhysicalDevice /*handle*/,
                                               VkFormat /*format*/,
                                               VkFormatProperties2* out) {
  for (auto* pItem = static_cast<VkBaseOutStructure*>(out->pNext); pItem != nullptr;
       pItem       = pItem->pNext) {
    if (pItem->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
      static_cast<VkFormatProperties3*>(static_cast<void*>(pItem))->optimalTilingFeatures =
        VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT
        | VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT
        | VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT
        | VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT;
    }
  }
}

VKAPI_ATTR auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  return dakt::string_view(name) == "vkGetPhysicalDeviceFormatProperties2"
           ? util::functionCast<PFN_vkVoidFunction>(&getFormatProperties)
           : presenter::getInstanceProcAddr(instance, name);
}

/// @brief What the system reports, and what an application has to get
struct Case {
    dakt::string_view name;
    void              (*apply)(display::State& state) = nullptr;
    /// Of @c GetAdapterDisplayMode
    HRESULT result                                    = D3D_OK;
    UINT    refreshRate                               = 0U;
    UINT    modes                                     = 1U;
    bool    hasMonitor                                = true;
};

void setRate(display::State& state, uint32t rate) {
  constexpr uint32t kDenominator = 1'000U;

  for (wsi::WsiMode* pMode : {&state.current, &state.desktop}) {
    pMode->refreshRate = {.numerator = rate * kDenominator, .denominator = kDenominator};
  }

  state.modes = {state.desktop};
}

void removeMonitors(display::State& state) {
  display::monitors().count = 0U;
  state.displays            = {};
  state.modes               = {};
  state.failQuery           = true;
}

constexpr auto kCases = dakt::to_array<Case>({
 {.name = "refresh rate 0", .apply = [](display::State& state) -> void { setRate(state, 0U); }},
 {.name = "refresh rate 1", .apply = [](display::State& state) -> void { setRate(state, 1U); }},
 {.name        = "empty mode list",
  .apply       = [](display::State& state) -> void { state.modes = {}; },
  .refreshRate = kDesktopRate,
  .modes       = 0U},
 {.name        = "no current mode",
  .apply       = [](display::State& state) -> void { state.failQuery = true; },
  .refreshRate = kDesktopRate},
 {.name  = "only the size of the monitor",
  .apply = [](display::State& state) -> void {
    state.failQuery        = true;
    state.failDesktopQuery = true;
    setRate(state, 0U);
  }},
 {.name       = "no monitor",
  .apply      = &removeMonitors,
  .result     = D3DERR_INVALIDCALL,
  .modes      = 0U,
  .hasMonitor = false},
});

/// @brief The questions of the game before it creates its device
void checkInterface(test::Checker& checker, const Case& test, const World& world) {
  D3D9InterfaceEx& d3d9  = *world.interface9();
  const auto       Check = [&checker, &test](bool condition, dakt::string_view what) -> void {
    checker.check(condition, dakt::format("{}: {}", test.name, what));
  };

  Check(d3d9.GetAdapterCount() == 1U, "there is an adapter");
  Check((d3d9.GetAdapterMonitor(0U) != nullptr) == test.hasMonitor, "monitor");

  D3DDISPLAYMODE mode   = {};
  const HRESULT  Result = d3d9.GetAdapterDisplayMode(0U, &mode);
  Check(Result == test.result, "GetAdapterDisplayMode");
  Check(FAILED(Result)
          || (mode.Width
              == display::kDesktop.width
              && mode.Height
              == display::kDesktop.height
              && mode.RefreshRate
              == test.refreshRate
              && mode.Format
              == kFormat),
        "display mode");

  Check(d3d9.GetAdapterModeCount(0U, kFormat) == test.modes, "GetAdapterModeCount");
  Check(d3d9.EnumAdapterModes(0U, kFormat, test.modes, &mode) == D3DERR_INVALIDCALL,
        "the end of the list");
  Check(test.modes
          == 0U
          || (d3d9.EnumAdapterModes(0U, kFormat, 0U, &mode)
              == D3D_OK
              && mode.RefreshRate
              == test.refreshRate),
        "EnumAdapterModes");

  for (const BOOL bWindowed : {FALSE, TRUE}) {
    Check(d3d9.CheckDeviceType(0U, D3DDEVTYPE_HAL, kFormat, D3DFMT_A8R8G8B8, bWindowed) == D3D_OK,
          "CheckDeviceType");
  }
}

/// @returns Whether some frames can be presented
auto presentFrames(const World& world) -> bool {
  constexpr int kFrames = 5;
  bool          result  = true;

  for (int i = 0; i < kFrames; i++) {
    result = world.present() == D3D_OK && result;
  }

  return result;
}

void checkDevice(test::Checker& checker, const Case& test, World& world) {
  const auto Check = [&checker, &test](bool condition, dakt::string_view what) -> void {
    checker.check(condition, dakt::format("{}: {}", test.name, what));
  };

  const bool bCreated = world.create() == D3D_OK;
  Check(bCreated, "a windowed device");

  if (!bCreated) {
    return;
  }

  Check(presentFrames(world), "Present");

  for (const UINT uiInterval : {UINT{D3DPRESENT_INTERVAL_ONE}, UINT{D3DPRESENT_INTERVAL_DEFAULT}}) {
    D3DPRESENT_PARAMETERS parameters = world.parameters();
    parameters.PresentationInterval  = uiInterval;
    Check(world->Reset(&parameters) == D3D_OK, "Reset");
    Check(presentFrames(world), "Present with vertical synchronization");
  }

  D3DDISPLAYMODE   mode   = {};
  D3DRASTER_STATUS raster = {};
  Check(world->GetDisplayMode(0U, &mode) == test.result && mode.RefreshRate == test.refreshRate,
        "GetDisplayMode");
  Check(world->GetRasterStatus(0U, &raster) == test.result, "GetRasterStatus");
  Check(world->TestCooperativeLevel() == D3D_OK, "the device is not lost");

  // Full screen needs a mode that the display has
  display::state().failSetMode     = true;
  D3DPRESENT_PARAMETERS parameters = world.fullscreenParameters();
  Check(world->Reset(&parameters) == D3DERR_INVALIDCALL, "a mode that is not available");
  Check(world->TestCooperativeLevel() == D3DERR_DEVICENOTRESET, "it can be reset again");

  parameters = world.parameters();
  Check(world->Reset(&parameters) == D3D_OK && presentFrames(world), "back to a window");
}

/// @brief The monitor wakes up while there is a device, and the surface changes with it
void checkWake(test::Checker& checker, const Case& test, World& world) {
  const auto Check = [&checker, &test](bool condition, dakt::string_view what) -> void {
    checker.check(condition, dakt::format("{}, then awake: {}", test.name, what));
  };

  display::reset();

  for (const VkResult Status : {VK_ERROR_OUT_OF_DATE_KHR, VK_ERROR_SURFACE_LOST_KHR}) {
    world->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
    world->getSwvkDevice()->waitForIdle();

    {
      const auto Lock                   = presenter::lock();
      presenter::state().presentResults = {Status};
    }

    Check(presentFrames(world), "Present goes on");
    world->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
    world->getSwvkDevice()->waitForIdle();

    const auto Lock = presenter::lock();
    Check(presenter::state().presentResults.empty() && presenter::state().liveSwapchains() == 1U,
          "with a new swap chain");
  }

  D3DDISPLAYMODE mode = {};
  Check(world->GetDisplayMode(0U, &mode) == D3D_OK && mode.RefreshRate == kDesktopRate,
        "the refresh rate is known");
  Check(world.interface9()->GetAdapterModeCount(0U, kFormat) == 1U, "there are modes");
  Check(world.interface9()->GetAdapterMonitor(0U) == display::monitorOf(0U), "there is a monitor");

  D3DPRESENT_PARAMETERS parameters = world.fullscreenParameters();
  Check(world->Reset(&parameters) == D3D_OK && presentFrames(world), "full screen");

  // Windows gives monitors new handles when displays are switched
  display::monitors().first = 4U;
  dakt::ignore              = display::takeLog();
  Check(world->Reset(&parameters) == D3D_OK, "full screen on the monitor that is there now");
  Check(dakt::ranges::contains(display::takeLog(),
                               dakt::format("update {} {} true",
                                            display::monitors().first,
                                            display::nameOf(world.window()))),
        "the window covers it");
}

auto run() -> int {
  test::Checker checker;
  test::present9::install();

  for (const Case& test : kCases) {
    // The first world resets the state, the second one sees what the case sets
    const World First;
    test.apply(display::state());

    World world("", false, &getInstanceProcAddr);
    checkInterface(checker, test, world);
    checkDevice(checker, test, world);

    if (world.device() != nullptr) {
      checkWake(checker, test, world);
    }

    world.destroy();
  }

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
