// Sends random calls to both devices and compares the results, the logs and the whole state.
#include "shared.h"
#include <algorithm>
#include <crtdbg.h>
#include <d3dcompiler.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <set>
#include <sstream>
#include "shader_hlsl.hxx"
void releaseUpstream(); void releasePort();

static unsigned long long calls, lines, sections, words, bad; static std::map<std::string, unsigned long long> seen, succeeded;
static std::mt19937_64 g; static uint32_t r(uint32_t n) { return uint32_t(g() % n); }
static Side* sides[2]; static std::string last; static int current;
static void report(const char* what, const std::string& a, const std::string& b) { if (bad++ < 12) printf("%s after %s\n  upstream: %s\n  port:     %s\n", what, last.c_str(), a.c_str(), b.c_str()); }

// The order in which a state releases its textures differs
static void sortLogs() { for (Side* s : sides) { std::istringstream in(s->log); std::vector<std::string> v; for (std::string l; std::getline(in, l);) v.push_back(l); std::sort(v.begin(), v.end()); s->log.clear(); for (auto& l : v) s->log += l + '\n'; } }
static void compareLogs() {
  if (sides[0]->log == sides[1]->log) { for (char c : sides[0]->log) lines += c == '\n'; sides[0]->log.clear(); sides[1]->log.clear(); return; }
  std::istringstream a(sides[0]->log), b(sides[1]->log); std::string x, y;
  for (;;) { bool m = bool(std::getline(a, x)), n = bool(std::getline(b, y)); if (!m && !n) break; lines++; if (m != n || x != y) { report("log", m ? x : "-", n ? y : "-"); break; } x.clear(); y.clear(); }
  sides[0]->log.clear(); sides[1]->log.clear(); }
static Snapshot shots[2];
static void compareShots(const char* where) {
  if (shots[0].parts.size() != shots[1].parts.size()) report("number of sections", std::to_string(shots[0].parts.size()), std::to_string(shots[1].parts.size()));
  for (size_t i = 0; i < std::min(shots[0].parts.size(), shots[1].parts.size()); i++) { auto& a = shots[0].parts[i]; auto& b = shots[1].parts[i]; sections++; words += (a.size + 3) / 4;
    if (a.size == b.size && !strcmp(a.name, b.name) && !memcmp(a.data, b.data, a.size)) continue;
    if (!a.size || !b.size) { report(where, std::string(a.name) + " " + std::to_string(a.size), std::string(b.name) + " " + std::to_string(b.size)); continue; }
    size_t k = 0; while (k + 1 < std::min(a.size, b.size) / 4 && static_cast<const uint32_t*>(a.data)[k] == static_cast<const uint32_t*>(b.data)[k]) k++;
    char x[64], y[64]; snprintf(x, 64, "%s size %zu [%zu] %x", a.name, a.size, k, a.size >= 4 ? static_cast<const uint32_t*>(a.data)[k] : *static_cast<const uint8_t*>(a.data)); snprintf(y, 64, "%s size %zu [%zu] %x", b.name, b.size, k, b.size >= 4 ? static_cast<const uint32_t*>(b.data)[k] : *static_cast<const uint8_t*>(b.data)); report(where, x, y); }
  shots[0].clear(); shots[1].clear(); }
// How often the state has something in each mask of the texture tracking, to see what is covered
static const char* const masks[] = { "depth", "dref clamp", "type", "projected", "dirty samplers", "GET4", "fetch4", "dirty textures", "target usage", "depth usage", "unresolvable target", "unresolvable depth", "target hazard", "depth hazard", "bound", "upload", "mip generation", "fixed function" };
static unsigned long long covered[18], compared;
static void compareState() { compareLogs(); for (int s : {0, 1}) sides[s]->snapshot(shots[s]); compared++;
  for (auto& p : shots[0].parts) if (!strcmp(p.name, "texture tracking")) for (int i = 0; i < 18; i++) covered[i] += static_cast<const uint32_t*>(p.data)[i] != 0; compareShots("state"); }

// One call on both sides. The function gets the device, the side and its index, and returns the result.
template <typename F> static void both(const char* name, F f) { last = name; calls++; seen[name]++; HRESULT h = 0;
  for (int s : {0, 1}) { current = s; h = f(static_cast<IDirect3DDevice9Ex*>(sides[s]->api()), *sides[s], s); sides[s]->add("%s %lx", name, h); sides[s]->afterCall(); } if (SUCCEEDED(h)) succeeded[name]++; }

// The objects of the application: one pointer for each side
template <typename T> struct Object { T* p[2] = {}; int kind = 0; bool alive() const { return p[0] && p[1]; } };
template <typename T> using Objects = std::vector<Object<T>>;
template <typename T> static Object<T>* pick(Objects<T>& v) { if (v.empty()) return nullptr; auto& o = v[r(uint32_t(v.size()))]; return o.alive() ? &o : nullptr; }
template <typename T> static void drop(const char* name, Object<T>& o) { if (!o.alive()) return; both(name, [&](auto*, Side& side, int s) { side.add("release %lu", o.p[s]->Release()); o.p[s] = nullptr; return S_OK; }); }

