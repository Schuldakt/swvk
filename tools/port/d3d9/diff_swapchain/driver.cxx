// Random calls about swap chains, resets, presenting and cursors, for two complete devices on the graphics
// card of the machine. Only uses the interfaces of Direct3D 9.
#include "shared.h"
#include <crtdbg.h>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>

static std::mt19937_64 g_rng;
static uint32_t rnd(uint32_t n) { return uint32_t(g_rng() % n); }
template <typename T, size_t N> static const T& pick(const T (&a)[N]) { return a[rnd(N)]; }
static bool chance(uint32_t percent) { return rnd(100) < percent; }

static uint64_t g_checks, g_bad;
static uint32_t g_session, g_step;
static const char* g_what = "";
static bool g_verbose, g_trace;
static std::map<std::string, double> g_time[2]; static std::map<std::string, int> g_count;
static void check(bool same, const char* what, long long a = 0, long long b = 0) {
  g_checks++;
  if (!same && ++g_bad <= 40) printf("session %u step %u %s: %s differs, %llx %llx\n", g_session, g_step, g_what, what, a, b);
}

// The mouse of the user stays where it is
static std::vector<POINT> g_moves;
static BOOL WINAPI fakeSetCursorPos(int x, int y) { g_moves.push_back({ x, y }); return TRUE; }
static LONG WINAPI noDisplayChange(LPCWSTR, DEVMODEW*, HWND, DWORD, LPVOID) { puts("a display mode was changed"); abort(); }
extern "C" { void* __imp_SetCursorPos = reinterpret_cast<void*>(&fakeSetCursorPos); void* __imp_ChangeDisplaySettingsExW = reinterpret_cast<void*>(&noDisplayChange); }

struct Side {
  Wsi wsi; IDirect3D9Ex* d3d = nullptr; IDirect3DDevice9* d = nullptr; IDirect3DDevice9Ex* ex = nullptr;
  IDirect3DSwapChain9* extra = nullptr;
  std::vector<IUnknown*> held;
};
static Side g[2];
static bool g_extended, g_extraAlive, g_presented, g_entered[4];
static D3DPRESENT_PARAMETERS g_params, g_extraParams;   // of the port, which are the same
static uint32_t g_resets, g_resetsOk, g_fullscreen, g_presents, g_reads, g_lost;

template <typename F> static HRESULT both(const char* what, F f) {
  g_what = what;
  HRESULT r[2]; for (int i = 0; i < 2; i++) { if (g_trace) printf("%u %u %s %s\n", g_session, g_step, i ? "port" : "up", what); LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0); r[i] = f(g[i], i); QueryPerformanceCounter(&t1); g_time[i][what] += double(t1.QuadPart - t0.QuadPart) / 1e7; g_count[what]++; }
  check(r[0] == r[1], "result", r[0], r[1]);
  auto &a = g[0].wsi.log, &b = g[1].wsi.log;
  check(a == b, "window system");
  if (a != b && g_bad <= 40) { for (auto& x : a) printf("   up   %s\n", x.c_str()); for (auto& x : b) printf("   port %s\n", x.c_str()); }
  a.clear(); b.clear();
  return r[1];
}

static void checkParams(D3DPRESENT_PARAMETERS (&p)[2]) {
  int w0 = g[0].wsi.index(p[0].hDeviceWindow), w1 = g[1].wsi.index(p[1].hDeviceWindow);
  check(w0 == w1, "window", w0, w1);
  D3DPRESENT_PARAMETERS a = p[0]; a.hDeviceWindow = p[1].hDeviceWindow;
  check(!memcmp(&a, &p[1], sizeof(a)), "parameters");
}

static bool lost() { return g[1].d->TestCooperativeLevel() != D3D_OK; }

// Upstream keeps messages from the application once full screen mode was left, so this is only for the port
static LRESULT CALLBACK appProc(HWND w, UINT m, WPARAM a, LPARAM b) { return m == WM_APP + 1 ? 1234 : DefWindowProcW(w, m, a, b); }
static void checkWindows() { for (HWND w : g[1].wsi.windows) check(SendMessageW(w, WM_APP + 1, 0, 0) == 1234, "answer of the application's window"); }

