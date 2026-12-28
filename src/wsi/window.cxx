/// @file window.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Window size, style and fullscreen handling
/// @version 0.1
/// @date 2026-12-25

#include <core/config>
#include <core/error>
#include <core/result>

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstring>
#include <format>
#include <span>
#include <string>

#include <com/include.hxx>
#include <log/log.hxx>
#include <util/gdi.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>
#include <wsi/monitor.hxx>
#include <wsi/window.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace wsi {

namespace {

/// @brief Tick count at which the window passed to @ref isOccluded was last in the foreground,
///        0 if that has not been seen since it entered fullscreen
auto lastForegroundTimestamp() noexcept -> dakt::atomic<uint64t>& {
  static dakt::atomic<uint64t> timestamp = {0U};
  return timestamp;
}

/// @brief Reads a member of DEVMODEW that sits inside one of its unions
template <typename T> auto readField(const DEVMODEW& mode, usize offset) noexcept -> T {
  T value = {};
  dakt::memcpy(&value, dakt::as_bytes(dakt::span(&mode, 1U)).subspan(offset).data(), sizeof(T));
  return value;
}

/// @returns The device name of a monitor, empty if the monitor cannot be queried
auto monitorDeviceName(HMONITOR monitor) -> dakt::wstring {
  const auto Name = getDisplayName(monitor);
  return Name ? *Name : dakt::wstring();
}

auto getMonitorDisplayMode(HMONITOR monitor, DWORD modeNumber, DEVMODEW& mode) -> bool {
  const dakt::wstring Device = monitorDeviceName(monitor);
  return !Device.empty() && ::EnumDisplaySettingsW(Device.c_str(), modeNumber, &mode) != 0;
}

/// @returns Whether @p current already is the mode that @p wanted asks for
auto isSameMode(const DEVMODEW& current, const DEVMODEW& wanted) noexcept -> bool {
  bool same = current.dmPelsWidth
              == wanted.dmPelsWidth
              && current.dmPelsHeight
              == wanted.dmPelsHeight
              && current.dmBitsPerPel
              == wanted.dmBitsPerPel;

  if ((wanted.dmFields & DM_DISPLAYFREQUENCY) != 0U) {
    same = same && current.dmDisplayFrequency == wanted.dmDisplayFrequency;
  }

  if ((wanted.dmFields & DM_DISPLAYFLAGS) != 0U) {
    constexpr usize kOffset = offsetof(DEVMODEW, dmDisplayFlags);
    same = same && readField<DWORD>(current, kOffset) == readField<DWORD>(wanted, kOffset);
  }

  if ((wanted.dmFields & DM_DISPLAYORIENTATION) != 0U) {
    constexpr usize kOffset = offsetof(DEVMODEW, dmDisplayOrientation);
    same = same && readField<DWORD>(current, kOffset) == readField<DWORD>(wanted, kOffset);
  }

  if ((wanted.dmFields & DM_POSITION) != 0U) {
    constexpr usize kOffset = offsetof(DEVMODEW, dmPosition);
    const auto      Current = readField<POINTL>(current, kOffset);
    const auto      Wanted  = readField<POINTL>(wanted, kOffset);
    same                    = same && Current.x == Wanted.x && Current.y == Wanted.y;
  }

  return same;
}

auto setMonitorDisplayMode(HMONITOR monitor, DEVMODEW& mode) -> dakt::Result<void> {
  const dakt::wstring Device = monitorDeviceName(monitor);

  if (Device.empty()) {
    return dakt::err(dakt::CoreError::kNotFound);
  }

  Logger::info(dakt::format("Setting display mode: {}x{}@{}",
                            mode.dmPelsWidth,
                            mode.dmPelsHeight,
                            mode.dmDisplayFrequency));

  DEVMODEW current = {};
  current.dmSize   = sizeof(current);

  if (getMonitorDisplayMode(monitor, ENUM_CURRENT_SETTINGS, current) && isSameMode(current, mode)) {
    return dakt::ok();
  }

  LONG status = ::ChangeDisplaySettingsExW(Device.c_str(), &mode, nullptr, CDS_FULLSCREEN, nullptr);

  if (status != DISP_CHANGE_SUCCESSFUL) {
    // Try again and let the system pick the refresh rate
    mode.dmFields &= ~static_cast<DWORD>(DM_DISPLAYFREQUENCY);
    status = ::ChangeDisplaySettingsExW(Device.c_str(), &mode, nullptr, CDS_FULLSCREEN, nullptr);
  }

  if (status != DISP_CHANGE_SUCCESSFUL) {
    return dakt::err(dakt::CoreError::kUnsupported);
  }

  return dakt::ok();
}

auto CALLBACK restoreDisplayModeCallback(HMONITOR monitor,
                                         HDC /*dc*/,
                                         LPRECT /*rect*/,
                                         LPARAM param) -> BOOL {
  auto*    pSuccess = dakt::bit_cast<bool*>(param);

  DEVMODEW devMode  = {};
  devMode.dmSize    = sizeof(devMode);

  if (!getMonitorDisplayMode(monitor, ENUM_REGISTRY_SETTINGS, devMode)) {
    *pSuccess = false;
    return FALSE;
  }

  Logger::info(dakt::format("Restoring display mode: {}x{}@{}",
                            devMode.dmPelsWidth,
                            devMode.dmPelsHeight,
                            devMode.dmDisplayFrequency));

  if (!setMonitorDisplayMode(monitor, devMode)) {
    *pSuccess = false;
    return FALSE;
  }

  return TRUE;
}

/// @returns The rectangle a monitor covers on the desktop, empty if it cannot be queried
auto monitorRect(HMONITOR monitor) -> RECT {
  const auto Rect = getDesktopCoordinates(monitor);
  return Rect ? *Rect : RECT{};
}

} // namespace

