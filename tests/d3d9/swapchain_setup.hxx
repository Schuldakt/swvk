/// @file swapchain_setup.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A Direct3D 9 device with swap chains on a fake driver, and a made-up window system
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_D3D9_SWAPCHAIN_SETUP_HXX
#define SWVK_TESTS_D3D9_SWAPCHAIN_SETUP_HXX

#include <core/config>
#include <core/error>
#include <core/result>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <d3d9/present_scene.hxx>
#include <d3d9/swapchain.hxx>
#include <rc/rc_ptr.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <support/fake_vulkan_presenter.hxx>
#include <support/fake_vulkan_queue.hxx>
#include <support/fake_vulkan_sampler.hxx>
#include <support/hidden_window.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <wsi/monitor.hxx>
#include <wsi/window.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// This header defines every function of <wsi/window.hxx> and <wsi/monitor.hxx>, so that the linker
// does not take the real ones from the library. A test that includes it cannot change a display
// mode or show a window. If one is missing, the test does not link. Include it in only one source
// file of a program.
namespace test::display {

inline constexpr wsi::WsiMode kDesktop = {
 .width        = 2'560U,
 .height       = 1'440U,
 .refreshRate  = {.numerator = 144'000U, .denominator = 1'000U},
 .bitsPerPixel = 32U,
};

inline constexpr wsi::WsiSize kWindowSize = {.width = 800U, .height = 600U};

/// Number of monitors. They are next to each other and all have the same mode.
inline constexpr uint32t kMonitors        = 2U;

/// @brief The window system
struct State {
    wsi::WsiMode current                = kDesktop;
    wsi::WsiMode desktop                = kDesktop;
    wsi::WsiSize windowSize             = kWindowSize;
    /// The modes of every monitor
    dakt::vector<wsi::WsiMode> modes    = {kDesktop};
    /// Names of the displays that show the desktop. Each one gives the interface an adapter.
    dakt::vector<dakt::string> displays = {"DISPLAY0"};
    /// What was done to windows and displays since the last call to @ref takeLog
    dakt::vector<dakt::string> log;
    bool                       failSetMode      = false;
    bool                       failRestore      = false;
    bool                       failQuery        = false;
    bool                       failDesktopQuery = false;
};

inline auto state() -> State& {
  static State instance;
  return instance;
}

/// @brief The monitors that there are
struct Monitors {
    uint32t count = kMonitors;
    /// Number of the first one
    uint32t first = 0U;
};

inline auto monitors() noexcept -> Monitors& {
  static Monitors instance;
  return instance;
}

/// @brief Goes back to displays that are awake
inline void reset() {
  state()    = State();
  monitors() = Monitors();
}

[[nodiscard]] inline auto takeLog() -> dakt::vector<dakt::string> {
  return dakt::exchange(state().log, {});
}

/// @returns The handle of a monitor, which is its number plus 1
[[nodiscard]] inline auto monitorOf(uint32t index) noexcept -> HMONITOR {
  return dakt::bit_cast<HMONITOR>(uintptrt{index} + 1U);
}

[[nodiscard]] inline auto numberOf(HMONITOR monitor) noexcept -> uint32t {
  return static_cast<uint32t>(dakt::bit_cast<uintptrt>(monitor)) - 1U;
}

/// @returns Name of a window in the log
[[nodiscard]] inline auto nameOf(HWND window) -> dakt::string {
  return dakt::format("{:x}", dakt::bit_cast<uintptrt>(window));
}

inline void note(dakt::string text) {
  state().log.push_back(dakt::move(text));
}

} // namespace test::display

