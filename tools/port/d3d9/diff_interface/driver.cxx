// Port half and driver: random worlds of graphics cards, displays and options, and random calls to the
// interfaces of both sides, whose results and outputs have to be the same. See run.sh.
#include <core/config>

#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <d3d9/interface_queries.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <swtor-vk/instance.hxx>
#include <vulkan/loader.hxx>

#include "shared.h"

World g_world;

// The displays, for both sides: this replaces the import of the function
struct Display { char name[32]; DWORD flags; };
static std::vector<Display> g_displays;
static BOOL WINAPI fakeEnumDisplayDevices(LPCSTR, DWORD i, PDISPLAY_DEVICEA out, DWORD) {
  if (i >= g_displays.size()) return FALSE;
  strcpy(out->DeviceName, g_displays[i].name); out->StateFlags = g_displays[i].flags; return TRUE;
}
extern "C" decltype(&EnumDisplayDevicesA) __imp_EnumDisplayDevicesA = &fakeEnumDisplayDevices;

// In some worlds the displays also have monitors of their own. Those have no display modes, except for the
// first one, whose name is the one of a real monitor.
static bool g_monitors;
static BOOL WINAPI fakeEnumDisplayMonitors(HDC dc, LPCRECT rect, MONITORENUMPROC proc, LPARAM data) {
  static const auto real = decltype(&EnumDisplayMonitors)(GetProcAddress(GetModuleHandleA("user32.dll"), "EnumDisplayMonitors"));
  if (!g_monitors) return real(dc, rect, proc, data);
  for (size_t i = 0; i < g_displays.size(); i++) { RECT r = {LONG(i) * 100, 0, LONG(i) * 100 + 100, 100}; if ((g_displays[i].flags & 1) && !proc(HMONITOR(i + 1), nullptr, &r, data)) return TRUE; }
  return TRUE;
}
static BOOL WINAPI fakeGetMonitorInfo(HMONITOR monitor, LPMONITORINFO out) {
  static const auto real = decltype(&GetMonitorInfoW)(GetProcAddress(GetModuleHandleA("user32.dll"), "GetMonitorInfoW"));
  const auto i = uintptr_t(monitor) - 1;
  if (i >= 16) return real(monitor, out);
  if (i >= g_displays.size()) return FALSE;
  mbstowcs(reinterpret_cast<MONITORINFOEXW*>(out)->szDevice, g_displays[i].name, 32); out->rcMonitor = {LONG(i) * 100, 0, LONG(i) * 100 + 100, 100}; return TRUE;
}
extern "C" decltype(&EnumDisplayMonitors) __imp_EnumDisplayMonitors = &fakeEnumDisplayMonitors;
extern "C" decltype(&GetMonitorInfoW)     __imp_GetMonitorInfoW     = &fakeGetMonitorInfo;

static uint32_t mix(uint64_t v) { v = (v ^ g_world.seed) * 0x9e3779b97f4a7c15ull; v ^= v >> 29; v *= 0xbf58476d1ce4e5b9ull; return uint32_t(v >> 32); }
extern "C" uint64_t worldFeatures(uint32_t card, uint32_t format, bool linear) {
  // As on the card of the trace: no packed YUV, and block-compressed formats can only be sampled
  if (g_world.full && (format == VK_FORMAT_G8B8G8R8_422_UNORM || format == VK_FORMAT_B8G8R8G8_422_UNORM)) return 0;
  if (g_world.full) return format >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && format <= VK_FORMAT_BC7_SRGB_BLOCK ? VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT : ~0ull;
  uint32_t r = mix(format * 8ull + card * 2 + linear); return uint64_t(~(r & r >> 7)) & (linear && r % 3 ? 0u : ~0u);
}
extern "C" uint32_t worldSamples(uint32_t card, uint32_t format, uint32_t type, uint32_t tiling, uint32_t usage, uint32_t flags) {
  return g_world.full ? 0xf : mix(uint64_t(format) * 7919 + usage * 31ull + flags * 1009ull + type * 3ull + tiling + card * 77777ull) & 0x7f;
}

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake;
std::mt19937_64 G;
auto rnd(uint32t n) -> uint32t { return uint32t(G() % n); }
auto chance(uint32t p) -> bool { return rnd(100) < p; }
template <typename T, usize N> auto pick(const T (&a)[N]) -> T { return a[rnd(N)]; }

