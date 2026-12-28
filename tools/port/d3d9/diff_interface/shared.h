// Between the two halves of the comparison of the Direct3D 9 interface. Plain types and the SDK only: the
// halves are compiled against different headers.
#pragma once
#include <windows.h>
#include <d3d9.h>
#include <cstdint>

struct Card {
  uint32_t vendorId, deviceId, driverId, colorCounts, depthCounts, depthBounds, feedbackLoop;
  uint8_t  uuid[16], luid[8];
  float    pointSize;
  char     name[32];
};

struct World {
  uint32_t seed;
  // One card like the one of the trace, with fixed features
  bool     full;
  uint32_t cardCount;
  Card     cards[4];
};

extern World g_world;

extern "C" {
// Both sides use these in place of the driver
uint64_t      worldFeatures(uint32_t card, uint32_t format, bool linear);
uint32_t      worldSamples(uint32_t card, uint32_t format, uint32_t type, uint32_t tiling, uint32_t usage, uint32_t flags);

// Upstream. The options come from the environment variable DXVK_CONFIG.
IDirect3D9Ex* upCreate(bool extended);
// 0: ValidatePresentationParameters, 1: with the mode, 2: ValidateAdapterGroupParameters
HRESULT       upValidate(IDirect3D9Ex* d3d9, int kind, const D3DPRESENT_PARAMETERS* p, const D3DDISPLAYMODEEX* mode, HWND window, UINT heads);
uint32_t      upDeviceCreations();
}
