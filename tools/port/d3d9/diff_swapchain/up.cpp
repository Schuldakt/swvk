// Upstream half: the complete unmodified d3d9 and dxvk directories. Only the window system is a stand-in,
// in the place where upstream chooses between Win32 and SDL.
#include "d3d9/d3d9_annotation.h"
#include "d3d9/d3d9_interface.h"
#include "wsi/wsi_platform.h"
#include "shared.h"

static Wsi* g_wsi;

namespace dxvk {
Logger Logger::s_instance("up.log");
D3D9GlobalAnnotationList D3D9GlobalAnnotationList::s_instance; // in d3d9_main.cpp

namespace wsi {
std::optional<WsiDisplayMetadata> parseColorimetryInfo(const WsiEdidData&) { return std::nullopt; }

struct FakeDriver final : WsiDriver {
  static WsiMode conv(const Wsi::Mode& m) { return { m.width, m.height, { m.num, m.den }, m.bpp, m.interlaced }; }
  std::vector<const char*> getInstanceExtensions() override { return { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME }; }
  HMONITOR getDefaultMonitor() override { return HMONITOR(1); }
  HMONITOR enumMonitors(uint32_t i) override { return i ? nullptr : HMONITOR(1); }
  HMONITOR enumMonitors(const LUID**, uint32_t, uint32_t i) override { return enumMonitors(i); }
  bool getDisplayName(HMONITOR, WCHAR (&n)[32]) override { wcscpy_s(n, L"DISPLAY1"); return true; }
  bool getDesktopCoordinates(HMONITOR, RECT* r) override { *r = { 0, 0, LONG(Wsi::kDesktop.width), LONG(Wsi::kDesktop.height) }; return true; }
  bool getDisplayMode(HMONITOR, uint32_t i, WsiMode* m) override { *m = conv(Wsi::kDesktop); return !i; }
  bool getCurrentDisplayMode(HMONITOR, WsiMode* m) override { *m = conv(g_wsi->current); return true; }
  bool getDesktopDisplayMode(HMONITOR, WsiMode* m) override { *m = conv(Wsi::kDesktop); return true; }
  WsiEdidData getMonitorEdid(HMONITOR) override { return { }; }
  void getWindowSize(HWND h, uint32_t* w, uint32_t* e) override { uint32_t s[2]; g_wsi->size(h, s); if (w) *w = s[0]; if (e) *e = s[1]; }
  void resizeWindow(HWND h, DxvkWindowState*, uint32_t w, uint32_t e) override { g_wsi->add("resize %d %u %u", g_wsi->index(h), w, e); }
  void saveWindowState(HWND h, DxvkWindowState* s, bool style) override { g_wsi->add("save %d %d", g_wsi->index(h), style); s->win.style = g_wsi->index(h) + 100; }
  void restoreWindowState(HWND h, DxvkWindowState* s, bool c) override { g_wsi->add("restore %d %d %d", g_wsi->index(h), int(s->win.style), c); }
  bool setWindowMode(HMONITOR m, HWND, DxvkWindowState*, const WsiMode& w) override { return g_wsi->set(m, { w.width, w.height, w.refreshRate.numerator, w.refreshRate.denominator, w.bitsPerPixel, w.interlaced }); }
  bool enterFullscreenMode(HMONITOR m, HWND h, DxvkWindowState*, bool) override { g_wsi->add("enter %d %d", int(uintptr_t(m)), g_wsi->index(h)); return true; }
  bool leaveFullscreenMode(HWND h, DxvkWindowState* s) override { g_wsi->add("leave %d %d", g_wsi->index(h), int(s->win.style)); return true; }
  bool restoreDisplayMode() override { g_wsi->add("restore modes"); g_wsi->current = Wsi::kDesktop; return true; }
  HMONITOR getWindowMonitor(HWND) override { return HMONITOR(1); }
  bool isWindow(HWND h) override { return IsWindow(h); }
  bool isMinimized(HWND) override { return false; }
  bool isOccluded(HWND) override { return false; }
  void updateFullscreenWindow(HMONITOR m, HWND h, bool t) override { g_wsi->add("update %d %d %d", int(uintptr_t(m)), g_wsi->index(h), t); }
  VkResult createSurface(HWND h, PFN_vkGetInstanceProcAddr proc, VkInstance instance, VkSurfaceKHR* out) override {
    VkWin32SurfaceCreateInfoKHR info = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, nullptr, 0, GetModuleHandleW(nullptr), h };
    return reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(proc(instance, "vkCreateWin32SurfaceKHR"))(instance, &info, nullptr, out);
  }
};
WsiBootstrap Win32WSI = { "Win32", [](WsiDriver** d) { *d = new FakeDriver(); return true; } };
}
}

extern "C" IDirect3D9Ex* upCreate(bool extended, Wsi* wsi) {
  g_wsi = wsi;
  return dxvk::ref(new dxvk::D3D9InterfaceEx(extended, nullptr, 0));
}