std::map<std::string, std::pair<uint64t, uint64t>> g_results;
std::map<uint32t, uint64t>                         g_codes;
int                                                g_shown = 0;

void check(const char* what, bool ok, const std::string& detail = {}) {
  auto& r = g_results[what]; r.first++;
  if (!ok) { r.second++; if (g_shown++ < 30) printf("MISMATCH %s %s\n", what, detail.c_str()); }
}
void result(const char* what, HRESULT a, HRESULT b, const std::string& detail = {}) {
  g_codes[uint32t(a)]++; check(what, a == b, a == b ? detail : dakt::format("{:x} {:x} {}", uint32t(a), uint32t(b), detail));
}
template <typename T> void bytes(const char* what, const T& a, const T& b) { check(what, !memcmp(&a, &b, sizeof(T))); }

auto cardOf(VkPhysicalDevice h) -> uint32t { return uint32t(static_cast<fake::Device*>(static_cast<void*>(h)) - fake::driver().devices.data()); }

VKAPI_ATTR void VKAPI_CALL getFormatProperties(VkPhysicalDevice h, VkFormat format, VkFormatProperties2* out) {
  for (auto* p = static_cast<VkBaseOutStructure*>(out->pNext); p; p = p->pNext)
    if (p->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
      auto& f = *reinterpret_cast<VkFormatProperties3*>(p);
      f.optimalTilingFeatures = worldFeatures(cardOf(h), format, false); f.linearTilingFeatures = worldFeatures(cardOf(h), format, true); f.bufferFeatures = 0;
    }
}
VKAPI_ATTR auto VKAPI_CALL getImageFormatProperties(VkPhysicalDevice h, const VkPhysicalDeviceImageFormatInfo2* i, VkImageFormatProperties2* out) -> VkResult {
  out->imageFormatProperties.sampleCounts = worldSamples(cardOf(h), i->format, i->type, i->tiling, i->usage, i->flags);
  return out->imageFormatProperties.sampleCounts ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED;
}
VKAPI_ATTR auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name) -> PFN_vkVoidFunction {
  if (dakt::string_view(name).starts_with("vkGetPhysicalDeviceFormatProperties2")) return reinterpret_cast<PFN_vkVoidFunction>(&getFormatProperties);
  if (dakt::string_view(name).starts_with("vkGetPhysicalDeviceImageFormatProperties2")) return reinterpret_cast<PFN_vkVoidFunction>(&getImageFormatProperties);
  return fake::getInstanceProcAddr(instance, name);
}
void adjustProperties(VkPhysicalDeviceProperties2& p) {
  // The device ID has the number of the card in its lowest bits
  const Card& c = g_world.cards[p.properties.deviceID & 3];
  p.properties.limits.framebufferColorSampleCounts = c.colorCounts; p.properties.limits.framebufferDepthSampleCounts = c.depthCounts;
  p.properties.limits.pointSizeRange[1] = c.pointSize;
  if (auto* v = fake::findStruct<VkPhysicalDeviceVulkan11Properties>(p.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES)) {
    memcpy(v->deviceUUID, c.uuid, 16); memcpy(v->deviceLUID, c.luid, 8); v->deviceLUIDValid = VK_TRUE;
  }
}
// The features have no card, so all cards of a world are the same in this
void adjustFeatures(VkPhysicalDeviceFeatures2& f) {
  f.features.depthBounds = g_world.cards[0].depthBounds;
  if (auto* v = fake::findStruct<VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT>(f.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT))
    v->attachmentFeedbackLoopLayout = g_world.cards[0].feedbackLoop;
}