// Everything that can be asked
static void compareState() {
  g_what = "state"; checkWindows();
  HRESULT h[2]; IUnknown* o[2];
#define SAME(what, ...) do { for (int i = 0; i < 2; i++) { auto* d = g[i].d; h[i] = (__VA_ARGS__); } check(h[0] == h[1], what, h[0], h[1]); } while (0)
  SAME("cooperative level", d->TestCooperativeLevel());
  SAME("swap chains", d->GetNumberOfSwapChains());
  for (uint32_t s = 0; s < 256; s++) { DWORD v[2] = { }; SAME("render state", d->GetRenderState(D3DRENDERSTATETYPE(s), &v[i])); check(v[0] == v[1], "render state", s, v[1]); }
  for (uint32_t s = 0; s < 20; s++) for (uint32_t t = 1; t < 14; t++) { DWORD v[2] = { }; DWORD k = s < 16 ? s : 257 + s - 16; SAME("sampler state", d->GetSamplerState(k, D3DSAMPLERSTATETYPE(t), &v[i])); check(v[0] == v[1], "sampler state", s, t); }
  for (uint32_t s = 0; s < 8; s++) for (uint32_t t = 1; t < 33; t++) { DWORD v[2] = { }; SAME("stage state", d->GetTextureStageState(s, D3DTEXTURESTAGESTATETYPE(t), &v[i])); check(v[0] == v[1], "stage state", s, t); }
  for (uint32_t s = 0; s < 16; s++) {
    UINT f[2] = { }, x[2][2] = { }; IDirect3DVertexBuffer9* b[2] = { };
    SAME("stream", d->GetStreamSourceFreq(s, &f[i]) | d->GetStreamSource(s, &b[i], &x[i][0], &x[i][1]));
    check(f[0] == f[1] && !b[0] == !b[1] && !memcmp(x[0], x[1], 8), "stream", f[0], f[1]);
    for (auto* p : b) if (p) p->Release();
    IDirect3DBaseTexture9* t[2] = { }; SAME("texture", d->GetTexture(s, &t[i])); check(!t[0] == !t[1], "texture", s); for (auto* p : t) if (p) p->Release();
  }
  for (uint32_t s = 0; s < 6; s++) { float p[2][4] = { }; SAME("clip plane", d->GetClipPlane(s, p[i])); check(!memcmp(p[0], p[1], 16), "clip plane"); }
  { D3DVIEWPORT9 v[2] = { }; SAME("viewport", d->GetViewport(&v[i])); check(!memcmp(&v[0], &v[1], sizeof(v[0])), "viewport", v[0].Width, v[1].Width); }
  { RECT v[2] = { }; SAME("scissor", d->GetScissorRect(&v[i])); check(!memcmp(&v[0], &v[1], sizeof(v[0])), "scissor", v[0].right, v[1].right); }
  { IDirect3DIndexBuffer9* b[2] = { }; SAME("indices", d->GetIndices(&b[i])); check(!b[0] == !b[1], "indices"); for (auto* p : b) if (p) p->Release(); }

  // Surfaces: what they are, and which are the same
  IDirect3DSurface9* back[2][5] = { }, *rt[2][4] = { }, *ds[2] = { };
  for (uint32_t k = 0; k < 5; k++) { SAME("back buffer", d->GetBackBuffer(k == 4, k == 4 ? 0 : k, D3DBACKBUFFER_TYPE_MONO, &back[i][k])); }
  for (uint32_t k = 0; k < 4; k++) SAME("render target", d->GetRenderTarget(k, &rt[i][k]));
  SAME("depth", d->GetDepthStencilSurface(&ds[i]));
  auto same = [&](IDirect3DSurface9* a, IDirect3DSurface9* b, const char* what) {
    check(!a == !b, what); if (!a || !b) return;
    D3DSURFACE_DESC x = { }, y = { }; a->GetDesc(&x); b->GetDesc(&y); check(!memcmp(&x, &y, sizeof(x)), what, x.Format, y.Format);
    for (REFIID id : { __uuidof(IDirect3DSwapChain9), __uuidof(IDirect3DDevice9), __uuidof(IDirect3DTexture9) }) {
      IUnknown* c[2] = { }; HRESULT r0 = a->GetContainer(id, reinterpret_cast<void**>(&c[0])), r1 = b->GetContainer(id, reinterpret_cast<void**>(&c[1]));
      check(r0 == r1, "container", r0, r1); for (auto* p : c) if (p) p->Release();
    }
  };
  for (uint32_t k = 0; k < 5; k++) same(back[0][k], back[1][k], "back buffer");
  for (uint32_t k = 0; k < 4; k++) same(rt[0][k], rt[1][k], "render target");
  same(ds[0], ds[1], "depth buffer");
  check((rt[0][0] == back[0][0]) == (rt[1][0] == back[1][0]), "first target");
  // Reference counts of the application
  if (back[0][0] && back[1][0]) { ULONG a = (back[0][0]->AddRef(), back[0][0]->Release()), b = (back[1][0]->AddRef(), back[1][0]->Release()); check(a == b, "references of a back buffer", a, b); }
  for (auto& s : back) for (auto* p : s) if (p) p->Release();
  for (auto& s : rt) for (auto* p : s) if (p) p->Release();
  for (auto* p : ds) if (p) p->Release();
  { ULONG r[2]; for (int i = 0; i < 2; i++) { g[i].d->AddRef(); r[i] = g[i].d->Release(); } check(r[0] == r[1], "references of the device", r[0], r[1]); }

  for (int k = 0; k < 2; k++) {
    IDirect3DSwapChain9* c[2] = { };
    if (k == 0) SAME("swap chain", d->GetSwapChain(0, &c[i])); else if (g_extraAlive) for (int i = 0; i < 2; i++) { c[i] = g[i].extra; c[i]->AddRef(); }
    if (!c[0] || !c[1]) continue;
    D3DPRESENT_PARAMETERS p[2] = { }; for (int i = 0; i < 2; i++) h[i] = c[i]->GetPresentParameters(&p[i]);
    check(h[0] == h[1], "parameters", h[0], h[1]); checkParams(p);
    for (REFIID id : { __uuidof(IDirect3DSwapChain9), __uuidof(IDirect3DSwapChain9Ex), __uuidof(IUnknown), __uuidof(IDirect3DDevice9) }) {
      for (int i = 0; i < 2; i++) { o[i] = nullptr; h[i] = c[i]->QueryInterface(id, reinterpret_cast<void**>(&o[i])); if (o[i]) o[i]->Release(); }
      check(h[0] == h[1] && !o[0] == !o[1], "interface", h[0], h[1]);
    }
    for (int i = 0; i < 2; i++) h[i] = c[i]->Release(); check(h[0] == h[1], "references of a swap chain", h[0], h[1]);
  }
  { D3DGAMMARAMP v[2] = { }; for (int i = 0; i < 2; i++) g[i].d->GetGammaRamp(0, &v[i]); check(!memcmp(&v[0], &v[1], sizeof(v[0])), "gamma ramp"); }
  { D3DDISPLAYMODE v[2] = { }; SAME("display mode", d->GetDisplayMode(0, &v[i])); check(!memcmp(&v[0], &v[1], sizeof(v[0])), "display mode", v[0].Width, v[1].Width); }
  if (g_extended) { UINT v[2] = { }; for (int i = 0; i < 2; i++) h[i] = g[i].ex->GetMaximumFrameLatency(&v[i]); check(h[0] == h[1] && v[0] == v[1], "latency", v[0], v[1]); }
#undef SAME
}