auto getWindowSize(HWND window) -> WsiSize {
  RECT rect = {};
  ::GetClientRect(window, &rect);

  const LONG lStyle = ::GetWindowLongW(window, GWL_STYLE);

  // A child window can't have a menu, and ::GetMenu returns are undefined in these cases,
  // apparently
  if ((lStyle & WS_CHILD) == 0 && ::GetMenu(window) != nullptr) {
    const LONG lExStyle   = ::GetWindowLongW(window, GWL_EXSTYLE);

    RECT       rectNoMenu = {};
    ::AdjustWindowRectEx(&rectNoMenu, lStyle, FALSE, lExStyle);

    // If we have a menu attached to the window, yet no rect adjustments are made to account for
    // its presence, then the menu is not currently drawn, but still reserves height in
    // ::GetClientRect
    if (rectNoMenu.bottom
        == 0
        && rectNoMenu.right
        == 0
        && rectNoMenu.top
        == 0
        && rectNoMenu.left
        == 0) {
      ::AdjustWindowRectEx(&rect, lStyle, TRUE, lExStyle);
    }
  }

  return {
   .width  = static_cast<uint32t>(rect.right - rect.left),
   .height = static_cast<uint32t>(rect.bottom - rect.top),
  };
}

void resizeWindow(HWND window, uint32t width, uint32t height) {
  // Adjust window position and size
  RECT newRect = {};
  RECT oldRect = {};

  ::GetWindowRect(window, &oldRect);
  ::SetRect(&newRect, 0, 0, static_cast<int>(width), static_cast<int>(height));
  ::AdjustWindowRectEx(
    &newRect, ::GetWindowLongW(window, GWL_STYLE), FALSE, ::GetWindowLongW(window, GWL_EXSTYLE));

  ::MoveWindow(window,
               oldRect.left,
               oldRect.top,
               newRect.right - newRect.left,
               newRect.bottom - newRect.top,
               TRUE);
}

void saveWindowState(HWND window, WindowState& state, bool saveStyle) {
  if (saveStyle) {
    state.style   = ::GetWindowLongW(window, GWL_STYLE);
    state.exstyle = ::GetWindowLongW(window, GWL_EXSTYLE);
  }

  ::GetWindowRect(window, &state.rect);
}

void restoreWindowState(HWND window, const WindowState& state, bool restoreCoordinates) {
  UINT flags = SWP_FRAMECHANGED | SWP_NOACTIVATE;

  if (!restoreCoordinates) {
    flags |= SWP_NOSIZE | SWP_NOMOVE;
  }

  ::SetWindowPos(window,
                 (state.exstyle & WS_EX_TOPMOST) != 0 ? HWND_TOPMOST : HWND_NOTOPMOST,
                 state.rect.left,
                 state.rect.top,
                 state.rect.right - state.rect.left,
                 state.rect.bottom - state.rect.top,
                 flags);
}

auto setWindowMode(HMONITOR monitor, const WsiMode& mode) -> dakt::Result<void> {
  DEVMODEW devMode     = {};
  devMode.dmSize       = sizeof(devMode);
  devMode.dmFields     = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
  devMode.dmPelsWidth  = mode.width;
  devMode.dmPelsHeight = mode.height;
  devMode.dmBitsPerPel = mode.bitsPerPixel;

  if (mode.refreshRate.numerator != 0U) {
    devMode.dmFields           |= DM_DISPLAYFREQUENCY;
    devMode.dmDisplayFrequency  = mode.refreshRate.numerator / mode.refreshRate.denominator;
  }

  return setMonitorDisplayMode(monitor, devMode);
}