namespace wsi {

auto getDefaultMonitor() noexcept -> HMONITOR {
  return enumMonitors(0U);
}

auto enumMonitors(uint32t index) noexcept -> HMONITOR {
  const test::display::Monitors& monitors = test::display::monitors();
  return index < monitors.count ? test::display::monitorOf(monitors.first + index) : nullptr;
}

auto enumDisplays(bool /*primaryFirst*/) -> dakt::vector<dakt::string> {
  return test::display::state().displays;
}

auto getDisplayName(HMONITOR monitor) -> dakt::Result<dakt::wstring> {
  return dakt::format(L"DISPLAY{}", test::display::numberOf(monitor));
}

auto getDesktopCoordinates(HMONITOR monitor) -> dakt::Result<RECT> {
  if (monitor == nullptr) {
    return dakt::err(dakt::CoreError::kNotFound);
  }

  const LONG lWidth = static_cast<LONG>(test::display::kDesktop.width);
  const LONG lLeft  = static_cast<LONG>(test::display::numberOf(monitor)) * lWidth;

  return RECT{
   .left   = lLeft,
   .top    = 0,
   .right  = lLeft + lWidth,
   .bottom = static_cast<LONG>(test::display::kDesktop.height),
  };
}

auto getDisplayMode(HMONITOR /*monitor*/, uint32t modeNumber) -> dakt::Result<WsiMode> {
  if (modeNumber >= test::display::state().modes.size()) {
    return dakt::err(dakt::CoreError::kNotFound);
  }

  return test::display::state().modes[modeNumber];
}

auto getCurrentDisplayMode(HMONITOR /*monitor*/) -> dakt::Result<WsiMode> {
  if (test::display::state().failQuery) {
    return dakt::err(dakt::CoreError::kNotFound);
  }

  return test::display::state().current;
}

auto getDesktopDisplayMode(HMONITOR monitor) -> dakt::Result<WsiMode> {
  if (monitor == nullptr || test::display::state().failDesktopQuery) {
    return dakt::err(dakt::CoreError::kNotFound);
  }

  return test::display::state().desktop;
}

auto getMonitorClientSize(HMONITOR monitor) -> WsiSize {
  if (monitor == nullptr) {
    return {};
  }

  return {.width = test::display::kDesktop.width, .height = test::display::kDesktop.height};
}

auto getWindowSize(HWND /*window*/) -> WsiSize {
  return test::display::state().windowSize;
}

void resizeWindow(HWND window, uint32t width, uint32t height) {
  test::display::note(
    dakt::format("resize {} {}x{}", test::display::nameOf(window), width, height));
}

void saveWindowState(HWND window, WindowState& state, bool saveStyle) {
  // Tells where the state came from when it is restored
  state.style = static_cast<LONG>(dakt::bit_cast<uintptrt>(window));
  test::display::note(dakt::format("save {} {}", test::display::nameOf(window), saveStyle));
}

void restoreWindowState(HWND window, const WindowState& state, bool restoreCoordinates) {
  test::display::note(dakt::format("restore {} of {:x} {}",
                                   test::display::nameOf(window),
                                   static_cast<uint32t>(state.style),
                                   restoreCoordinates));
}

auto setWindowMode(HMONITOR monitor, const WsiMode& mode) -> dakt::Result<void> {
  if (test::display::state().failSetMode) {
    return dakt::err(dakt::CoreError::kUnsupported);
  }

  test::display::note(dakt::format("mode {} {}x{} {}",
                                   test::display::numberOf(monitor),
                                   mode.width,
                                   mode.height,
                                   mode.refreshRate.numerator / mode.refreshRate.denominator));

  WsiMode& current = test::display::state().current;
  current.width    = mode.width;
  current.height   = mode.height;

  if (mode.refreshRate.numerator != 0U) {
    current.refreshRate = mode.refreshRate;
  }

  return dakt::ok();
}

void enterFullscreenMode(HMONITOR monitor, HWND window, WindowState& /*state*/) {
  test::display::note(
    dakt::format("enter {} {}", test::display::numberOf(monitor), test::display::nameOf(window)));
}

void leaveFullscreenMode(HWND window, const WindowState& state) {
  test::display::note(dakt::format(
    "leave {} of {:x}", test::display::nameOf(window), static_cast<uint32t>(state.style)));
}

auto restoreDisplayMode() -> dakt::Result<void> {
  test::display::note("restore modes");
  test::display::state().current = test::display::state().desktop;

  if (test::display::state().failRestore) {
    return dakt::err(dakt::CoreError::kUnknown);
  }

  return dakt::ok();
}

auto getWindowMonitor(HWND /*window*/) noexcept -> HMONITOR {
  return getDefaultMonitor();
}

auto isWindow(HWND window) noexcept -> bool {
  return ::IsWindow(window) != FALSE;
}

auto isMinimized(HWND /*window*/) noexcept -> bool {
  return false;
}

auto isOccluded(HWND /*window*/) noexcept -> bool {
  return false;
}

void updateFullscreenWindow(HMONITOR monitor, HWND window, bool forceTopmost) {
  test::display::note(dakt::format("update {} {} {}",
                                   test::display::numberOf(monitor),
                                   test::display::nameOf(window),
                                   forceTopmost));
}

auto createSurface(HWND                      window,
                   PFN_vkGetInstanceProcAddr getInstanceProcAddr,
                   VkInstance                instance,
                   VkSurfaceKHR*             surface) -> VkResult {
  auto* pfnCreate = util::functionCast<PFN_vkCreateWin32SurfaceKHR>(
    getInstanceProcAddr(instance, "vkCreateWin32SurfaceKHR"));

  VkWin32SurfaceCreateInfoKHR info = {};
  info.sType                       = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
  info.hwnd                        = window;
  return pfnCreate(instance, &info, nullptr, surface);
}

} // namespace wsi