static const uint32_t kSizes[][2] = { { 320, 200 }, { 640, 480 }, { 800, 600 }, { 101, 67 }, { 64, 64 }, { 1280, 720 } };

static D3DPRESENT_PARAMETERS randomParams(bool wild) {
  static const D3DFORMAT good[] = { D3DFMT_A8R8G8B8, D3DFMT_A8R8G8B8, D3DFMT_X8R8G8B8, D3DFMT_R5G6B5, D3DFMT_X1R5G5B5, D3DFMT_A1R5G5B5, D3DFMT_A2R10G10B10, D3DFMT_UNKNOWN };
  static const D3DFORMAT bad[] = { D3DFMT_A8B8G8R8, D3DFMT_A2B10G10R10, D3DFMT_DXT1, D3DFMT_D24S8, D3DFMT_A16B16G16R16F, D3DFMT_R8G8B8, D3DFORMAT(12345) };
  static const D3DFORMAT depth[] = { D3DFMT_D24S8, D3DFMT_D24S8, D3DFMT_D16, D3DFMT_D24X8, D3DFMT_D32F_LOCKABLE };
  static const D3DMULTISAMPLE_TYPE samples[] = { D3DMULTISAMPLE_NONE, D3DMULTISAMPLE_NONE, D3DMULTISAMPLE_2_SAMPLES, D3DMULTISAMPLE_4_SAMPLES, D3DMULTISAMPLE_4_SAMPLES, D3DMULTISAMPLE_8_SAMPLES };
  static const UINT intervals[] = { D3DPRESENT_INTERVAL_IMMEDIATE, D3DPRESENT_INTERVAL_IMMEDIATE, D3DPRESENT_INTERVAL_IMMEDIATE, D3DPRESENT_INTERVAL_DEFAULT, D3DPRESENT_INTERVAL_ONE };
  D3DPRESENT_PARAMETERS p = { };
  auto& s = pick(kSizes);
  p.BackBufferWidth = s[0]; p.BackBufferHeight = s[1]; p.BackBufferFormat = pick(good); p.BackBufferCount = rnd(4);
  p.MultiSampleType = pick(samples); p.SwapEffect = D3DSWAPEFFECT(1 + rnd(3)); p.Windowed = chance(70);
  if (p.SwapEffect == D3DSWAPEFFECT_COPY && !chance(10)) p.BackBufferCount = 1;
  if (g_extended && chance(20)) p.SwapEffect = D3DSWAPEFFECT(1 + rnd(5));
  if (chance(15)) (chance(50) ? p.BackBufferWidth : p.BackBufferHeight) = 0;
  p.EnableAutoDepthStencil = chance(60); p.AutoDepthStencilFormat = pick(depth); p.Flags = chance(10) ? D3DPRESENTFLAG_DISCARD_DEPTHSTENCIL : 0;
  p.FullScreen_RefreshRateInHz = p.Windowed ? 0 : (rnd(3) * 30); p.PresentationInterval = pick(intervals);
  if (wild) switch (rnd(7)) {
    case 0: p.BackBufferFormat = pick(bad); break;
    case 1: p.BackBufferCount = 4 + rnd(40); break;
    case 2: p.SwapEffect = D3DSWAPEFFECT(rnd(8)); break;
    case 3: p.PresentationInterval = 1u << rnd(32); break;
    case 4: { static const uint32_t counts[] = { 0, 1, 2, 4, 8, 16 }; p.MultiSampleType = D3DMULTISAMPLE_TYPE(pick(counts)); p.MultiSampleQuality = rnd(5); break; }
    case 5: p.AutoDepthStencilFormat = D3DFMT_A8R8G8B8; break;
    case 6: p.BackBufferCount = 0; p.BackBufferFormat = D3DFMT_UNKNOWN; break;
  }
  return p;
}

static void setWindow(D3DPRESENT_PARAMETERS (&p)[2], int window) { for (int i = 0; i < 2; i++) p[i].hDeviceWindow = window < 0 ? nullptr : g[i].wsi.windows[window]; }