void enterFullscreenMode(HMONITOR monitor, HWND window, WindowState& state) {
  const RECT Rect = monitorRect(monitor);
  gdi::setPresentRect(window, Rect);

  ::GetWindowRect(window, &state.rect);

  // Change the window flags to remove the decoration etc.
  LONG style    = ::GetWindowLongW(window, GWL_STYLE);
  LONG exstyle  = ::GetWindowLongW(window, GWL_EXSTYLE);

  style        &= ~WS_OVERLAPPEDWINDOW;
  exstyle      &= ~WS_EX_OVERLAPPEDWINDOW;

  ::SetWindowLongW(window, GWL_STYLE, style);
  ::SetWindowLongW(window, GWL_EXSTYLE, exstyle);

  ::SetWindowPos(window,
                 HWND_TOPMOST,
                 Rect.left,
                 Rect.top,
                 Rect.right - Rect.left,
                 Rect.bottom - Rect.top,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);

  lastForegroundTimestamp() = 0U;
}

void leaveFullscreenMode(HWND window, const WindowState& state) {
  // Only restore the window style if the application hasn't changed them. This is in line with
  // what native DXGI does.
  const LONG lCurStyle   = ::GetWindowLongW(window, GWL_STYLE) & ~WS_VISIBLE;
  const LONG lCurExstyle = ::GetWindowLongW(window, GWL_EXSTYLE) & ~WS_EX_TOPMOST;

  if (lCurStyle
      == (state.style & ~(WS_VISIBLE | WS_OVERLAPPEDWINDOW))
      && lCurExstyle
      == (state.exstyle & ~(WS_EX_TOPMOST | WS_EX_OVERLAPPEDWINDOW))) {
    ::SetWindowLongW(window, GWL_STYLE, state.style);
    ::SetWindowLongW(window, GWL_EXSTYLE, state.exstyle);
  }

  gdi::setPresentRect(window, RECT{});
}

auto restoreDisplayMode() -> dakt::Result<void> {
  bool       success = true;

  const bool bEnumerated =
    ::EnumDisplayMonitors(
      nullptr, nullptr, &restoreDisplayModeCallback, dakt::bit_cast<LPARAM>(&success))
    != 0;

  if (!bEnumerated || !success) {
    return dakt::err(dakt::CoreError::kUnknown);
  }

  return dakt::ok();
}

auto getWindowMonitor(HWND window) noexcept -> HMONITOR {
  RECT windowRect = {};
  ::GetWindowRect(window, &windowRect);

  const POINT Center = {
   .x = (windowRect.left + windowRect.right) / 2,
   .y = (windowRect.top + windowRect.bottom) / 2,
  };

  return ::MonitorFromPoint(Center, MONITOR_DEFAULTTOPRIMARY);
}

auto isWindow(HWND window) noexcept -> bool {
  return ::IsWindow(window) != 0;
}

auto isMinimized(HWND window) noexcept -> bool {
  return (::GetWindowLongW(window, GWL_STYLE) & WS_MINIMIZE) != 0;
}

auto isOccluded(HWND window) noexcept -> bool {
  // How long a window may be out of the foreground, in milliseconds
  constexpr uint64t kGracePeriod = 100U;

  if (::GetForegroundWindow() == window) {
    lastForegroundTimestamp() = ::GetTickCount64();
    return false;
  }

  const uint64t Last = lastForegroundTimestamp();
  return Last != 0U && ::GetTickCount64() - Last > kGracePeriod;
}

void updateFullscreenWindow(HMONITOR monitor, HWND window, bool forceTopmost) {
  const RECT Bounds = monitorRect(monitor);
  gdi::setPresentRect(window, Bounds);

  // In D3D9, changing display modes re-forces the window to become top most, whereas in DXGI,
  // it does not.
  if (forceTopmost) {
    ::SetWindowPos(window,
                   HWND_TOPMOST,
                   Bounds.left,
                   Bounds.top,
                   Bounds.right - Bounds.left,
                   Bounds.bottom - Bounds.top,
                   SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
  } else {
    ::MoveWindow(window,
                 Bounds.left,
                 Bounds.top,
                 Bounds.right - Bounds.left,
                 Bounds.bottom - Bounds.top,
                 TRUE);
  }
}

auto createSurface(HWND                      window,
                   PFN_vkGetInstanceProcAddr getInstanceProcAddr,
                   VkInstance                instance,
                   VkSurfaceKHR*             surface) -> VkResult {
  auto* pfnCreateSurface = util::functionCast<PFN_vkCreateWin32SurfaceKHR>(
    getInstanceProcAddr(instance, "vkCreateWin32SurfaceKHR"));

  if (pfnCreateSurface == nullptr) {
    return VK_ERROR_FEATURE_NOT_PRESENT;
  }

  VkWin32SurfaceCreateInfoKHR info = {};
  info.sType                       = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
  info.hinstance = dakt::bit_cast<HINSTANCE>(::GetWindowLongPtrW(window, GWLP_HINSTANCE));
  info.hwnd      = window;

  return pfnCreateSurface(instance, &info, nullptr, surface);
}

} // namespace wsi

DAKTLIB_END_NAMESPACE_SWVK