namespace test::present9 {

namespace detail {

/// The memory and descriptor fakes take no locks, but a device with frames in flight uses them from
/// several threads
[[nodiscard]] inline auto mutex() noexcept -> RecursiveMutex& {
  static RecursiveMutex instance;
  return instance;
}

/// @brief A function of the fakes that only one thread can be in
template <auto Function> struct Locked;

template <typename Result, typename... Args, Result(VKAPI_PTR* Function)(Args...)>
struct Locked<Function> {
    static VKAPI_ATTR auto VKAPI_CALL call(Args... args) -> Result {
      const dakt::scoped_lock Lock(mutex());
      return Function(args...);
    }
};

/// @returns The entry point of a function that takes the lock
template <auto Function> [[nodiscard]] auto locked() noexcept -> PFN_vkVoidFunction {
  return util::functionCast<PFN_vkVoidFunction>(&Locked<Function>::call);
}

} // namespace detail

/// @brief Adds all functions to the fake driver. Call it once.
inline void install() {
  using detail::locked;
  using util::functionCast;
  namespace pipelines = fake::pipeline::detail;

  // clang-format off
  fake::addDeviceFunctions(dakt::to_array<fake::FunctionEntry>({
    {"vkCreateGraphicsPipelines", functionCast<PFN_vkVoidFunction>(&pipelines::createGraphicsPipelines)},
    {"vkCreateComputePipelines", functionCast<PFN_vkVoidFunction>(&pipelines::createComputePipelines)},
    {"vkDestroyPipeline", functionCast<PFN_vkVoidFunction>(&pipelines::destroyPipeline)},
    {"vkCreateSampler", locked<&fake::sampler::detail::createSampler>()},
    {"vkDestroySampler", locked<&fake::sampler::detail::destroySampler>()},
    {"vkUpdateDescriptorSets", locked<&fake::sampler::detail::updateDescriptorSets>()},
    {"vkWriteSamplerDescriptorsEXT", locked<&fake::sampler::detail::writeSamplerDescriptors>()},
    {"vkRegisterCustomBorderColorEXT", locked<&fake::sampler::detail::registerCustomBorderColor>()},
    {"vkUnregisterCustomBorderColorEXT", locked<&fake::sampler::detail::unregisterCustomBorderColor>()},
    {"vkWriteResourceDescriptorsEXT", locked<&fake::sampler::detail::writeResourceDescriptors>()},
    {"vkGetDescriptorEXT", locked<&fake::sampler::detail::getDescriptor>()},
    {"vkCreateDescriptorSetLayout", locked<&fake::descriptor::detail::createDescriptorSetLayout>()},
    {"vkDestroyDescriptorSetLayout", locked<&fake::descriptor::detail::destroyDescriptorSetLayout>()},
    {"vkCreateDescriptorUpdateTemplate", locked<&fake::descriptor::detail::createDescriptorUpdateTemplate>()},
    {"vkDestroyDescriptorUpdateTemplate", locked<&fake::descriptor::detail::destroyDescriptorUpdateTemplate>()},
    {"vkCreatePipelineLayout", locked<&fake::descriptor::detail::createPipelineLayout>()},
    {"vkDestroyPipelineLayout", locked<&fake::descriptor::detail::destroyPipelineLayout>()},
    {"vkCreateDescriptorPool", locked<&fake::descriptor::detail::createDescriptorPool>()},
    {"vkDestroyDescriptorPool", locked<&fake::descriptor::detail::destroyDescriptorPool>()},
    {"vkResetDescriptorPool", locked<&fake::descriptor::detail::resetDescriptorPool>()},
    {"vkAllocateDescriptorSets", locked<&fake::descriptor::detail::allocateDescriptorSets>()},
    {"vkGetDescriptorSetLayoutSizeEXT", locked<&fake::descriptor::detail::getDescriptorSetLayoutSize>()},
    {"vkGetDescriptorSetLayoutBindingOffsetEXT", locked<&fake::descriptor::detail::getDescriptorSetLayoutBindingOffset>()},
    {"vkAllocateMemory", locked<&fake::memory::detail::allocateMemory>()},
    {"vkFreeMemory", locked<&fake::memory::detail::freeMemory>()},
    {"vkMapMemory", locked<&fake::memory::detail::mapMemory>()},
    {"vkUnmapMemory", locked<&fake::memory::detail::unmapMemory>()},
    {"vkSetDeviceMemoryPriorityEXT", locked<&fake::memory::detail::setDeviceMemoryPriority>()},
    {"vkCreateBuffer", locked<&fake::memory::detail::createBuffer>()},
    {"vkDestroyBuffer", locked<&fake::memory::detail::destroyBuffer>()},
    {"vkGetBufferMemoryRequirements2", locked<&fake::memory::detail::getBufferMemoryRequirements2>()},
    {"vkGetDeviceBufferMemoryRequirements", locked<&fake::memory::detail::getDeviceBufferMemoryRequirements>()},
    {"vkBindBufferMemory", locked<&fake::memory::detail::bindBufferMemory>()},
    {"vkGetBufferDeviceAddress", locked<&fake::memory::detail::getBufferDeviceAddress>()},
    {"vkCreateImage", locked<&fake::memory::detail::createImage>()},
    {"vkDestroyImage", locked<&fake::memory::detail::destroyImage>()},
    {"vkGetImageMemoryRequirements2", locked<&fake::memory::detail::getImageMemoryRequirements2>()},
    {"vkGetDeviceImageMemoryRequirements", locked<&fake::memory::detail::getDeviceImageMemoryRequirements>()},
    {"vkBindImageMemory", locked<&fake::memory::detail::bindImageMemory>()},
    {"vkCreateBufferView", locked<&fake::memory::detail::createBufferView>()},
    {"vkDestroyBufferView", locked<&fake::memory::detail::destroyBufferView>()},
    {"vkCreateImageView", locked<&fake::memory::detail::createImageView>()},
    {"vkDestroyImageView", locked<&fake::memory::detail::destroyImageView>()},
    {"vkSetDebugUtilsObjectNameEXT", locked<&fake::memory::detail::setDebugUtilsObjectName>()},
  }));
  // clang-format on

  fake::queue::install();
}

/// @returns Whether every object was destroyed and Vulkan was used correctly
[[nodiscard]] inline auto isClean() -> bool {
  return fake::queue::isClean()
         && fake::memory::state().empty()
         && fake::memory::state().errors
         == 0U;
}

/// @brief An interface on the fake driver, a hidden window and a device
class World {