const uint32t kVendors[] = {0x1002, 0x10de, 0x8086, 0x5143};
std::vector<uint32t> g_formats;

void makeWorld(bool full) {
  static const uint32t drivers[] = {VK_DRIVER_ID_NVIDIA_PROPRIETARY, VK_DRIVER_ID_MESA_NVK, VK_DRIVER_ID_MESA_RADV};
  g_world = {}; g_world.seed = uint32t(G()); g_world.full = full; g_world.cardCount = full ? 1 : 1 + rnd(4);
  uint32t bounds = full || chance(50), loop = chance(50);
  fake::driver().devices.clear();
  for (uint32t i = 0; i < g_world.cardCount; i++) {
    Card& c = g_world.cards[i];
    c = {full ? 0x10deu : pick(kVendors), rnd(16000) * 4 + i, full ? uint32t(VK_DRIVER_ID_NVIDIA_PROPRIETARY) : pick(drivers), full ? 0xfu : 1u | rnd(64), full ? 0xfu : 1u | rnd(64), bounds, loop};
    for (auto& v : c.uuid) v = uint8t(G()); for (auto& v : c.luid) v = uint8t(G());
    c.pointSize = float(rnd(100)); snprintf(c.name, 32, "Card %u", rnd(1000));
    fake::Device d; d.name = c.name; d.vendorId = c.vendorId; d.deviceId = c.deviceId; d.driverId = VkDriverId(c.driverId);
    d.adjustProperties = &adjustProperties; d.adjustFeatures = &adjustFeatures; d.extensions.push_back(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
    fake::driver().devices.push_back(d);
  }
  fake::driver().deviceCreateFailures = 1 << 30;

  g_displays.clear(); g_monitors = !full && chance(50);
  uint32t count = full ? 1 : 1 + rnd(5), primary = rnd(count);
  for (uint32t i = 0; i < count; i++) {
    Display d = {}; snprintf(d.name, 32, "\\\\.\\DISPLAY%u", i + 1);
    d.flags = (i == primary || chance(70) ? DISPLAY_DEVICE_ATTACHED_TO_DESKTOP : 0) | (i == primary ? DISPLAY_DEVICE_PRIMARY_DEVICE : 0) | (i != primary && chance(15) ? DISPLAY_DEVICE_MIRRORING_DRIVER : 0);
    g_displays.push_back(d);
  }

  std::string config;
  if (!full) {
    auto option = [&](const char* name, const char* value) { auto item = dakt::format("d3d9.{} = {};", name, value); if (config.size() + item.size() < 260) config += item; }; // upstream truncates longer ones
    for (const char* n : {"enumerateByDisplays", "adapterGroups", "hideNvidiaGpu", "hideAmdGpu", "hideIntelGpu", "supportDFFormats", "supportX4R4G4B4", "useD32forD24", "disableA8RT", "modeCountCompatibility"})
      if (chance(40)) option(n, chance(50) ? "True" : "False");
    if (chance(40)) option("shaderModel", std::to_string(rnd(4)).c_str());
    if (chance(20)) option("customVendorId", pick({"10de", "1002", "8086"}));
    if (chance(20)) option("customDeviceId", "1234");
    if (chance(20)) option("customDeviceDesc", "Custom");
    if (chance(20)) option("forceAspectRatio", pick({"16:9", "4:3", "7:1"}));
    if (chance(20)) option("forceRefreshRate", pick({"60", "144", "77"}));
  }
  SetEnvironmentVariableA("DXVK_CONFIG", config.c_str()); SetEnvironmentVariableA("SWVK_CONFIG", config.c_str());
}

auto format() -> D3DFORMAT { return D3DFORMAT(chance(97) ? g_formats[rnd(uint32t(g_formats.size()))] : uint32t(G())); }
auto display() -> D3DFORMAT { return chance(80) ? D3DFMT_X8R8G8B8 : pick({D3DFMT_R5G6B5, D3DFMT_A2R10G10B10, D3DFMT_X1R5G5B5, D3DFMT_A8R8G8B8, D3DFMT_UNKNOWN}); }

auto parameters() -> D3DPRESENT_PARAMETERS {
  static HWND windows[] = {GetDesktopWindow(), GetShellWindow(), HWND(8), HWND(16), HWND(24), nullptr};
  static const UINT intervals[] = {0, 1, 2, 4, 8, 0x80000000u, 3, 16, 0x80000001u};
  bool fine = chance(60);
  return {.BackBufferWidth = 640u + 16 * rnd(2), .BackBufferHeight = 480u + 16 * rnd(2), .BackBufferFormat = pick({D3DFMT_A8R8G8B8, D3DFMT_X8R8G8B8}), .BackBufferCount = fine ? rnd(2) : rnd(33),
    .MultiSampleType = D3DMULTISAMPLE_NONE, .MultiSampleQuality = 0, .SwapEffect = D3DSWAPEFFECT(fine ? 1 + rnd(3) : rnd(8)), .hDeviceWindow = pick(windows), .Windowed = BOOL(chance(40)),
    .EnableAutoDepthStencil = BOOL(chance(80)), .AutoDepthStencilFormat = chance(85) ? D3DFMT_D24S8 : D3DFMT_D16, .Flags = 0, .FullScreen_RefreshRateInHz = 0, .PresentationInterval = fine ? pick({0u, 1u, 0x80000000u}) : pick(intervals)};
}

struct Pair {
  Com<D3D9InterfaceEx> port; IDirect3D9Ex* up;
  uint32t portCreations() const { return uint32t(fake::driver().deviceCreateCalls); }
};

void checkCalls(Pair& p, int calls, bool extended) {
  IDirect3D9Ex& a = *p.up; IDirect3D9Ex& b = *p.port.ptr();
  const UINT count = a.GetAdapterCount();
  check("GetAdapterCount", count == b.GetAdapterCount(), dakt::format("{} {}, {} cards", count, b.GetAdapterCount(), g_world.cardCount));

  for (UINT i = 0; i < count + 1; i++) {
    D3DADAPTER_IDENTIFIER9 ia, ib; memset(&ia, 0xcd, sizeof(ia)); memset(&ib, 0xcd, sizeof(ib));
    result("GetAdapterIdentifier", a.GetAdapterIdentifier(i, 0, &ia), b.GetAdapterIdentifier(i, 0, &ib));
    if (i >= count) bytes("identifier", ia, ib); else check("identifier", !strcmp(ia.Description, ib.Description) && !strcmp(ia.Driver, ib.Driver) && !strcmp(ia.DeviceName, ib.DeviceName) && !memcmp(&ia.DriverVersion, &ib.DriverVersion, sizeof(ia) - offsetof(D3DADAPTER_IDENTIFIER9, DriverVersion)));
    check("GetAdapterMonitor", a.GetAdapterMonitor(i) == b.GetAdapterMonitor(i));
    LUID la = {}, lb = {}; result("GetAdapterLUID", a.GetAdapterLUID(i, &la), b.GetAdapterLUID(i, &lb)); bytes("LUID", la, lb);
    result("GetAdapterLUID", a.GetAdapterLUID(i, nullptr), b.GetAdapterLUID(i, nullptr));
    for (uint32t type = 0; type < 6; type++) {
      D3DCAPS9 ca, cb; memset(&ca, 0xcd, sizeof(ca)); memset(&cb, 0xcd, sizeof(cb));
      result("GetDeviceCaps", a.GetDeviceCaps(i, D3DDEVTYPE(type), &ca), b.GetDeviceCaps(i, D3DDEVTYPE(type), &cb)); bytes("caps", ca, cb);
    }
    D3DDISPLAYMODE ma = {}, mb = {};
    // Intended: a monitor without a mode has its size and an unknown refresh rate. Upstream fails.
    auto noMode = [&](HRESULT ra, HRESULT rb, UINT w, UINT h, UINT rate) { return i < count && g_monitors && ra == D3DERR_INVALIDCALL && rb == D3D_OK && w == 100 && h == 100 && rate == 0; };
    const HRESULT ha = i < count ? a.GetAdapterDisplayMode(i, &ma) : D3DERR_INVALIDCALL, hb = b.GetAdapterDisplayMode(i, &mb);
    if (!noMode(ha, hb, mb.Width, mb.Height, mb.RefreshRate)) { result("GetAdapterDisplayMode", ha, hb); bytes("display mode", ma, mb); }
    D3DDISPLAYMODEEX xa = {}, xb = {}; xa.Size = xb.Size = chance(80) ? sizeof(xa) : rnd(30); D3DDISPLAYROTATION ra = {}, rb = {};
    const HRESULT hxa = a.GetAdapterDisplayModeEx(i, &xa, &ra), hxb = b.GetAdapterDisplayModeEx(i, &xb, &rb);
    if (!noMode(hxa, hxb, xb.Width, xb.Height, xb.RefreshRate)) { result("GetAdapterDisplayModeEx", hxa, hxb); bytes("display mode", xa, xb); } bytes("rotation", ra, rb);
    for (int k = 0; k < 3; k++) {
      D3DFORMAT f = display(); D3DDISPLAYMODEFILTER filter = {sizeof(filter), f, D3DSCANLINEORDERING(rnd(3))}, *pFilter = chance(95) ? &filter : nullptr;
      UINT n = a.GetAdapterModeCount(i, f); check("GetAdapterModeCount", n == b.GetAdapterModeCount(i, f));
      check("GetAdapterModeCountEx", a.GetAdapterModeCountEx(i, pFilter) == b.GetAdapterModeCountEx(i, pFilter));
      for (int j = 0; j < 12; j++) {
        UINT mode = chance(90) && n ? rnd(n + 1) : uint32t(G()); ma = mb = {}; xa = xb = {};
        result("EnumAdapterModes", a.EnumAdapterModes(i, f, mode, &ma), b.EnumAdapterModes(i, f, mode, &mb)); bytes("listed mode", ma, mb);
        result("EnumAdapterModesEx", a.EnumAdapterModesEx(i, pFilter, mode, &xa), b.EnumAdapterModesEx(i, pFilter, mode, &xb)); bytes("listed mode", xa, xb);
      }
      result("EnumAdapterModes", a.EnumAdapterModes(i, f, 0, nullptr), b.EnumAdapterModes(i, f, 0, nullptr));
    }
  }

  static const uint32t usages[] = {0, D3DUSAGE_RENDERTARGET, D3DUSAGE_DEPTHSTENCIL, D3DUSAGE_AUTOGENMIPMAP, D3DUSAGE_DMAP, D3DUSAGE_QUERY_SRGBREAD, D3DUSAGE_QUERY_SRGBWRITE,
    D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING, D3DUSAGE_DYNAMIC, D3DUSAGE_QUERY_FILTER, D3DUSAGE_QUERY_VERTEXTEXTURE};
  for (int k = 0; k < calls; k++) {
    const UINT i = rnd(count + (chance(5) ? 2 : 0) + (count == 0)); const auto type = D3DDEVTYPE(1 + rnd(4)); const BOOL windowed = chance(50) ? int(rnd(3)) : 0;
    D3DFORMAT f = format(), g = format(), d = display(); DWORD usage = chance(95) ? pick(usages) | pick(usages) : DWORD(G()); auto r = D3DRESOURCETYPE(chance(98) ? 1 + rnd(7) : rnd(12));
    result("CheckDeviceFormat", a.CheckDeviceFormat(i, type, d, usage, r, f), b.CheckDeviceFormat(i, type, d, usage, r, f), dakt::format("{} {:x} {} {:x}", uint32t(d), usage, uint32t(r), uint32t(f)));
    result("CheckDeviceType", a.CheckDeviceType(i, type, d, f, windowed), b.CheckDeviceType(i, type, d, f, windowed));
    DWORD qa = 99, qb = 99; bool out = chance(80); auto s = D3DMULTISAMPLE_TYPE(rnd(19));
    result("CheckDeviceMultiSampleType", a.CheckDeviceMultiSampleType(i, type, f, windowed, s, out ? &qa : nullptr), b.CheckDeviceMultiSampleType(i, type, f, windowed, s, out ? &qb : nullptr)); check("quality levels", qa == qb);
    result("CheckDepthStencilMatch", a.CheckDepthStencilMatch(i, type, d, f, g), b.CheckDepthStencilMatch(i, type, d, f, g));
    result("CheckDeviceFormatConversion", a.CheckDeviceFormatConversion(i, type, f, g), b.CheckDeviceFormatConversion(i, type, f, g));

    D3DPRESENT_PARAMETERS heads[8]; const bool same = chance(60); for (auto& h : heads) h = parameters();
    if (same) for (int h = 0; h < 8; h++) { auto w = heads[h].hDeviceWindow; heads[h] = heads[0]; heads[h].hDeviceWindow = chance(70) ? HWND(uintptr_t(h * 8 + 64)) : w; heads[h].Windowed = FALSE; }
    const D3DDISPLAYMODEEX mode = {sizeof(mode), 640u + 16 * rnd(2), 480u + 16 * rnd(2)}; const auto* pMode = chance(50) ? &mode : nullptr; const HWND focus = chance(50) ? GetDesktopWindow() : nullptr; const UINT n = 1 + rnd(4);
    result("ValidatePresentationParameters", upValidate(&a, 0, heads, nullptr, nullptr, 0), D3D9InterfaceEx::validatePresentationParameters(heads, extended));
    result("ValidatePresentationParametersEx", upValidate(&a, 1, heads, pMode, nullptr, 0), D3D9InterfaceEx::validatePresentationParametersEx(heads, pMode, extended));
    result("ValidateAdapterGroupParameters", upValidate(&a, 2, heads, nullptr, focus, n), D3D9InterfaceEx::validateAdapterGroupParameters(focus, {heads, n}, extended));

    if (k % 4 == 0) {
      static const DWORD behaviors[] = {D3DCREATE_HARDWARE_VERTEXPROCESSING, D3DCREATE_SOFTWARE_VERTEXPROCESSING, D3DCREATE_MIXED_VERTEXPROCESSING, D3DCREATE_PUREDEVICE, D3DCREATE_ADAPTERGROUP_DEVICE, D3DCREATE_MULTITHREADED};
      const DWORD flags = pick(behaviors) | pick(behaviors); const uint32t ca = upDeviceCreations(), cb = p.portCreations(); auto* pp = chance(97) ? heads : nullptr;
      IDirect3DDevice9 *da = (IDirect3DDevice9*)1, *db = da; bool o = chance(97);
      result("CreateDevice", a.CreateDevice(i, type, focus, flags, pp, o ? &da : nullptr), b.CreateDevice(i, type, focus, flags, pp, o ? &db : nullptr)); check("no device", !o || (!da && !db));
      // The port tries a safe mode after a failure, inside of the function that is a stand-in here
      check("backend was asked for a device", (upDeviceCreations() - ca) * 2 == p.portCreations() - cb);
      IDirect3DDevice9Ex *ea = nullptr, *eb = nullptr; result("CreateDeviceEx", a.CreateDeviceEx(i, type, focus, flags, pp, nullptr, &ea), b.CreateDeviceEx(i, type, focus, flags, pp, nullptr, &eb));
    }
  }

  static const GUID other = {0x12345678, 1, 2, {3}};
  for (const IID* id : {&__uuidof(IUnknown), &__uuidof(IDirect3D9), &__uuidof(IDirect3D9Ex), &__uuidof(IDirect3DDevice9), &other}) {
    void *pa = &p, *pb = &p; HRESULT ra = a.QueryInterface(*id, &pa); result("QueryInterface", ra, b.QueryInterface(*id, &pb)); check("queried object", !pa == !pb && (!pa || (pa == &a && pb == &b)));
    if (pa) check("references", a.Release() == b.Release());
  }
  result("QueryInterface", a.QueryInterface(other, nullptr), b.QueryInterface(other, nullptr)); result("RegisterSoftwareDevice", a.RegisterSoftwareDevice(nullptr), b.RegisterSoftwareDevice(nullptr));
}

auto create(bool extended) -> Pair {
  Pair p; p.up = upCreate(extended);
  p.port = makeCom<D3D9InterfaceEx>(extended, makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &getInstanceProcAddr)); return p;
}