static void doExtra(); static void doResource();
static void doReset() {
  // Most of the time, nothing is in the way
  if (chance(70)) { if (g_extraAlive) doExtra(); if (!g[0].held.empty()) doResource(); }
  D3DPRESENT_PARAMETERS q = randomParams(chance(15));
  bool full = g_params.SwapEffect && !g_params.Windowed;
  int cur = g[1].wsi.index(g_params.hDeviceWindow), window = chance(60) ? cur : int(rnd(4)) - 1;
  // Upstream loses its window procedure below the one of Nvidia's driver. The second time in full screen mode
  // the two call each other until the stack is full.
  if (!full && !q.Windowed && g_entered[window < 0 ? 0 : window]) q.Windowed = TRUE;
  // Upstream leaves full screen mode twice then, or not completely
  if (full && q.Windowed) window = cur;
  if (full && !q.Windowed && window != cur && g_entered[window < 0 ? 0 : window]) window = cur;
  if (full && window != cur && (q.BackBufferWidth & 1)) q.BackBufferWidth++;
  if (!q.Windowed) g_entered[window < 0 ? 0 : window] = true; else q.FullScreen_RefreshRateInHz = 0;
  D3DPRESENT_PARAMETERS p[2] = { q, q }; setWindow(p, window);
  D3DDISPLAYMODEEX m = { sizeof(m), q.BackBufferWidth, q.BackBufferHeight, q.FullScreen_RefreshRateInHz, D3DFMT_X8R8G8B8, D3DSCANLINEORDERING_PROGRESSIVE };
  if (chance(5)) m.Width += 2;
  bool useEx = g_extended && chance(50), mode = !q.Windowed != chance(5);
  HRESULT hr = useEx ? both("ResetEx", [&](Side& s, int i) { return s.ex->ResetEx(&p[i], mode ? &m : nullptr); })
                     : both("Reset", [&](Side& s, int i) { return s.d->Reset(&p[i]); });
  checkParams(p); g_resets++;
  if (g_verbose) printf("  step %u reset %ux%u format %u count %u samples %u/%u effect %u window %d windowed %d depth %d %u flags %x hz %u interval %x: %lx\n", g_step, q.BackBufferWidth, q.BackBufferHeight, q.BackBufferFormat, q.BackBufferCount, q.MultiSampleType, q.MultiSampleQuality, q.SwapEffect, window, q.Windowed, q.EnableAutoDepthStencil, q.AutoDepthStencilFormat, q.Flags, q.FullScreen_RefreshRateInHz, q.PresentationInterval, hr);
  if (SUCCEEDED(hr)) { g_params = p[1]; g_resetsOk++; g_fullscreen += !q.Windowed; g_presented = false; }
  else {
    // The swap chain keeps what it could do. Ask it.
    IDirect3DSwapChain9* c = nullptr; g[1].d->GetSwapChain(0, &c); c->GetPresentParameters(&g_params); c->Release();
  }
}

// Tiles of different colors
static void fill(int side, IDirect3DSurface9* s, uint32_t seed) {
  D3DSURFACE_DESC d; s->GetDesc(&d);
  for (uint32_t y = 0; y < 3; y++) for (uint32_t x = 0; x < 4; x++) {
    RECT r = { LONG(d.Width * x / 4), LONG(d.Height * y / 3), LONG(d.Width * (x + 1) / 4), LONG(d.Height * (y + 1) / 3) };
    if (r.right > r.left && r.bottom > r.top) g[side].d->ColorFill(s, &r, (seed * 12 + y * 4 + x + 1) * 0x9E3779B1u);
  }
}

static bool readSurface(IDirect3DSurface9* s, std::vector<uint8_t>& out, uint32_t w, uint32_t h, uint32_t bpp) {
  D3DLOCKED_RECT l; if (FAILED(s->LockRect(&l, nullptr, D3DLOCK_READONLY))) return false;
  out.resize(size_t(w) * h * bpp); for (uint32_t y = 0; y < h; y++) memcpy(&out[size_t(y) * w * bpp], static_cast<uint8_t*>(l.pBits) + size_t(y) * l.Pitch, w * bpp);
  s->UnlockRect(); return true;
}
static uint32_t bytes(D3DFORMAT f) { return f == D3DFMT_R5G6B5 || f == D3DFMT_X1R5G5B5 || f == D3DFMT_A1R5G5B5 ? 2 : 4; }

static void doFill() {
  uint32_t index = rnd(3), seed = rnd(1 << 20); bool extra = g_extraAlive && chance(40);
  both("fill", [&](Side& s, int i) {
    IDirect3DSurface9* b = nullptr; HRESULT hr = extra ? s.extra->GetBackBuffer(index, D3DBACKBUFFER_TYPE_MONO, &b) : s.d->GetBackBuffer(0, index, D3DBACKBUFFER_TYPE_MONO, &b);
    if (b) { fill(i, b, seed); b->Release(); } return hr;
  });
}

