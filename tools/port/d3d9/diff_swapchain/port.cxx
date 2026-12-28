// The port's half: the complete library with the same stand-in for the window system as up.cpp
#include <core/config>
#include <core/error>
#include <core/result>
#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/interface.hxx>
#include <log/log.hxx>
#include <wsi/monitor.hxx>
#include <wsi/window.hxx>
#include "shared.h"

static Wsi* g_wsi;

DAKTLIB_BEGIN_NAMESPACE_SWVK
Logger Logger::instance("port.log");

namespace wsi {
static WsiMode conv(const Wsi::Mode& m) { return { m.width, m.height, { m.num, m.den }, m.bpp, m.interlaced }; }
static HMONITOR first() { return HMONITOR(1); }
auto getDefaultMonitor() noexcept -> HMONITOR { return first(); }
auto enumMonitors(uint32t i) noexcept -> HMONITOR { return i ? nullptr : first(); }
auto enumDisplays(bool) -> dakt::vector<dakt::string> { return { "DISPLAY1" }; }
auto getDisplayName(HMONITOR) -> dakt::Result<dakt::wstring> { return dakt::wstring(L"DISPLAY1"); }
auto getDesktopCoordinates(HMONITOR) -> dakt::Result<RECT> { return RECT{ 0, 0, LONG(Wsi::kDesktop.width), LONG(Wsi::kDesktop.height) }; }
auto getDisplayMode(HMONITOR, uint32t i) -> dakt::Result<WsiMode> { if (i) return dakt::err(dakt::CoreError::kNotFound); return conv(Wsi::kDesktop); }
auto getCurrentDisplayMode(HMONITOR) -> dakt::Result<WsiMode> { return conv(g_wsi->current); }
auto getDesktopDisplayMode(HMONITOR) -> dakt::Result<WsiMode> { return conv(Wsi::kDesktop); }
auto getMonitorClientSize(HMONITOR) -> WsiSize { return { Wsi::kDesktop.width, Wsi::kDesktop.height }; }
auto getWindowSize(HWND h) -> WsiSize { uint32_t s[2]; g_wsi->size(h, s); return { s[0], s[1] }; }
void resizeWindow(HWND h, uint32t w, uint32t e) { g_wsi->add("resize %d %u %u", g_wsi->index(h), w, e); }
void saveWindowState(HWND h, WindowState& s, bool style) { g_wsi->add("save %d %d", g_wsi->index(h), style); s.style = g_wsi->index(h) + 100; }
void restoreWindowState(HWND h, const WindowState& s, bool c) { g_wsi->add("restore %d %d %d", g_wsi->index(h), int(s.style), c); }
auto setWindowMode(HMONITOR m, const WsiMode& w) -> dakt::Result<void> {
  if (!g_wsi->set(m, { w.width, w.height, w.refreshRate.numerator, w.refreshRate.denominator, w.bitsPerPixel, w.interlaced })) return dakt::err(dakt::CoreError::kUnsupported);
  return dakt::ok();
}
void enterFullscreenMode(HMONITOR m, HWND h, WindowState&) { g_wsi->add("enter %d %d", int(uintptr_t(m)), g_wsi->index(h)); }
void leaveFullscreenMode(HWND h, const WindowState& s) { g_wsi->add("leave %d %d", g_wsi->index(h), int(s.style)); }
auto restoreDisplayMode() -> dakt::Result<void> { g_wsi->add("restore modes"); g_wsi->current = Wsi::kDesktop; return dakt::ok(); }
auto getWindowMonitor(HWND) noexcept -> HMONITOR { return first(); }
auto isWindow(HWND h) noexcept -> bool { return IsWindow(h); }
auto isMinimized(HWND) noexcept -> bool { return false; }
auto isOccluded(HWND) noexcept -> bool { return false; }
void updateFullscreenWindow(HMONITOR m, HWND h, bool t) { g_wsi->add("update %d %d %d", int(uintptr_t(m)), g_wsi->index(h), t); }
auto createSurface(HWND h, PFN_vkGetInstanceProcAddr proc, VkInstance instance, VkSurfaceKHR* out) -> VkResult {
  VkWin32SurfaceCreateInfoKHR info = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, nullptr, 0, GetModuleHandleW(nullptr), h };
  return reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(proc(instance, "vkCreateWin32SurfaceKHR"))(instance, &info, nullptr, out);
}
}
DAKTLIB_END_NAMESPACE_SWVK

extern "C" IDirect3D9Ex* portCreate(bool extended, Wsi* wsi) {
  g_wsi = wsi;
  return dakt::swvk::makeCom<dakt::swvk::D3D9InterfaceEx>(extended).ref();
}