void game() {
  makeWorld(true); Pair p = create(false); int same = 0;
  for (const auto& q : test::kFormatQueries) {
    HRESULT a = p.up->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, q.usage, q.type, q.format), b = p.port->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, q.usage, q.type, q.format);
    result("queries of the game", a, b); same += a == q.port; if (a != q.port) printf("  other answer: %u %u %x\n", q.usage, q.type, q.format);
  }
  printf("game: upstream gives the port's answer to %d of %zu queries\n", same, test::kFormatQueries.size());
  D3DCAPS9 a = {}, b = {}; p.up->GetDeviceCaps(0, D3DDEVTYPE_HAL, &a); p.port->GetDeviceCaps(0, D3DDEVTYPE_HAL, &b); bytes("caps for the game", a, b);
  for (const auto& f : test::kCapsFields) check("caps for the game", a.*f.member == f.port, std::string(f.name));
  for (const auto& f : test::kFloatCapsFields) check("caps for the game", a.*f.member == f.port, std::string(f.name));
  for (const auto& q : test::kSampleQueries) { DWORD l = 0; result("queries of the game", p.up->CheckDeviceMultiSampleType(0, D3DDEVTYPE_HAL, q.format, TRUE, q.samples, &l), q.result); }
  p.up->Release();
}

} // namespace