static void doFront() {
  static const D3DFORMAT formats[] = { D3DFMT_A8R8G8B8, D3DFMT_A8R8G8B8, D3DFMT_X8R8G8B8, D3DFMT_R5G6B5, D3DFMT_A2R10G10B10 };
  D3DFORMAT f = pick(formats); bool bigger = chance(30), wrongPool = chance(5);
  // The target has to be as large as the source, and only that part of it is defined upstream
  uint32_t w = std::max(g_params.BackBufferWidth, g_extraAlive ? g_extraParams.BackBufferWidth : 0u), h = std::max(g_params.BackBufferHeight, g_extraAlive ? g_extraParams.BackBufferHeight : 0u);
  if (!w || !h) return;
  if (bigger) { w += 64; h += 32; }
  IDirect3DSurface9* t[2] = { };
  for (int i = 0; i < 2; i++) wrongPool ? g[i].d->CreateRenderTarget(w, h, f, D3DMULTISAMPLE_NONE, 0, FALSE, &t[i], nullptr) : g[i].d->CreateOffscreenPlainSurface(w, h, f, D3DPOOL_SYSTEMMEM, &t[i], nullptr);
  if (t[0] && t[1]) {
    IDirect3DSwapChain9* c = nullptr; g[1].d->GetSwapChain(0, &c); D3DPRESENT_PARAMETERS p; c->GetPresentParameters(&p); c->Release();
    IDirect3DSurface9* b = nullptr; g[1].d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &b); bool none = !b; if (b) b->Release();
    // Upstream has no check for a device without back buffers
    if (!none || lost()) {
      HRESULT hr = both("GetFrontBufferData", [&](Side& s, int i) { return s.d->GetFrontBufferData(0, t[i]); });
      if (SUCCEEDED(hr) && !wrongPool) {
        uint32_t mw = std::min(g_params.BackBufferWidth, g_extraAlive ? g_extraParams.BackBufferWidth : ~0u), mh = std::min(g_params.BackBufferHeight, g_extraAlive ? g_extraParams.BackBufferHeight : ~0u);
        std::vector<uint8_t> x[2]; for (int i = 0; i < 2; i++) readSurface(t[i], x[i], mw, mh, bytes(f));
        check(x[0] == x[1], "front buffer contents", x[0].empty() ? 0 : x[0][0], x[1].empty() ? 0 : x[1][0]); g_reads++;
      }
    }
  }
  for (auto* p : t) if (p) p->Release();
}

static void doBackContents() {
  uint32_t index = rnd(3); IDirect3DSurface9 *b[2] = { }, *r[2] = { }, *t[2] = { }; D3DSURFACE_DESC d = { };
  for (int i = 0; i < 2; i++) {
    g[i].d->GetBackBuffer(0, index, D3DBACKBUFFER_TYPE_MONO, &b[i]); if (!b[i]) continue;
    b[i]->GetDesc(&d);
    g[i].d->CreateRenderTarget(d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &r[i], nullptr);
    g[i].d->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &t[i], nullptr);
  }
  if (r[0] && r[1] && t[0] && t[1]) {
    HRESULT hr = both("read a back buffer", [&](Side& s, int i) { HRESULT x = s.d->StretchRect(b[i], nullptr, r[i], nullptr, D3DTEXF_NONE); return FAILED(x) ? x : s.d->GetRenderTargetData(r[i], t[i]); });
    if (SUCCEEDED(hr)) { std::vector<uint8_t> x[2]; for (int i = 0; i < 2; i++) readSurface(t[i], x[i], d.Width, d.Height, bytes(d.Format)); check(x[0] == x[1], "back buffer contents", index); g_reads++; }
  }
  for (auto* a : { b, r, t }) for (int i = 0; i < 2; i++) if (a[i]) a[i]->Release();
}

static RECT randomRect(uint32_t w, uint32_t h) { LONG l = rnd(w), t = rnd(h); return { l, t, l + 1 + LONG(rnd(w - l)), t + 1 + LONG(rnd(h - t)) }; }

static void doPresent() {
  bool extra = g_extraAlive && chance(40); const D3DPRESENT_PARAMETERS& p = extra ? g_extraParams : g_params;
  RECT src, dst; bool useSrc = false, useDst = false; int window = -1; DWORD flags = chance(10) ? D3DPRESENT_FORCEIMMEDIATE : 0;
  if (p.BackBufferWidth && p.BackBufferHeight && chance(15)) { src = randomRect(p.BackBufferWidth, p.BackBufferHeight); useSrc = true; }
  // GDI reads a multisampled image upstream, which Vulkan does not allow
  if (p.MultiSampleType == D3DMULTISAMPLE_NONE && chance(10)) { dst = randomRect(200, 200); useDst = true; }
  // Upstream forgets which window is in full screen mode
  if (g_params.Windowed && !extra && chance(15)) window = 2;
  if (g_verbose) printf("  step %u present extra %d src %d dst %d window %d flags %lx, back buffer %ux%u interval %x\n", g_step, extra, useSrc, useDst, window, flags, p.BackBufferWidth, p.BackBufferHeight, p.PresentationInterval);
  both("Present", [&](Side& s, int) {
    HWND w = window < 0 ? nullptr : s.wsi.windows[window];
    return extra ? s.extra->Present(useSrc ? &src : nullptr, useDst ? &dst : nullptr, w, nullptr, flags)
         : g_extended ? s.ex->PresentEx(useSrc ? &src : nullptr, useDst ? &dst : nullptr, w, nullptr, flags)
                      : s.d->Present(useSrc ? &src : nullptr, useDst ? &dst : nullptr, w, nullptr);
  });
  g_presents++; if (!extra && !lost()) g_presented = true;
}