// Bytecode
using Words = std::vector<uint32_t>;
struct Code { bool ps; Words w; };
static uint32_t reg(uint32_t type, uint32_t n) { return 0x80000000u | (type & 7) << 28 | (type & 0x18) << 8 | n; }
static uint32_t src(uint32_t type, uint32_t n) { return reg(type, n) | 0xE40000; }
static uint32_t dst(uint32_t type, uint32_t n) { return reg(type, n) | 0xF0000; }
static uint32_t fl(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static Code makeShader(bool ps, uint32_t major, uint32_t minor) {
  Code c = { ps, { (ps ? 0xFFFF0000u : 0xFFFE0000u) | major << 8 | minor } }; auto& w = c.w;
  auto op = [&](uint32_t code, std::initializer_list<uint32_t> a) { w.push_back(code | (major >= 2 ? uint32_t(a.size()) << 24 : 0)); w.insert(w.end(), a); };
  // Constants that the shader defines, up to and over the limits
  const uint32_t limits[] = { 7, 8, 9, 15, 31, 32, 33, 100, 223, 224, 255, 256, 257, 304 };
  for (uint32_t n = r(3); n--;) op(0x51, { dst(2, r(4) ? r(ps ? (major == 1 ? 8 : major == 2 ? 32 : 224) : 250) : limits[r(14)]), fl(float(r(9))), fl(1.0f), fl(-0.0f), fl(0.5f) });
  if (!r(4)) op(0x30, { dst(7, r(4) ? r(16) : 15 + r(3)), 3, 0, 1, 0 });
  if (!r(4)) op(0x2F, { dst(14, r(4) ? r(16) : 15 + r(3)), r(2) });
  bool in = major == 3 || !ps;
  uint32_t samplers = 0;
  if (in) op(0x1F, { 0x80000000u | (r(2) ? 0 : 5) | r(3) << 16, dst(1, 0) });
  if (!ps && major == 3) { op(0x1F, { 0x80000000u, dst(6, 0) }); }
  if (ps && major >= 2) for (uint32_t n = r(5); n--;) { uint32_t s = r(3) ? r(4) : r(16); if (samplers >> s & 1) continue; samplers |= 1u << s; op(0x1F, { 0x80000000u | (2 + r(3)) << 27, dst(10, s) }); }
  if (!ps && major == 3 && !r(4)) { samplers = 1u << r(4); for (int s = 0; s < 4; s++) if (samplers >> s & 1) op(0x1F, { 0x90000000u, dst(10, s) }); }
  uint32_t top = ps ? (major == 1 ? 8 : major == 2 ? 32 : 224) : major == 1 ? 96 : 256;
  op(1, { dst(0, 0), src(2, r(top)) });
  for (uint32_t n = r(6); n--;) op(2, { dst(0, 0), src(0, 0), src(2, r(3) ? r(20) : r(top)) });
  if (!ps && !r(3)) { op(major == 1 ? 1 : 0x2E, { dst(3, 0), src(2, r(8)) }); if (major == 1) op(1, { dst(0, 1), src(2, r(50)) | 0x2000 }); else op(1, { dst(0, 1), src(2, r(50)) | 0x2000, reg(3, 0) }); }
  if (major >= 2 && !(ps && major == 2 && !minor)) {
    if (r(2)) { op(0x28, { src(14, r(16)) }); op(2, { dst(0, 0), src(0, 0), src(2, r(20)) }); op(0x2B, {}); }
    if (!r(3)) { op(0x26, { src(7, r(16)) }); op(2, { dst(0, 0), src(0, 0), src(2, r(20)) }); op(0x27, {}); } }
  for (uint32_t s = 0; s < 16; s++) if (samplers >> s & 1) { if (major == 3) op(0x5F, { dst(0, 1), src(1, 0), src(10, s) }); else op(0x42, { dst(0, 1), src(0, 0), src(10, s) }); }
  if (ps && major >= 2) { op(1, { dst(8, 0), src(0, 0) }); for (uint32_t i = 1; i < 4; i++) if (!r(3)) op(1, { dst(8, i), src(0, 0) }); }
  if (!ps) op(1, { major == 3 ? dst(6, 0) : dst(4, 0), src(0, 0) });
  w.push_back(0xFFFF);
  if (!r(20)) w[0] ^= 1u << r(32);       // damaged. diff/run_shader.sh compares the analysis of worse ones
  for (int i = 0; i < 64; i++) w.push_back(0xFFFF); return c; }       // so that no parser leaves the memory
static std::vector<Code> library;
static void loadLibrary() {
  for (auto& h : kHlsl) for (const char* m : { "_2_0", "_3_0" }) { ID3DBlob* b = nullptr; ID3DBlob* e = nullptr; std::string t = std::string(h.stage) + m;
    if (SUCCEEDED(D3DCompile(h.source, strlen(h.source), nullptr, nullptr, nullptr, "main", t.c_str(), 0, 0, &b, &e))) { Words w(b->GetBufferSize() / 4 + 8, 0xFFFF); memcpy(w.data(), b->GetBufferPointer(), b->GetBufferSize()); library.push_back({ h.stage[0] == 'p', w }); } if (b) b->Release(); if (e) e->Release(); } }

static const uint32_t vendors[] = { 0x10DE, 0x1002, 0x8086, 0x1234 };
unsigned long long volumeSamplers = 0;
uint32_t forcedAnisotropy = 0; float anisotropyBias = 0.0f; unsigned long long forcedSamplers = 0, singleSamplers = 0, biasedSamplers = 0;
#ifdef DIFF_DRAW
static const uint32_t kSingle = 112; // instead of R32F, see run.sh in diff_draw
#else
static const uint32_t kSingle = 114;
#endif
static const uint32_t targetFormats[] = { 21, 21, 22, 23, 26, 31, 34, 35, 36, 64, 110, 112, 113, kSingle, 116, 60, 81, 119, MAKEFOURCC('N','U','L','L') };
static const uint32_t depthFormats[] = { 75, 75, 77, 80, 70, 82, 83, MAKEFOURCC('I','N','T','Z') };
static const uint32_t hacks[] = { MAKEFOURCC('A','2','M','1'), MAKEFOURCC('A','2','M','0'), 0x7FA05000, MAKEFOURCC('I','N','S','T'), MAKEFOURCC('C','E','N','T'), MAKEFOURCC('A','T','O','C'), MAKEFOURCC('S','S','A','A'), MAKEFOURCC('C','O','P','M'), MAKEFOURCC('N','V','D','B'), MAKEFOURCC('G','E','T','4'), MAKEFOURCC('G','E','T','1') };
static uint32_t value() { switch (r(8)) { case 0: return 0; case 1: return 1; case 2: return r(16); case 3: return hacks[r(11)]; case 4: return fl(float(int(r(200)) - 100) / 8); case 5: return fl(0.0f); case 6: return uint32_t(g()); default: return r(4); } }
static float number() { switch (r(6)) { case 0: return 0.0f; case 1: return -0.0f; case 2: return 1.0f; case 3: { uint32_t u = 0x7FC00000 | r(100); float f; memcpy(&f, &u, 4); return f; } default: return float(int(r(2000)) - 1000) / 16; } }
static const D3DTRANSFORMSTATETYPE transforms[] = { D3DTS_VIEW, D3DTS_PROJECTION, D3DTS_TEXTURE0, D3DTS_TEXTURE7, D3DTS_WORLD, D3DTRANSFORMSTATETYPE(257), D3DTRANSFORMSTATETYPE(511) };

#ifdef DIFF_DRAW
static std::map<std::string, unsigned long long> excluded;
#endif
static void session(int steps, std::vector<Code>* corpus) {
  Opts o = { vendors[r(4)], r(2) != 0, r(3) != 0, r(3) != 0, r(2) != 0, r(3) == 0, r(2) != 0, r(2) != 0, r(2) != 0, r(2) != 0, r(2) != 0, r(5) ? 3u : r(4), r(2) != 0, 16u << r(6), false };
#ifdef DIFF_DRAW
  o.draws = r(1u << 16); o.reset = r(4) != 0;
#endif
  for (Side* s : sides) s->begin(o);
  last = "begin"; compareState();
  for (int s : {0, 1}) { sides[s]->defaults(false, shots[s]); sides[s]->defaults(true, shots[s]); } compareShots("defaults"); for (Side* s : sides) s->log.clear();

#ifdef DIFF_DRAW
  std::vector<uint32_t> fill(1024); for (auto& x : fill) x = uint32_t(g());
#endif
  Objects<IDirect3DBaseTexture9> tex; Objects<IDirect3DSurface9> targets, depths; Objects<IDirect3DVertexBuffer9> vbs; Objects<IDirect3DIndexBuffer9> ibs; Objects<IDirect3DVertexDeclaration9> decls;
  Objects<IDirect3DVertexShader9> vss; Objects<IDirect3DPixelShader9> pss; Objects<IDirect3DStateBlock9> blocks; Objects<IDirect3DQuery9> queries;
  auto level = [&](Objects<IDirect3DSurface9>& list, Object<IDirect3DBaseTexture9>& t, UINT l) { Object<IDirect3DSurface9> o; for (int s : {0, 1}) if (t.kind == 0) static_cast<IDirect3DTexture9*>(t.p[s])->GetSurfaceLevel(l, &o.p[s]); else static_cast<IDirect3DCubeTexture9*>(t.p[s])->GetCubeMapSurface(D3DCUBEMAP_FACE_POSITIVE_X, l, &o.p[s]); if (o.p[0] && o.p[1]) list.push_back(o); };
  auto addTexture = [&](int use) { TexDesc t = {}; t.kind = use ? (r(6) ? 0 : 2) : int(r(3)); t.width = 1u << r(8); t.height = t.kind == 2 ? t.width : 1u << r(8); t.depth = t.kind == 1 ? 4 : 1; t.levels = r(2) ? 1 : 2 + r(2) * 0; if (t.levels > 1 && (t.width < 2 || t.height < 2)) t.levels = 1;
    t.format = use == 1 ? targetFormats[r(18)] : use == 2 ? depthFormats[r(8)] : r(2) ? 21 : MAKEFOURCC('D','X','T','5'); t.usage = use == 1 ? D3DUSAGE_RENDERTARGET | (r(4) ? 0 : D3DUSAGE_AUTOGENMIPMAP) : use == 2 ? D3DUSAGE_DEPTHSTENCIL : 0; t.pool = use ? 0 : r(2) * 2; if (!use && !r(8)) t.pool = 1;
    t.shadow = use == 2 && r(2); t.d32f = use == 2 && r(2); t.fetch4 = r(2); t.upload = r(4) == 0; t.mipGen = r(4) == 0;
#ifdef DIFF_DRAW
    t.upload = false; if (t.pool == 1) t.pool = 0; if (use && r(3)) t.width = t.height = 128;    // diff_texture has the uploads
#endif
    Object<IDirect3DBaseTexture9> x; x.kind = t.kind; for (int s : {0, 1}) x.p[s] = sides[s]->texture(t); tex.push_back(x);
    if (use) for (UINT l = 0; l < ((t.usage & D3DUSAGE_AUTOGENMIPMAP) ? 1 : t.levels); l++) level(use == 1 ? targets : depths, x, l); };
  auto addSurface = [&](bool depth, bool foreign) { TexDesc t = {}; t.width = 1 + r(300); t.height = 1 + r(300); t.depth = 1; t.levels = 1; t.usage = depth ? D3DUSAGE_DEPTHSTENCIL : D3DUSAGE_RENDERTARGET; t.format = depth ? depthFormats[r(8)] : targetFormats[r(19)]; const uint32_t samples[] = { 0, 0, 1, 2, 4, 8 }; t.samples = samples[r(6)]; t.quality = t.samples == 1 ? r(4) : 0;
#ifdef DIFF_DRAW
    if (r(4)) { t.width = t.height = r(5) ? 128 : r(2) ? 1 : 200; t.samples = r(3) ? 0 : 4; t.quality = 0; }
#endif
    Object<IDirect3DSurface9> x; for (int s : {0, 1}) x.p[s] = sides[s]->surface(t, foreign); (depth ? depths : targets).push_back(x); };
  for (int i = 0; i < 4; i++) addTexture(0); for (int i = 0; i < 3; i++) addTexture(1); for (int i = 0; i < 2; i++) addTexture(2);
  for (int i = 0; i < 6; i++) addSurface(i > 3, false); addSurface(false, true);
  for (int i = 0; i < 4; i++) { BDesc b = { false, 16 + r(1000), r(2) ? 0u : uint32_t(D3DUSAGE_DYNAMIC), 100, r(3) ? 0u : 2u }; Object<IDirect3DVertexBuffer9> x;
#ifdef DIFF_DRAW
    b.size &= ~3u; if (r(2)) { b.pool = 2; b.usage = D3DUSAGE_DYNAMIC; }
#endif
    for (int s : {0, 1}) x.p[s] = sides[s]->vertexBuffer(b);
#ifdef DIFF_DRAW
    both("fill", [&](auto*, Side&, int s) { void* p = nullptr; HRESULT h = x.p[s]->Lock(0, 0, &p, 0); if (p) memcpy(p, fill.data(), b.size); x.p[s]->Unlock(); return h; });
#endif
    vbs.push_back(x); }
  for (int i = 0; i < 3; i++) { BDesc b = { true, 16 + r(1000), 0, 101 + r(2), 0 }; Object<IDirect3DIndexBuffer9> x;
#ifdef DIFF_DRAW
    b.size &= ~3u; if (r(2)) { b.pool = 2; b.usage = D3DUSAGE_DYNAMIC; }
#endif
    for (int s : {0, 1}) x.p[s] = sides[s]->indexBuffer(b);
#ifdef DIFF_DRAW
    both("fill", [&](auto*, Side&, int s) { void* p = nullptr; HRESULT h = x.p[s]->Lock(0, 0, &p, 0); if (p) memcpy(p, fill.data(), b.size); x.p[s]->Unlock(); return h; });
#endif
    ibs.push_back(x); }
  auto addDecl = [&] { std::vector<D3DVERTEXELEMENT9> e; const BYTE usages[] = { 0, 3, 5, 9, 10, 1, 2, 4, 11 }; std::set<int> used; WORD at = 0; for (uint32_t n = r(6); n--;) { BYTE u = usages[r(9)], x = BYTE(r(3)); if (!used.insert(u * 16 + x).second) continue; e.push_back({ WORD(r(3)), at, BYTE(r(5)), 0, u, x }); at += 16; } e.push_back(D3DDECL_END());
    Object<IDirect3DVertexDeclaration9> x; both("CreateVertexDeclaration", [&](auto* d, Side& side, int s) { HRESULT h = d->CreateVertexDeclaration(e.data(), &x.p[s]); if (x.p[s]) side.name(x.p[s]); return h; }); if (x.alive()) decls.push_back(x); };
  auto addShader = [&] { Code c; if (corpus && r(3)) c = (*corpus)[r(uint32_t(corpus->size()))]; else if (!r(4) && !library.empty()) c = library[r(uint32_t(library.size()))]; else { const uint32_t v[][3] = { {0,1,1},{0,2,0},{0,2,1},{0,3,0},{0,3,0},{0,3,0},{1,1,1},{1,1,4},{1,2,0},{1,2,1},{1,3,0},{1,3,0},{1,3,0},{0,1,0},{0,3,1},{1,3,1},{1,1,5} }; auto& x = v[r(17)]; c = makeShader(x[0], x[1], x[2]); }
    bool ps = r(20) ? c.ps : !c.ps; const DWORD* code = r(100) ? reinterpret_cast<const DWORD*>(c.w.data()) : nullptr;
    if (ps) { Object<IDirect3DPixelShader9> x; both("CreatePixelShader", [&](auto* d, Side& side, int s) { IDirect3DPixelShader9* p = reinterpret_cast<IDirect3DPixelShader9*>(8); HRESULT h = d->CreatePixelShader(code, &p); side.add("output %d", p == nullptr); if (SUCCEEDED(h)) { side.name(x.p[s] = p); UINT n = 0; p->GetFunction(nullptr, &n); side.add("size %u", n); } return h; }); if (x.alive()) pss.push_back(x); }
    else { Object<IDirect3DVertexShader9> x; both("CreateVertexShader", [&](auto* d, Side& side, int s) { IDirect3DVertexShader9* p = reinterpret_cast<IDirect3DVertexShader9*>(8); HRESULT h = d->CreateVertexShader(code, &p); side.add("output %d", p == reinterpret_cast<IDirect3DVertexShader9*>(8)); if (SUCCEEDED(h)) { side.name(x.p[s] = p); UINT n = 0; p->GetFunction(nullptr, &n); side.add("size %u", n); } return h; }); if (x.alive()) vss.push_back(x); } };
  for (int i = 0; i < 3; i++) addDecl(); for (int i = 0; i < 6; i++) addShader();

#ifdef DIFF_DRAW
#include "../diff_draw/draws.inl"
  const uint32_t weights = 1760;
#else
  const uint32_t weights = 1000;
#endif
  for (int step = 0; step < steps; step++) {
    uint32_t op = r(weights); bool null = !r(40);
#ifdef DIFF_DRAW
    if (op >= 1000) { drawStep(op - 1000); } else
#endif
    if (op < 200) { DWORD n = r(4) ? 7 + r(203) : r(3) ? r(256) : uint32_t(g()), v = value(); if (!r(3)) { const DWORD often[] = { D3DRS_POINTSIZE, D3DRS_ADAPTIVETESS_X, D3DRS_ADAPTIVETESS_Y, D3DRS_ADAPTIVETESS_Z, D3DRS_ALPHATESTENABLE, D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_COLORWRITEENABLE, D3DRS_COLORWRITEENABLE1, D3DRS_CLIPPLANEENABLE, D3DRS_FOGENABLE, D3DRS_POINTSCALEENABLE, D3DRS_STENCILREF, D3DRS_BLENDFACTOR, D3DRS_MULTISAMPLEMASK }; n = often[r(15)]; }
      both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRENDERSTATETYPE(n), v); }); both("GetRenderState", [&](auto* d, Side& side, int) { DWORD x = 77; HRESULT h = d->GetRenderState(D3DRENDERSTATETYPE(n), null ? nullptr : &x); side.add("value %lx", x); return h; }); }
    else if (op < 280) { DWORD n = r(8) ? r(17) : 257 + r(5); if (n == 16) n = r(2) ? 260 : 16; D3DSAMPLERSTATETYPE t = D3DSAMPLERSTATETYPE(r(3) ? 1 + r(13) : r(2) ? D3DSAMP_MIPMAPLODBIAS : D3DSAMP_MAGFILTER); DWORD v = r(4) ? (t == D3DSAMP_MIPMAPLODBIAS && r(2) ? hacks[9 + r(2)] : r(5)) : value();
      both("SetSamplerState", [&](auto* d, Side&, int) { return d->SetSamplerState(n, t, v); }); both("GetSamplerState", [&](auto* d, Side& side, int) { DWORD x = 77; HRESULT h = d->GetSamplerState(n, t, null ? nullptr : &x); side.add("value %lx", x); return h; }); }
    else if (op < 350) { DWORD n = r(10); D3DTEXTURESTAGESTATETYPE t = D3DTEXTURESTAGESTATETYPE(r(5) ? 1 + r(32) : r(40)); DWORD v = r(2) ? r(8) : t == D3DTSS_TEXTURETRANSFORMFLAGS ? r(5) | r(2) << 8 : value();
      both("SetTextureStageState", [&](auto* d, Side&, int) { return d->SetTextureStageState(n, t, v); }); both("GetTextureStageState", [&](auto* d, Side& side, int) { DWORD x = 77; HRESULT h = d->GetTextureStageState(n, t, null ? nullptr : &x); side.add("value %lx", x); return h; }); }
    else if (op < 450) { DWORD n = r(8) ? r(4) : r(2) ? r(16) : r(2) ? 257 + r(4) : 17 + r(100); auto* t = r(5) ? pick(tex) : nullptr;
      both("SetTexture", [&](auto* d, Side&, int s) { return d->SetTexture(n, t ? t->p[s] : nullptr); }); both("GetTexture", [&](auto* d, Side& side, int) { IDirect3DBaseTexture9* x = reinterpret_cast<IDirect3DBaseTexture9*>(8); HRESULT h = d->GetTexture(n, null ? nullptr : &x); if (!null) { side.add("texture %u", side.id(x)); if (x) side.add("count %lu", x->Release()); } return h; }); }
    else if (op < 460) { auto& list = r(2) ? targets : depths; auto* t = pick(list); DWORD n = r(3), slot = r(4); // A texture that is a target as well
      if (t) { Object<IDirect3DBaseTexture9> x; for (int s : {0, 1}) { void* c = nullptr; t->p[s]->GetContainer(__uuidof(IDirect3DBaseTexture9), &c); x.p[s] = static_cast<IDirect3DBaseTexture9*>(c); }
        for (int k = 0; k < 3; k++) { bool first = r(2); if (first) both("SetTexture", [&](auto* d, Side&, int s) { return d->SetTexture(slot, x.p[s]); }); else if (&list == &targets) both("SetRenderTarget", [&](auto* d, Side&, int s) { return d->SetRenderTarget(n, t->p[s]); }); else both("SetDepthStencilSurface", [&](auto* d, Side&, int s) { return d->SetDepthStencilSurface(t->p[s]); });
          if (!r(3)) { DWORD st = r(2) ? n ? D3DRS_COLORWRITEENABLE1 + n - 1 : D3DRS_COLORWRITEENABLE : r(2) ? D3DRS_ZWRITEENABLE : D3DRS_ZENABLE, v = r(2) * 15; both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRENDERSTATETYPE(st), v); }); } if (!r(3)) if (auto* v = pick(pss)) both("SetPixelShader", [&](auto* d, Side&, int s) { return d->SetPixelShader(v->p[s]); }); for (Side* s : sides) s->sync(); compareState(); if (r(2)) for (Side* s : sides) s->clean(0x07FFFFFF); }
        for (int s : {0, 1}) if (x.p[s]) x.p[s]->Release(); } }
    else if (op < 490) { auto* t = r(8) ? pick(targets) : r(4) ? nullptr : pick(depths); DWORD n = r(2) ? 0 : r(6);
      both("SetRenderTarget", [&](auto* d, Side&, int s) { return d->SetRenderTarget(n, t ? t->p[s] : nullptr); }); n = r(4); both("GetRenderTarget", [&](auto* d, Side& side, int) { IDirect3DSurface9* x = reinterpret_cast<IDirect3DSurface9*>(8); HRESULT h = d->GetRenderTarget(n, null ? nullptr : &x); if (!null) { side.add("surface %u", side.id(x)); if (x) x->Release(); } return h; }); }
    else if (op < 510) { auto* t = r(5) ? pick(depths) : r(2) ? nullptr : pick(targets);
      both("SetDepthStencilSurface", [&](auto* d, Side&, int s) { return d->SetDepthStencilSurface(t ? t->p[s] : nullptr); }); both("GetDepthStencilSurface", [&](auto* d, Side& side, int) { IDirect3DSurface9* x = reinterpret_cast<IDirect3DSurface9*>(8); HRESULT h = d->GetDepthStencilSurface(null ? nullptr : &x); if (!null) { side.add("surface %u", side.id(x)); if (x) x->Release(); } return h; }); }
    else if (op < 550) { auto* v = r(6) ? pick(vss) : nullptr; both("SetVertexShader", [&](auto* d, Side&, int s) { return d->SetVertexShader(v ? v->p[s] : nullptr); }); both("GetVertexShader", [&](auto* d, Side& side, int) { IDirect3DVertexShader9* x = nullptr; HRESULT h = d->GetVertexShader(null ? nullptr : &x); side.add("shader %u", side.id(x)); if (x) x->Release(); return h; }); }
    else if (op < 590) { auto* v = r(6) ? pick(pss) : nullptr; both("SetPixelShader", [&](auto* d, Side&, int s) { return d->SetPixelShader(v ? v->p[s] : nullptr); }); both("GetPixelShader", [&](auto* d, Side& side, int) { IDirect3DPixelShader9* x = nullptr; HRESULT h = d->GetPixelShader(null ? nullptr : &x); side.add("shader %u", side.id(x)); if (x) x->Release(); return h; }); }
    else if (op < 690) { bool ps = r(2); int type = int(r(3)); uint32_t hw = type ? 16 : ps ? 224 : 256, sw = type ? (ps ? 16 : 2048) : ps ? 224 : 8192; UINT at = r(3) ? r(hw) : r(2) ? r(sw + 10) : hw - 1 + r(3), n = r(3) ? 1 + r(4) : r(3) ? r(hw + 5) : r(2) ? sw - std::min(at, sw) + r(2) : 0; static std::vector<uint32_t> data(8300 * 4), out(8300 * 4); static std::vector<uint32_t> old;
      if (n > 8300) n = 8300; for (uint32_t i = 0; i < std::min(n, 300u) * 4; i++) data[i] = type == 0 ? fl(number()) : r(3); if (!r(4)) for (uint32_t i = 0; i < std::min(n, 300u) * 4; i++) data[i] = 0;
      const void* p = null ? nullptr : data.data(); const char* names[2][3] = { { "SetVertexShaderConstantF", "SetVertexShaderConstantI", "SetVertexShaderConstantB" }, { "SetPixelShaderConstantF", "SetPixelShaderConstantI", "SetPixelShaderConstantB" } };
      for (int times = r(4) ? 1 : 2; times--;) both(names[ps][type], [&](auto* d, Side&, int) { auto* f = static_cast<const float*>(p); auto* i = static_cast<const int*>(p); return ps ? type == 0 ? d->SetPixelShaderConstantF(at, f, n) : type == 1 ? d->SetPixelShaderConstantI(at, i, n) : d->SetPixelShaderConstantB(at, i, n) : type == 0 ? d->SetVertexShaderConstantF(at, f, n) : type == 1 ? d->SetVertexShaderConstantI(at, i, n) : d->SetVertexShaderConstantB(at, i, n); });
      if (!r(2)) at = r(sw + 2), n = r(sw - std::min(at, sw) + 2);
      both(ps ? "GetPixelShaderConstant" : "GetVertexShaderConstant", [&](auto* d, Side& side, int) { std::fill(out.begin(), out.end(), 0xABABABABu); auto* f = reinterpret_cast<float*>(null ? nullptr : out.data()); auto* i = reinterpret_cast<int*>(f); HRESULT h = ps ? type == 0 ? d->GetPixelShaderConstantF(at, f, n) : type == 1 ? d->GetPixelShaderConstantI(at, i, n) : d->GetPixelShaderConstantB(at, i, n) : type == 0 ? d->GetVertexShaderConstantF(at, f, n) : type == 1 ? d->GetVertexShaderConstantI(at, i, n) : d->GetVertexShaderConstantB(at, i, n); side.add("data %llx", (unsigned long long)Side::hash(out.data(), 1100 * 4)); return h; }); }
    else if (op < 720) { auto* v = r(6) ? pick(vbs) : nullptr; UINT n = r(5) ? r(3) : r(18), at = r(3) ? r(3) * 60 : uint32_t(g()), stride = r(4) * 8;
      both("SetStreamSource", [&](auto* d, Side&, int s) { return d->SetStreamSource(n, v ? v->p[s] : nullptr, at, stride); }); both("GetStreamSource", [&](auto* d, Side& side, int) { IDirect3DVertexBuffer9* x = nullptr; UINT a = 7, b = 7; int skip = null ? int(at % 3) : 3; HRESULT h = d->GetStreamSource(n, skip == 0 ? nullptr : &x, skip == 1 ? nullptr : &a, skip == 2 ? nullptr : &b); side.add("buffer %u %u %u", side.id(x), a, b); if (x) x->Release(); return h; }); }
    else if (op < 735) { UINT n = r(5) ? r(3) : r(18); const UINT s[] = { 0, 1, 5, D3DSTREAMSOURCE_INDEXEDDATA | 1, D3DSTREAMSOURCE_INDEXEDDATA | 7, D3DSTREAMSOURCE_INSTANCEDATA | 1, D3DSTREAMSOURCE_INSTANCEDATA | 3, D3DSTREAMSOURCE_INSTANCEDATA | D3DSTREAMSOURCE_INDEXEDDATA | 1 }; UINT v = s[r(8)];
      both("SetStreamSourceFreq", [&](auto* d, Side&, int) { return d->SetStreamSourceFreq(n, v); }); both("GetStreamSourceFreq", [&](auto* d, Side& side, int) { UINT x = 7; HRESULT h = d->GetStreamSourceFreq(n, null ? nullptr : &x); side.add("value %u", x); return h; }); }
    else if (op < 750) { auto* v = r(5) ? pick(ibs) : nullptr; both("SetIndices", [&](auto* d, Side&, int s) { return d->SetIndices(v ? v->p[s] : nullptr); }); both("GetIndices", [&](auto* d, Side& side, int) { IDirect3DIndexBuffer9* x = nullptr; HRESULT h = d->GetIndices(null ? nullptr : &x); side.add("buffer %u", side.id(x)); if (x) x->Release(); return h; }); }
    else if (op < 775) { auto* v = r(6) ? pick(decls) : nullptr; const DWORD fvfs[] = { 0, D3DFVF_XYZ, D3DFVF_XYZRHW | D3DFVF_TEX1, D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX2, D3DFVF_XYZB3 | D3DFVF_LASTBETA_UBYTE4 | D3DFVF_NORMAL, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_PSIZE }; DWORD f = fvfs[r(6)];
      if (r(2)) both("SetVertexDeclaration", [&](auto* d, Side&, int s) { return d->SetVertexDeclaration(v ? v->p[s] : nullptr); }); else both("SetFVF", [&](auto* d, Side& side, int) { HRESULT h = d->SetFVF(f); IDirect3DVertexDeclaration9* x = nullptr; if (f) d->GetVertexDeclaration(&x); DWORD k = 0; d->GetFVF(&k); if (x && k == f) side.ids[x] = 0x70000000u | f; if (x) x->Release(); return h; });
      both("GetFVF", [&](auto* d, Side& side, int) { DWORD x = 7; HRESULT h = d->GetFVF(null ? nullptr : &x); side.add("fvf %lx", x); return h; }); both("GetVertexDeclaration", [&](auto* d, Side& side, int) { IDirect3DVertexDeclaration9* x = nullptr; HRESULT h = d->GetVertexDeclaration(null ? nullptr : &x); DWORD k = 0; d->GetFVF(&k); side.add("declaration %u", k && x ? 0 : side.id(x)); if (x) x->Release(); return h; }); }
    else if (op < 800) { D3DVIEWPORT9 v = { r(3), r(3), r(4) * 100, r(4) * 100, r(3) ? 0.0f : number(), r(3) ? 1.0f : number() }; RECT q = { LONG(r(3)), LONG(r(3)), LONG(r(4) * 50) - 10, LONG(r(4) * 50) };
      if (r(2)) { both("SetViewport", [&](auto* d, Side&, int) { return d->SetViewport(null ? nullptr : &v); }); both("GetViewport", [&](auto* d, Side& side, int) { D3DVIEWPORT9 x = {}; HRESULT h = d->GetViewport(null ? nullptr : &x); side.add("viewport %llx", Side::hash(&x, sizeof x)); return h; }); }
      else { both("SetScissorRect", [&](auto* d, Side&, int) { return d->SetScissorRect(null ? nullptr : &q); }); both("GetScissorRect", [&](auto* d, Side& side, int) { RECT x = {}; HRESULT h = d->GetScissorRect(null ? nullptr : &x); side.add("scissor %ld %ld %ld %ld", x.left, x.top, x.right, x.bottom); return h; }); } }
    else if (op < 825) { D3DTRANSFORMSTATETYPE t = transforms[r(7)]; D3DMATRIX m; for (auto& x : m.m) for (float& y : x) y = r(3) ? float(int(r(5)) - 2) : float(int(r(2000)) - 1000) / 16; // which of two NaNs a sum keeps is up to the compiler
      if (!r(3)) m = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 }; if (!r(4)) m = { 1,0,0,0, 0,1,0,0, 0,0,1,1, 0,0,-1,0 }; const D3DMATRIX* p = null ? nullptr : &m;
      if (r(3)) both("SetTransform", [&](auto* d, Side&, int) { return d->SetTransform(t, p); }); else both("MultiplyTransform", [&](auto* d, Side&, int) { return d->MultiplyTransform(t, p); });
      both("GetTransform", [&](auto* d, Side& side, int) { D3DMATRIX x = {}; HRESULT h = d->GetTransform(t, null ? nullptr : &x); side.add("matrix %llx", Side::hash(&x, 64)); return h; }); }
    else if (op < 840) { DWORD n = r(8); float p[4] = { number(), number(), number(), number() }; if (!r(3)) p[0] = p[1] = p[2] = p[3] = 0; both("SetClipPlane", [&](auto* d, Side&, int) { return d->SetClipPlane(n, null ? nullptr : p); }); both("GetClipPlane", [&](auto* d, Side& side, int) { float x[4] = {}; HRESULT h = d->GetClipPlane(n, null ? nullptr : x); side.add("plane %llx", Side::hash(x, 16)); return h; }); }
    else if (op < 865) { DWORD n = r(4) ? r(10) : r(300); D3DLIGHT9 l = {}; l.Type = D3DLIGHTTYPE(r(5)); l.Diffuse.r = number(); l.Range = number(); D3DMATERIAL9 m = {}; m.Diffuse.g = number(); m.Power = number();
      switch (r(4)) { case 0: both("SetLight", [&](auto* d, Side&, int) { return d->SetLight(n, null ? nullptr : &l); }); break; case 1: { BOOL e = r(3); both("LightEnable", [&](auto* d, Side&, int) { return d->LightEnable(n, e); }); break; } case 2: both("SetMaterial", [&](auto* d, Side&, int) { return d->SetMaterial(null ? nullptr : &m); }); break; default: both("GetMaterial", [&](auto* d, Side& side, int) { D3DMATERIAL9 x = {}; HRESULT h = d->GetMaterial(null ? nullptr : &x); side.add("material %llx", Side::hash(&x, sizeof x)); return h; }); }
      both("GetLight", [&](auto* d, Side& side, int) { D3DLIGHT9 x = {}; HRESULT h = d->GetLight(n, null ? nullptr : &x); side.add("light %llx", Side::hash(&x, sizeof x)); return h; }); both("GetLightEnable", [&](auto* d, Side& side, int) { BOOL x = 7; HRESULT h = d->GetLightEnable(n, null ? nullptr : &x); side.add("enabled %d", x); return h; }); }
    else if (op < 880) { switch (r(5)) {
      case 0: { float f = number(); both("SetNPatchMode", [&](auto* d, Side& side, int) { HRESULT h = d->SetNPatchMode(f); side.add("patches %x", fl(d->GetNPatchMode())); return h; }); break; }
      case 1: { BOOL b = r(2); both("SetSoftwareVertexProcessing", [&](auto* d, Side& side, int) { HRESULT h = d->SetSoftwareVertexProcessing(b); side.add("software %d", d->GetSoftwareVertexProcessing()); return h; }); break; }
      case 2: { D3DCLIPSTATUS9 c = { r(9), r(9) }; both("SetClipStatus", [&](auto* d, Side& side, int) { HRESULT h = d->SetClipStatus(null ? nullptr : &c); D3DCLIPSTATUS9 x = {}; d->GetClipStatus(&x); side.add("status %lx %lx %lx", x.ClipUnion, x.ClipIntersection, d->GetClipStatus(nullptr)); return h; }); break; }
      case 3: { UINT n = r(4); PALETTEENTRY e[256]; for (auto& x : e) x = { BYTE(g()), 1, 2, 3 }; both("SetPaletteEntries", [&](auto* d, Side& side, int) { HRESULT h = d->SetPaletteEntries(n, null ? nullptr : e); PALETTEENTRY x[256] = {}; side.add("entries %lx %llx %lx", d->GetPaletteEntries((n + 1) % 4, x), Side::hash(x, sizeof x), d->GetPaletteEntries(n, nullptr)); return h; }); break; }
      default: { UINT n = r(9); both("SetCurrentTexturePalette", [&](auto* d, Side& side, int) { HRESULT h = d->SetCurrentTexturePalette(n); UINT x = 0; d->GetCurrentTexturePalette(&x); side.add("palette %u %lx", x, d->GetCurrentTexturePalette(nullptr)); return h; }); } } }
    else if (op < 920) { Object<IDirect3DStateBlock9> x; D3DSTATEBLOCKTYPE t = D3DSTATEBLOCKTYPE(r(10) ? 1 + r(3) : r(6));
      switch (r(6)) {
      case 0: both("CreateStateBlock", [&](auto* d, Side& side, int s) { HRESULT h = d->CreateStateBlock(t, null ? nullptr : &x.p[s]); if (x.p[s]) side.name(x.p[s]); return h; }); break;
      case 1: case 2: both("BeginStateBlock", [&](auto* d, Side&, int) { return d->BeginStateBlock(); }); break;
      case 3: both("EndStateBlock", [&](auto* d, Side& side, int s) { HRESULT h = d->EndStateBlock(null ? nullptr : &x.p[s]); if (x.p[s]) side.name(x.p[s]); return h; }); break;
      case 4: if (auto* b = pick(blocks)) both("Capture", [&](auto*, Side&, int s) { return b->p[s]->Capture(); }); break;
      default: if (auto* b = pick(blocks)) both("Apply", [&](auto*, Side&, int s) { return b->p[s]->Apply(); }); }
      if (x.alive() && x.p[1]) blocks.push_back(x); if (blocks.size() > 6) { compareLogs(); drop("release block", blocks[0]); sortLogs(); blocks.erase(blocks.begin()); }
      for (auto& b : blocks) if (b.alive()) { compareLogs(); for (int s : {0, 1}) sides[s]->block(b.p[s], shots[s]); compareShots("state block"); } }
    else if (op < 955) { switch (r(7)) {
      case 0: { D3DQUERYTYPE t = D3DQUERYTYPE(r(8) ? r(2) ? 8 + r(2) : 10 + r(3) : r(24)); if (!r(6)) t = D3DQUERYTYPE_VCACHE; Object<IDirect3DQuery9> x; both("CreateQuery", [&](auto* d, Side& side, int s) { HRESULT h = d->CreateQuery(t, null ? nullptr : &x.p[s]); if (x.p[s]) side.add("type %d size %lu", x.p[s]->GetType(), x.p[s]->GetDataSize()); return h; }); if (x.alive()) queries.push_back(x); break; }
      case 1: case 2: if (auto* q = pick(queries)) { DWORD f = r(2) ? D3DISSUE_END : r(6) ? D3DISSUE_BEGIN : r(4); for (int times = r(20) ? 1 : 20; times--;) both("Issue", [&](auto*, Side&, int s) { return q->p[s]->Issue(f); }); } break;
      case 3: if (auto* q = pick(queries)) for (int n = 14 + int(r(6)); n--;) { both("Issue", [&](auto*, Side&, int s) { return q->p[s]->Issue(D3DISSUE_END); }); for (Side* s : sides) s->sync(); both("GetData", [&](auto*, Side& side, int s) { side.queryStatus = 1; uint8_t x[64]; return q->p[s]->GetData(x, q->p[s]->GetDataSize(), D3DGETDATA_FLUSH); }); } break; // Waits for each
      default: if (auto* q = pick(queries)) { int status = int(r(4) ? 1 + r(2) : r(4)); uint64_t a = g() >> r(64), b = g() >> r(64); DWORD n = r(4) ? q->p[0]->GetDataSize() : r(q->p[0]->GetDataSize() + 1), f = r(3) ? D3DGETDATA_FLUSH : 0; for (int times = r(8) ? 1 : 20; times--;) both("GetData", [&](auto*, Side& side, int s) { side.queryStatus = status; side.queryValues[0] = a; side.queryValues[1] = b; uint8_t x[64]; memset(x, 0xAB, 64); HRESULT h = q->p[s]->GetData(null ? nullptr : x, n, f); side.add("data %llx", Side::hash(x, 64)); return h; }); } } }
    else if (op < 975) { for (int n = 1 + int(r(3)); n--;) { bool points = !r(3); both("draw", [&](auto*, Side& side, int) { side.draw(points); return S_OK; });
        bool ps = r(2); UINT at = r(3) ? r(24) : r(256); float f[4] = { number(), number(), 1, 2 }; int i[4] = { int(r(9)), 1, 2, 3 }; if (r(3)) both("SetShaderConstantF", [&](auto* d, Side&, int) { return ps ? d->SetPixelShaderConstantF(at, f, 1) : d->SetVertexShaderConstantF(at, f, 1); }); else both("SetShaderConstantI", [&](auto* d, Side&, int) { return ps ? d->SetPixelShaderConstantI(at % 16, i, 1) : d->SetVertexShaderConstantI(at % 16, i, 1); }); }
      both("contents", [&](auto*, Side& side, int) { side.contents(); return S_OK; }); }
    else if (op < 978) { D3DMATRIX m = { 1,0,0,0, 0,1,0,0, 0,0,2,1, 0,0,0,1 }; if (r(2)) m._34 = 0; DWORD mode = r(4), fvf = r(3) ? D3DFVF_XYZ : D3DFVF_XYZRHW; // Fog of the fixed function
      both("SetTransform", [&](auto* d, Side&, int) { return d->SetTransform(D3DTS_PROJECTION, &m); }); both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRS_FOGENABLE, 1); }); both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRS_FOGTABLEMODE, mode); }); both("SetFVF", [&](auto* d, Side& side, int) { return d->SetFVF(fvf); }); both("draw", [&](auto*, Side& side, int) { side.draw(false); return S_OK; }); }
    else if (op < 985) for (int n = 2 + int(r(6)); n--;) { const DWORD states[] = { D3DRS_POINTSIZE, D3DRS_ADAPTIVETESS_X, D3DRS_ADAPTIVETESS_Y, D3DRS_ADAPTIVETESS_Z, D3DRS_ALPHATESTENABLE, D3DRS_ZENABLE }; DWORD x = states[r(6)], v = r(3) ? hacks[r(9)] : r(2) ? 0 : fl(1.0f); if (x == D3DRS_ALPHATESTENABLE || x == D3DRS_ZENABLE) v = r(2); if (x == D3DRS_ADAPTIVETESS_X && r(2)) v = hacks[8]; if (x == D3DRS_ADAPTIVETESS_Y && r(2)) v = hacks[5]; if (x == D3DRS_POINTSIZE && r(3)) v = hacks[r(5)]; // Driver hacks
      if (!r(3)) if (auto* t = pick(depths)) both("SetDepthStencilSurface", [&](auto* d, Side&, int s) { return d->SetDepthStencilSurface(t->p[s]); }); if (!r(3)) if (auto* t = pick(tex)) both("SetTexture", [&](auto* d, Side&, int s) { return d->SetTexture(0, t->p[s]); });
      both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRENDERSTATETYPE(x), v); }); for (Side* s : sides) s->sync(); compareState(); }
    else if (op < 988) { int l = r(2) ? 0 : 1 + int(r(2)); both("lost", [&](auto*, Side& side, int) { side.setLost(l); return S_OK; }); }
    else if (op < 992) both("complete", [&](auto*, Side& side, int) { side.complete(); return S_OK; });
    else if (op < 996) { if (r(2)) addShader(); else addDecl(); if (vss.size() > 8) { drop("release shader", vss[0]); vss.erase(vss.begin()); } if (pss.size() > 8) { drop("release shader", pss[0]); pss.erase(pss.begin()); } }
    else if (r(3) == 0) { // Until the constant buffers start again at the beginning
      bool planes = r(2); if (planes) both("SetRenderState", [&](auto* d, Side&, int) { return d->SetRenderState(D3DRS_CLIPPLANEENABLE, 63); });
      for (int i = 0; i < 300 && !bad; i++) { float f[4] = { float(step), float(i), 1, 2 }; if (planes) both("SetClipPlane", [&](auto* d, Side&, int) { return d->SetClipPlane(i % 6, f); }); else { both("SetVertexShaderConstantF", [&](auto* d, Side&, int) { return d->SetVertexShaderConstantF(0, f, 1); }); both("SetPixelShaderConstantF", [&](auto* d, Side&, int) { return d->SetPixelShaderConstantF(0, f, 1); }); }
        both("draw", [&](auto*, Side& side, int) { side.draw(false); return S_OK; }); both("contents", [&](auto*, Side& side, int) { side.contents(); return S_OK; }); compareLogs(); } }
    else switch (r(4)) { case 0: if (auto* x = pick(tex)) { drop("release texture", *x); addTexture(int(r(3))); } break; case 1: if (auto* x = pick(vbs)) drop("release buffer", *x); break; case 2: if (auto* x = pick(decls)) drop("release declaration", *x); break; default: if (auto* x = pick(queries)) drop("release query", *x); }
    // At least so often that no chunk is full: commands have other sizes in the port
    if (r(4) || step % 16 == 15) { for (Side* s : sides) s->sync(); compareState(); if (r(2)) { uint32_t f = uint32_t(g() | g()); for (Side* s : sides) s->clean(f); }
      auto count = [&](auto& list, int kind) { for (auto& x : list) if (x.alive()) for (int s : {0, 1}) sides[s]->add("private %ld", sides[s]->references(x.p[s], kind < 0 ? x.kind : kind)); };
      if (!r(8)) { count(tex, -1); for (auto& x : tex) if (x.alive()) for (int s : {0, 1}) sides[s]->add("texture state %ld", sides[s]->textureState(x.p[s])); count(vbs, 4); count(ibs, 5); count(decls, 6); count(vss, 7); count(pss, 8); count(blocks, 9); count(queries, 10); compareLogs(); } }
    if (bad > 12) return;
  }
  auto all = [](const char* n, auto& list) { for (auto& x : list) drop(n, x); };
  compareLogs(); all("release block", blocks); sortLogs(); all("release query", queries); last = "end"; for (Side* s : sides) s->end(); sortLogs(); compareLogs();
  all("release surface", targets); all("release surface", depths); all("release texture", tex); all("release buffer", vbs); all("release buffer", ibs); all("release declaration", decls); all("release shader", vss); all("release shader", pss);
  for (Side* s : sides) s->sync(); compareLogs(); releaseUpstream(); releasePort(); for (Side* s : sides) s->freeAll();
}