auto run(int argc, char** argv) -> int {
  const test::Checker setup; setvbuf(stdout, nullptr, _IONBF, 0);
  int worlds = argc > 1 ? atoi(argv[1]) : 200, calls = 500; G.seed(argc > 2 ? atoi(argv[2]) : 1);
  for (uint32t i = 0; i < 120; i++) g_formats.push_back(i);
  const char codes[] = "UYVYRGBGYUY2GRGBDXT1DXT2DXT3DXT4DXT5ATI1ATI2INSTDF24DF16NULLNVDBA2M1ATOCINTZRAWZRESZSSAAR2VBCENTNV12YV12L16 ";
  for (usize i = 0; i + 4 < sizeof(codes); i += 4) { uint32t v; memcpy(&v, codes + i, 4); g_formats.push_back(v); }
  game();
  uint64t adapters = 0;
  for (int w = 0; w < worlds; w++) {
    makeWorld(false); const bool extended = chance(40); Pair p = create(extended); adapters += p.up->GetAdapterCount();
    checkCalls(p, calls, extended); check("last reference", p.up->Release() == 0);
  }
  uint64t checks = 0, failed = 0;
  for (auto& [name, r] : g_results) { printf("%-34s %11llu checks %6llu mismatches\n", name.c_str(), r.first, r.second); checks += r.first; failed += r.second; }
  for (auto& [code, n] : g_codes) printf("  result %x: %llu times\n", code, n);
  printf("%d worlds, %llu adapters\n%llu checks, %llu mismatches\n", worlds, adapters, checks, failed);
  return failed != 0;
}

DAKTLIB_END_NAMESPACE_SWVK

auto main(int argc, char** argv) -> int { return dakt::swvk::run(argc, argv); }