static void doExtra() {
  if (g_extraAlive) {
    both("release a swap chain", [&](Side& s, int) { return HRESULT(s.extra->Release()); });
    g_extraAlive = false; return;
  }
  D3DPRESENT_PARAMETERS q = randomParams(chance(15)), p[2]; if (!chance(10)) q.Windowed = TRUE;
  q.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE; if (q.BackBufferCount > 30) q.BackBufferCount = 30;
  // Upstream calls the driver with formats and swap effects that nobody has checked
  if (q.BackBufferFormat == D3DFMT_D24S8 || q.BackBufferFormat == D3DFMT_DXT1 || q.BackBufferFormat == D3DFMT_R8G8B8 || q.BackBufferFormat == D3DFORMAT(12345) || q.BackBufferFormat == D3DFMT_A16B16G16R16F) q.BackBufferFormat = D3DFMT_A8B8G8R8;
  p[0] = p[1] = q; setWindow(p, 3 - int(chance(10)) * 3);
  HRESULT hr = both("CreateAdditionalSwapChain", [&](Side& s, int i) { return s.d->CreateAdditionalSwapChain(&p[i], &s.extra); });
  checkParams(p); check(!g[0].extra == !g[1].extra, "swap chain");
  if (SUCCEEDED(hr)) { g_extraAlive = true; g_extraParams = p[1]; }
  if (g[1].wsi.index(p[1].hDeviceWindow) == g[1].wsi.index(g_params.hDeviceWindow)) {
    // The implicit swap chain has no presenter now, and two cannot use one window
    g_presented = false; if (g_extraAlive) doExtra();
  }
}

static void doResource() {
  if (!g[0].held.empty()) { both("release", [&](Side& s, int) { ULONG r = 0; for (auto* p : s.held) r = p->Release(); s.held.clear(); return HRESULT(r); }); return; }
  uint32_t kind = rnd(6);
  both("create", [&](Side& s, int) {
    IUnknown* o = nullptr; HRESULT hr = D3D_OK;
    switch (kind) {
      case 0: { IDirect3DTexture9* t = nullptr; hr = s.d->CreateTexture(64, 64, 1, 0, D3DFMT_DXT5, D3DPOOL_DEFAULT, &t, nullptr); if (t) s.d->SetTexture(1, t); o = t; break; }
      case 1: { IDirect3DVertexBuffer9* t = nullptr; hr = s.d->CreateVertexBuffer(256, 0, 0, D3DPOOL_DEFAULT, &t, nullptr); if (t) { s.d->SetStreamSource(1, t, 0, 16); s.d->SetStreamSource(3, t, 16, 32); } o = t; break; }
      case 2: { IDirect3DIndexBuffer9* t = nullptr; hr = s.d->CreateIndexBuffer(256, 0, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &t, nullptr); if (t) s.d->SetIndices(t); o = t; break; }
      case 3: { IDirect3DSurface9* t = nullptr; hr = s.d->CreateRenderTarget(64, 64, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &t, nullptr); if (t) s.d->SetRenderTarget(0, t); o = t; break; }
      case 4: { IDirect3DSurface9* t = nullptr; hr = s.d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &t); o = t; break; }
      case 5: { IDirect3DTexture9* t = nullptr; hr = s.d->CreateTexture(64, 64, 1, 0, D3DFMT_DXT5, D3DPOOL_MANAGED, &t, nullptr); if (t) s.d->SetTexture(0, t); o = t; break; }
    }
    if (o) s.held.push_back(o); return hr;
  });
}

static void doStates() {
  for (uint32_t n = 1 + rnd(12); n--;) {
    uint32_t kind = rnd(8), a = rnd(256), b = rnd(16), c = 1 + rnd(13), v = chance(50) ? rnd(4) : rnd(~0u);
    float plane[4] = { float(rnd(5)), 1, 2, 3 }; D3DVIEWPORT9 vp = { rnd(8), rnd(8), 10 + rnd(90), 10 + rnd(90), 0.25f, 0.5f }; RECT sc = randomRect(100, 100);
    both("set state", [&](Side& s, int) -> HRESULT {
      switch (kind) {
        case 0: case 1: return s.d->SetRenderState(D3DRENDERSTATETYPE(a), v);
        case 2: return s.d->SetSamplerState(b, D3DSAMPLERSTATETYPE(c), v);
        case 3: return s.d->SetTextureStageState(b & 7, D3DTEXTURESTAGESTATETYPE(1 + a % 32), v);
        case 4: return s.d->SetStreamSourceFreq(b, b ? D3DSTREAMSOURCE_INSTANCEDATA | 1 : D3DSTREAMSOURCE_INDEXEDDATA | (1 + rnd(1) + v % 9));
        case 5: return s.d->SetClipPlane(b % 6, plane);
        case 6: return s.d->SetViewport(&vp);
        default: return s.d->SetScissorRect(&sc);
      }
    });
  }
}

static void doGamma() {
  D3DGAMMARAMP r; WORD* c[3] = { r.red, r.green, r.blue };
  // Only rejected if all three are invalid
  uint32_t all = chance(50) ? 5 + rnd(2) : ~0u;
  for (auto* x : c) { uint32_t kind = all != ~0u ? all : rnd(5), k = 1 + rnd(255); for (uint32_t i = 0; i < 256; i++) x[i] = WORD(kind == 0 ? i * 257 : kind == 1 ? i * 200 : kind == 2 ? 65535 - i * 257 : kind == 3 ? (i < k ? 0 : 40000 + i) : kind == 5 ? 7 : kind == 6 ? (i < k ? 0 : 32767) : rnd(65536)); }
  UINT index = chance(90) ? 0 : 1; bool null = chance(5);
  both("SetGammaRamp", [&](Side& s, int) { s.d->SetGammaRamp(index, 0, null ? nullptr : &r); return D3D_OK; });
}