  public:
    /// @param config Value of @c SWVK_CONFIG
    /// @param extended Whether the interface is a D3D9Ex one
    /// @param driver Functions of the fake driver
    /// @param adjust Changes the physical device. Only for the first world at a time.
    explicit World(const char*               config   = "",
                   bool                      extended = false,
                   PFN_vkGetInstanceProcAddr driver   = &fake::presenter::getInstanceProcAddr,
                   void (*adjust)(fake::Driver&)      = nullptr)
        : m_window({.width = display::kWindowSize.width, .height = display::kWindowSize.height}) {
      // The fakes have one state for all devices, which must not change while there is another one
      if (count()++ == 0U) {
        display::reset();
        fake::pipeline::reset();
        fake::queue::reset();

        // Describes the physical device, which the other instance finds as well
        dakt::ignore = fake::queue::createDevice();
        fake::queue::reset();

        if (adjust != nullptr) {
          adjust(fake::driver());
        }
      }

      ::SetEnvironmentVariableA("SWVK_CONFIG", config);
      m_instance  = makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, driver);
      m_interface = makeCom<D3D9InterfaceEx>(extended, m_instance);
    }

    ~World() { count() -= 1U; }

    World(const World&)                    = delete;
    World(World&&)                         = delete;
    auto operator=(const World&) -> World& = delete;
    auto operator=(World&&) -> World&      = delete;