// Where a crash is, for llvm-symbolizer --relative-address --obj=<program>. Build with EXTRA="-g -gcodeview" LINK=-g.
static LONG WINAPI crash(EXCEPTION_POINTERS* e) {
  auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)); printf("exception %lx after %s, side %d, log:\n%s\nframes", e->ExceptionRecord->ExceptionCode, last.c_str(), current, sides[current]->log.c_str());
  CONTEXT c = *e->ContextRecord; for (int i = 0; i < 40 && c.Rip; i++) { if (c.Rip < 65536) { printf(" missing"); c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp); c.Rsp += 8; continue; } printf(" 0x%llx", (unsigned long long)(c.Rip - base)); DWORD64 image, frame; void* data; auto* f = RtlLookupFunctionEntry(c.Rip, &image, nullptr); if (!f) { c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp); c.Rsp += 8; continue; } RtlVirtualUnwind(0, image, c.Rip, f, &c, &data, &frame, nullptr); }
  printf("\n"); ExitProcess(3); }

int main(int argc, char** argv) {
  SetUnhandledExceptionFilter(crash);
  for (int t : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) { _CrtSetReportMode(t, _CRTDBG_MODE_FILE); _CrtSetReportFile(t, _CRTDBG_FILE_STDERR); }
  setvbuf(stdout, nullptr, _IONBF, 0);
  int sessions = argc > 1 ? atoi(argv[1]) : 2000; g.seed(argc > 2 ? atoi(argv[2]) : 1); sides[0] = &upstream(); sides[1] = &port(); loadLibrary();
  std::vector<Code> corpus; if (argc > 3) for (auto& f : std::filesystem::recursive_directory_iterator(argv[3])) if (auto e = f.path().extension(); e == ".vso" || e == ".pso") { std::ifstream in(f.path(), std::ios::binary); std::string b((std::istreambuf_iterator<char>(in)), {}); Words w(b.size() / 4 + 8, 0xFFFF); memcpy(w.data(), b.data(), b.size()); corpus.push_back({ e == ".pso", w }); }
  if (argc > 3) printf("%zu shaders of the game\n", corpus.size());
  for (int n = 0; n < sessions && bad <= 12; n++) session(500, corpus.empty() ? nullptr : &corpus);
#ifdef DIFF_DRAW
#ifdef DIFF_DRAW
  printf("  expected, more anisotropy than upstream: %llu samplers\n", forcedSamplers);
  printf("  expected, anisotropy without mips: %llu samplers\n  expected, bias with anisotropy: %llu samplers\n", singleSamplers, biasedSamplers);
#endif
  for (auto& s : excluded) printf("  left out, %s: %llu\n", s.first.c_str(), s.second);
#endif
  printf("  expected, dirty because a volume texture comes or goes: %llu samplers\n", volumeSamplers);
  for (auto& s : seen) printf("  %s: %llu, %llu succeeded\n", s.first.c_str(), s.second, succeeded[s.first]);
  printf("of %llu states:", compared); for (int i = 0; i < 18; i++) printf(" %s %llu", masks[i], covered[i]); printf("\n");
  printf("%llu calls on each side; %llu results and commands, %llu parts of the state (%llu words): %llu checks, %llu mismatches\n", calls, lines, sections, words, lines + sections, bad); return bad != 0;
}