static void doCursor() {
  static const uint32_t sizes[] = { 32, 32, 64, 128, 16, 48 };
  uint32_t w = pick(sizes), h = chance(70) ? w : pick(sizes), x = rnd(w + (chance(20) ? 8 : 0)), y = rnd(h + (chance(20) ? 8 : 0)), kind = rnd(6); D3DFORMAT f = chance(90) ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8; int px = rnd(300), py = rnd(300);
  std::vector<POINT> moves[2];
  both("cursor", [&](Side& s, int i) -> HRESULT {
    g_moves.clear(); HRESULT hr = D3D_OK;
    if (kind < 2) {
      IDirect3DSurface9* t = nullptr; s.d->CreateOffscreenPlainSurface(w, h, f, D3DPOOL_SYSTEMMEM, &t, nullptr);
      D3DLOCKED_RECT l; if (t && SUCCEEDED(t->LockRect(&l, nullptr, 0))) { for (uint32_t k = 0; k < h; k++) memset(static_cast<uint8_t*>(l.pBits) + size_t(k) * l.Pitch, int(k * 3 + 1), w * 4); t->UnlockRect(); }
      hr = s.d->SetCursorProperties(x, y, chance(0) ? nullptr : t); if (t) t->Release();
    } else if (kind < 4) hr = s.d->ShowCursor(kind & 1); else s.d->SetCursorPosition(px, py, 0);
    moves[i] = g_moves; return hr;
  });
  check(moves[0].size() == moves[1].size() && (moves[0].empty() || !memcmp(moves[0].data(), moves[1].data(), moves[0].size() * sizeof(POINT))), "mouse", moves[0].size(), moves[1].size());
}

static void doFocus() {
  int window = g[1].wsi.index(g_params.hDeviceWindow); bool active = chance(50); if (window < 0) return;
  RECT r[2];
  both("focus", [&](Side& s, int i) { HWND w = s.wsi.windows[window]; SendMessageW(w, WM_ACTIVATEAPP, active, 0); GetWindowRect(w, &r[i]); SetWindowPos(w, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE); return s.d->TestCooperativeLevel(); });
  check(!memcmp(&r[0], &r[1], sizeof(RECT)), "place of the window", r[0].right, r[1].right); g_lost += lost();
}

static void doOther() {
  uint32_t kind = rnd(8), v = rnd(36);
  switch (kind) {
    case 0: both("BeginScene", [](Side& s, int) { return s.d->BeginScene(); }); break;
    case 1: both("EndScene", [](Side& s, int) { return s.d->EndScene(); }); break;
    // Upstream crashes without a presenter
    case 2: if (g_extended && g_presented) both("SetMaximumFrameLatency", [&](Side& s, int) { return s.ex->SetMaximumFrameLatency(v); }); break;
    case 3: both("GetRasterStatus", [&](Side& s, int) { D3DRASTER_STATUS r; return s.d->GetRasterStatus(v & 1, v & 2 ? &r : nullptr); }); break;
    case 4: if (g_extended) both("Ex", [&](Side& s, int) { D3DDISPLAYMODEEX m = { }; m.Size = v & 1 ? sizeof(m) : 0; D3DDISPLAYROTATION r; return s.ex->GetDisplayModeEx(v & 2 ? 1 : 0, v & 4 ? &m : nullptr, v & 8 ? &r : nullptr) + s.ex->WaitForVBlank(v & 1) + s.ex->CheckDeviceState(nullptr); }); break;
    case 5: both("SetDialogBoxMode", [&](Side& s, int) { return s.d->SetDialogBoxMode(v & 1); }); break;
    case 6: both("resize", [&](Side& s, int) { auto& z = kSizes[v % 6]; s.wsi.sizes[v % 4][0] = z[0]; s.wsi.sizes[v % 4][1] = z[1]; return D3D_OK; }); break;
    case 7: both("null", [&](Side& s, int) { IDirect3DSwapChain9* c; return s.d->GetSwapChain(0, nullptr) + s.d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, nullptr) + s.d->GetFrontBufferData(v & 1, nullptr) + s.d->CreateAdditionalSwapChain(nullptr, &c) + s.d->GetDisplayMode(v & 1, nullptr); }); break;
  }
}