    /// @brief Makes the graphics card have two displays. Call it before @ref create.
    void makeAdapterGroup() {
      D3D9Adapter& first = *m_interface->getAdapter(0U);
      m_second           = makeRc<D3D9Adapter>(*m_instance,
                                               first.getSwvkAdapter(),
                                               m_interface->getOptions(),
                                               m_interface->isExtended(),
                                               1U,
                                               dakt::string("DISPLAY1"));
      first.setAdapterGroup({&first, m_second.ptr()});
    }

    /// @returns Windowed parameters like those of the game, but smaller
    [[nodiscard]] auto parameters() const noexcept -> D3DPRESENT_PARAMETERS {
      constexpr VkExtent2D kExtent = {.width = 640U, .height = 480U};
      return gameParameters(m_window.handle(), kExtent);
    }

    /// @returns The parameters for full screen, without multisampling
    [[nodiscard]] auto fullscreenParameters() const noexcept -> D3DPRESENT_PARAMETERS {
      D3DPRESENT_PARAMETERS result = parameters();
      result.Windowed              = FALSE;
      result.MultiSampleType       = D3DMULTISAMPLE_NONE;
      return result;
    }

    /// @brief Creates the device, without bringing a window to the front as the interface does for
    ///        full screen
    /// @param [in,out] parameters One structure for each head
    /// @param ngxApi The runtime for DLAA
    auto create(D3DPRESENT_PARAMETERS*       parameters,
                DWORD                        flags  = D3DCREATE_HARDWARE_VERTEXPROCESSING,
                dakt::unique_ptr<SwvkNgxApi> ngxApi = createNgxApi()) -> HRESULT {
      D3D9Adapter& adapter = *m_interface->getAdapter(0U);
      m_device             = makeCom<D3D9DeviceEx>(*m_interface.ptr(),
                                                   adapter,
                                                   D3DDEVTYPE_HAL,
                                                   m_window.handle(),
                                                   flags,
                                                   adapter.getSwvkAdapter()->createDevice(),
                                                   dakt::move(ngxApi));
      return m_device->initialReset(parameters, nullptr);
    }

    /// @brief Creates the device with @ref parameters
    auto create() -> HRESULT {
      D3DPRESENT_PARAMETERS defaults = parameters();
      return create(&defaults);
    }

    void               destroy() { m_device = nullptr; }

    [[nodiscard]] auto operator->() const noexcept -> D3D9DeviceEx* { return m_device.ptr(); }

    [[nodiscard]] auto device() const noexcept -> D3D9DeviceEx* { return m_device.ptr(); }

    [[nodiscard]] auto interface9() const noexcept -> D3D9InterfaceEx* { return m_interface.ptr(); }

    [[nodiscard]] auto window() const noexcept -> HWND { return m_window.handle(); }

    /// @returns The implicit swap chain
    [[nodiscard]] auto swapChain(UINT index = 0U) const -> Com<IDirect3DSwapChain9> {
      Com<IDirect3DSwapChain9> result;
      m_device->GetSwapChain(index, &result);
      return result;
    }

    [[nodiscard]] auto backBuffer(UINT index = 0U) const -> Com<IDirect3DSurface9> {
      Com<IDirect3DSurface9> result;
      m_device->GetBackBuffer(0U, index, D3DBACKBUFFER_TYPE_MONO, &result);
      return result;
    }

    [[nodiscard]] auto present() const -> HRESULT {
      return m_device->Present(nullptr, nullptr, nullptr, nullptr);
    }

  private:
    /// @returns Number of worlds
    [[nodiscard]] static auto count() noexcept -> uint32t& {
      static uint32t instances = 0U;
      return instances;
    }

    HiddenWindow         m_window;
    Rc<SwvkInstance>     m_instance;
    Com<D3D9InterfaceEx> m_interface;
    Rc<D3D9Adapter>      m_second;
    Com<D3D9DeviceEx>    m_device;
};

} // namespace test::present9

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_D3D9_SWAPCHAIN_SETUP_HXX
