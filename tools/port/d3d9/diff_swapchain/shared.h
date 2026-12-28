// Between the halves of the comparison of swap chains and resets. The SDK and plain types only: the
// halves are compiled against different headers.
#pragma once
#include <windows.h>
#include <d3d9.h>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// The window system of one side. Nothing here touches a window or a display.
struct Wsi {
  struct Mode { uint32_t width, height, num, den, bpp; bool interlaced; };
  static constexpr Mode kDesktop = { 1920, 1080, 60000, 1000, 32, false };

  std::vector<std::string> log;
  Mode     current = kDesktop;
  HWND     windows[4] = { };
  uint32_t sizes[4][2] = { };

  int  index(HWND h) const { for (int i = 0; i < 4; i++) if (windows[i] == h) return i; return h ? -2 : -1; }
  void size(HWND h, uint32_t* s) const { int i = index(h); s[0] = i < 0 ? 0 : sizes[i][0]; s[1] = i < 0 ? 0 : sizes[i][1]; }
  template <typename... A> void add(const char* f, A... a) { char t[160]; snprintf(t, sizeof(t), f, a...); log.push_back(t); }

  // No display has a mode with an odd width
  bool set(HMONITOR m, const Mode& mode) {
    add("mode %d %ux%u %u/%u %u %d", int(uintptr_t(m)), mode.width, mode.height, mode.num, mode.den, mode.bpp, mode.interlaced);
    if (mode.width & 1) return false;
    current.width = mode.width; current.height = mode.height;
    if (mode.num) { current.num = mode.num; current.den = mode.den; }
    return true;
  }
};

// Upstream takes its options from DXVK_CONFIG, the port from SWVK_CONFIG
extern "C" IDirect3D9Ex* upCreate(bool extended, Wsi* wsi);
extern "C" IDirect3D9Ex* portCreate(bool extended, Wsi* wsi);