static uint32_t g_none;
static void createWindows() {
  static WNDCLASSW c = { 0, appProc, 0, 0, GetModuleHandleW(nullptr), nullptr, nullptr, nullptr, nullptr, L"swvk diff" }; static ATOM once = RegisterClassW(&c);
  for (auto& s : g) for (auto& w : s.wsi.windows) w = CreateWindowExW(0, c.lpszClassName, L"diff", WS_POPUP, 0, 0, 640, 480, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}

static void session(uint32_t steps) {
  // Upstream can leave its window procedure behind, which then uses a swap chain that is gone
  createWindows(); memset(g_entered, 0, sizeof(g_entered));
  static const char* options[] = { "extraFrontbuffer = True", "deviceLossOnFocusLoss = True", "countLosableResources = False", "deferSurfaceCreation = True", "maxFrameLatency = 1" };
  // A frame with vertical synchronization never ends in a window that is hidden
  std::string config = "d3d9.presentInterval = 0;"; for (auto* o : options) if (chance(o == options[1] ? 60 : 25)) config += std::string("d3d9.") + o + ";";
  SetEnvironmentVariableA("DXVK_CONFIG", config.c_str()); SetEnvironmentVariableA("SWVK_CONFIG", config.c_str());
  g_extended = chance(35); g_extraAlive = false; g_presented = false; g_what = "create";
  D3DPRESENT_PARAMETERS q = randomParams(false), p[2]; q.Windowed = TRUE; q.FullScreen_RefreshRateInHz = 0;
  // Upstream never destroys a device without a swap chain, and all later ones share its options
  q.AutoDepthStencilFormat = D3DFMT_D24S8; q.BackBufferFormat = chance(50) ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8; if (q.SwapEffect == D3DSWAPEFFECT_COPY) q.BackBufferCount = 1;
  p[0] = p[1] = q; setWindow(p, 0);
  DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING | (chance(50) ? D3DCREATE_NOWINDOWCHANGES : 0) | (chance(30) ? D3DCREATE_MULTITHREADED : 0);
  if (g_verbose) printf("extended %d, %s\n", g_extended, config.c_str());
  HRESULT hr[2];
  for (int i = 0; i < 2; i++) {
    g[i].wsi.log.clear(); g[i].wsi.current = Wsi::kDesktop;
    for (int w = 0; w < 4; w++) { g[i].wsi.sizes[w][0] = 640; g[i].wsi.sizes[w][1] = 480; }
    g[i].d3d = i ? portCreate(g_extended, &g[i].wsi) : upCreate(g_extended, &g[i].wsi);
    hr[i] = g[i].d3d->CreateDevice(0, D3DDEVTYPE_HAL, p[i].hDeviceWindow, flags, &p[i], &g[i].d);
    if (g[i].d && g_extended) g[i].d->QueryInterface(__uuidof(IDirect3DDevice9Ex), reinterpret_cast<void**>(&g[i].ex));
  }
  check(hr[0] == hr[1], "CreateDevice", hr[0], hr[1]); checkParams(p); g_params = p[1];
  if (FAILED(hr[0]) || FAILED(hr[1])) { // Upstream never destroys such a device, so its window stays in use
    for (auto& s : g) { if (s.d) s.d->Release(); s.d = nullptr; s.ex = nullptr; s.d3d->Release(); s.d3d = nullptr; }
    g_none++; return;
  }
  else {
    compareState();
    for (g_step = 1; g_step <= steps; g_step++) {
      uint32_t k = rnd(100);
      if (k < 14 || (lost() && chance(40))) { doReset(); } else if (k < 34) doPresent(); else if (k < 44) doFill(); else if (k < 52) doFront(); else if (k < 58) doBackContents();
      else if (k < (g_extraAlive ? 64u : 61u)) doExtra(); else if (k < 71) doResource(); else if (k < 80) doStates(); else if (k < 83) doGamma(); else if (k < 89) doCursor(); else if (k < 93) doFocus(); else doOther();
      if (chance(35)) compareState();
      for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
    }
    compareState();
    if (g_extraAlive) doExtra();
    both("release", [](Side& s, int) { for (auto* o : s.held) o->Release(); s.held.clear(); if (s.ex) { s.ex->Release(); s.ex = nullptr; } return HRESULT(s.d->Release()); });
  }
  checkWindows();
  both("interface", [](Side& s, int) { s.d = nullptr; return HRESULT(s.d3d->Release()); });
}

int main(int argc, char** argv) {
  for (int t : { _CRT_WARN, _CRT_ERROR, _CRT_ASSERT }) { _CrtSetReportMode(t, _CRTDBG_MODE_FILE); _CrtSetReportFile(t, _CRTDBG_FILE_STDERR); }
  setvbuf(stdout, nullptr, _IONBF, 0);
  uint32_t sessions = argc > 1 ? atoi(argv[1]) : 20, seed = argc > 2 ? atoi(argv[2]) : 1, steps = argc > 3 ? atoi(argv[3]) : 200, only = argc > 4 ? atoi(argv[4]) : ~0u, last = argc > 5 ? atoi(argv[5]) : only;
  g_verbose = only != ~0u; g_trace = getenv("TRACE");
  for (g_session = 0; g_session < sessions; g_session++) { if (only != ~0u && (g_session < only || g_session > last)) continue; g_rng.seed(uint64_t(seed) * 1000003 + g_session); g_step = 0; session(steps); if (g_bad && getenv("STOP")) break; }
  printf("%u sessions (%u without a device), %u resets (%u worked, %u of them full screen), %u frames, %u surfaces read back, lost %u times\n", sessions, g_none, g_resets, g_resetsOk, g_fullscreen, g_presents, g_reads, g_lost);
  if (getenv("TIMES")) for (auto& [k, v] : g_time[0]) printf("  %-26s %7d calls, upstream %8.3f s, port %8.3f s\n", k.c_str(), g_count[k] / 2, v, g_time[1][k]);
  printf("%llu checks, %llu mismatches\n", (unsigned long long)g_checks, (unsigned long long)g_bad);
  return g_bad != 0;
}
