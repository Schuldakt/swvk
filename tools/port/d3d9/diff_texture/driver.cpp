// Runs random textures, surfaces and copies on both sides and compares the logs, line by line.
#include "shared.h"
#include <crtdbg.h>
#include <algorithm>
#include <random>
#include <sstream>
#include <dbghelp.h>

// Says where a crash is. Both sides run in one process.
static LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
  HANDLE p = GetCurrentProcess(); SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME); SymInitialize(p, nullptr, TRUE); CONTEXT c = *e->ContextRecord; STACKFRAME64 f = {};
  f.AddrPC.Offset = c.Rip; f.AddrFrame.Offset = c.Rbp; f.AddrStack.Offset = c.Rsp; f.AddrPC.Mode = f.AddrFrame.Mode = f.AddrStack.Mode = AddrModeFlat; printf("crash %lx\n", e->ExceptionRecord->ExceptionCode);
  for (int i = 0; i < 14 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, p, GetCurrentThread(), &f, &c, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr); i++) {
    alignas(SYMBOL_INFO) char b[sizeof(SYMBOL_INFO) + 256]; auto* s = reinterpret_cast<SYMBOL_INFO*>(b); s->SizeOfStruct = sizeof(SYMBOL_INFO); s->MaxNameLen = 255; DWORD64 o; DWORD x; IMAGEHLP_LINE64 l = { sizeof(l) };
    if (!SymFromAddr(p, f.AddrPC.Offset, &o, s)) strcpy(s->Name, "?"); bool n = SymGetLineFromAddr64(p, f.AddrPC.Offset - 1, &x, &l); printf("  %s %s:%lu\n", s->Name, n ? l.FileName : "", n ? l.LineNumber : 0); }
  fflush(stdout); return EXCEPTION_EXECUTE_HANDLER; }

static unsigned long long checks, bad, left; static std::map<std::string, unsigned long long> seen, results;
static std::vector<std::string> history; // what both sides did before, for TRACE=1
unsigned long long intendedResolves, intendedBlits, intendedDepth; static unsigned long long intendedViews;
// The views for blits that average linear light have other formats than upstream's (see up.cpp, which also
// says which blits they may be used for). They are created before the blit is recorded.
static bool isIntendedView(const std::string& x, const std::string& y) {
  if (x.rfind("view ", 0) || y.rfind("view ", 0)) return false;
  auto format = [](const std::string& s, size_t& at, size_t& n) { at = s.find(" format ") + 8; n = s.find(' ', at) - at; return atoi(s.c_str() + at); }; size_t a, n, b, m; int f = format(x, a, n), g = format(y, b, m);
  bool blit = x.find(" usage 1 ") != std::string::npos || x.find(" usage 2 ") != std::string::npos; // TRANSFER_SRC, TRANSFER_DST
  return blit && ((f == 44 && g == 50) || (f == 37 && g == 43)) && x.substr(0, a) == y.substr(0, b) && x.substr(a + n) == y.substr(b + m); }
static bool compare(const char* what) {
  std::istringstream a(upstream().log), b(port().log); std::string x, y; bool ok = true;
  for (;;) { bool m = bool(std::getline(a, x)), n = bool(std::getline(b, y)); if (!m && !n) break; checks++;
    std::string w = x.substr(0, x.find(' ', x[0] == ' ' ? 2 : 0)); seen[w]++;
    for (const char* k : { "create ", "lock ", "unlock ", "update surface ", "update texture ", "read back ", "stretch ", "fill " }) if (!x.rfind(k, 0)) { size_t e = x.find(' ', strlen(k)); results[x.substr(0, e)]++; }
    if (getenv("TRACE") && !bad) { if (m != n || x != y) for (auto& h : history) printf("    %s\n", h.c_str()); history.push_back(x); if (history.size() > 60) history.erase(history.begin()); }
    if (m && n && x != y && isIntendedView(x, y)) intendedViews++;
    else if (m != n || x != y) { ok = false; if (bad++ < 10) printf("%s\n  upstream: %s\n  port:     %s\n", what, m ? x.c_str() : "-", n ? y.c_str() : "-"); } x.clear(); y.clear(); }
  upstream().log.clear(); port().log.clear(); return ok; }

#define CC(a, b, c, d) uint32_t(a | b << 8 | c << 16 | d << 24)
static const uint32_t formats[] = { 0, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 40, 41, 50, 51, 52, 60, 61, 62, 63, 64, 65, 67, 70, 71, 73, 75, 77, 79, 80, 81, 82, 83, 84, 85, 100, 101, 102, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 199,
  CC('D','X','T','1'), CC('D','X','T','2'), CC('D','X','T','3'), CC('D','X','T','4'), CC('D','X','T','5'), CC('A','T','I','1'), CC('A','T','I','2'), CC('I','N','T','Z'), CC('D','F','1','6'), CC('D','F','2','4'), CC('N','U','L','L'), CC('U','Y','V','Y'), CC('Y','U','Y','2'), CC('R','G','B','G'), CC('G','R','G','B'), CC('N','V','1','2'), CC('Y','V','1','2'), CC('R','E','S','Z'), CC('N','V','D','B'), CC('R','A','W','Z'), CC('M','E','T','1') };
static const uint32_t game[] = { 21, 22, 28, 75, 114, CC('D','X','T','1'), CC('D','X','T','3'), CC('D','X','T','5') };
static bool compressed(uint32_t f) { return f == CC('D','X','T','1') || f == CC('D','X','T','2') || f == CC('D','X','T','3') || f == CC('D','X','T','4') || f == CC('D','X','T','5') || f == CC('A','T','I','1') || f == CC('A','T','I','2'); }

int main(int argc, char** argv) {
  for (int t : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) { _CrtSetReportMode(t, _CRTDBG_MODE_FILE); _CrtSetReportFile(t, _CRTDBG_FILE_STDERR); }
  SetUnhandledExceptionFilter(crashed);
  int sessions = argc > 1 ? atoi(argv[1]) : 20000; std::mt19937_64 g(argc > 2 ? atoi(argv[2]) : 1); auto r = [&](uint32_t n) { return uint32_t(g() % n); };
  Side* sides[] = { &upstream(), &port() };
  const uint32_t pools[] = { 0, 1, 2, 3, 6 };
  const DWORD usages[] = { 0, D3DUSAGE_RENDERTARGET, D3DUSAGE_DEPTHSTENCIL, D3DUSAGE_DYNAMIC, D3DUSAGE_AUTOGENMIPMAP, D3DUSAGE_WRITEONLY, D3DUSAGE_SOFTWAREPROCESSING };
  auto options = [&](bool plain) { Opts o = { r(4) == 0, r(2) == 0, r(2) == 0, !plain && r(8) == 0, r(2) == 0, !plain && r(16) == 0, r(2) == 0, r(2) == 0, r(2) == 0, r(2) == 0, r(2) == 0, r(2) == 0, r(2) == 0, r(2) ? 15u : 5u, r(2) ? 15u : 7u, plain ? 0 : r(4) ? 0 : 1u << r(32), plain ? 0 : r(4) ? 0 : 1u << r(32) }; return o; };

  // Every combination of kind, format, pool and usage, with a random size
  for (int round = 0; round < 2; round++) for (int kind = 0; kind < KindCount; kind++) for (uint32_t f : formats) {
    Opts o = options(round == 0); for (Side* s : sides) s->begin(o);
    for (uint32_t pool : pools) for (uint32_t u = 0; u < 64; u++) {
      uint32_t size[] = { 0, 1, 3, 4, 5, 8, 12, 16, 17 }; TDesc t = { kind, size[r(9)], size[r(9)], size[r(9)], r(8), 0, f, pool, r(4) ? 0 : r(18), r(4) ? 0 : r(6), r(4) == 0, r(4) == 0, false };
      if (r(4)) t.w = t.h = t.d = 16; if (r(40) == 0) t.w = r(2) ? 16385 : 8193;
      for (int k = 0; k < 6; k++) if (u >> k & 1) t.usage |= usages[k + 1];
      if (kind >= RenderTarget && t.ex && r(2)) t.usage = r(2) ? 0x800 : 0x3000;
      if (t.w > 100 && t.pool) t.h = t.d = 1;
      for (Side* s : sides) { s->create(t); if (s->count() && s->alive(int(s->count()) - 1)) { s->state(int(s->count()) - 1); if (kind != TexVolume) s->views(int(s->count()) - 1, 0, 0); s->destroy(int(s->count()) - 1); } }
      compare("creation"); if (u % 16 == 15) { for (Side* s : sides) s->sync(); compare("creation"); } }
    for (Side* s : sides) s->end(); compare("end of creation"); }
  printf("creation: %llu checks, %llu mismatches\n", checks, bad);

  // Every multisampled render target to every other one, whole, in part and scaled
  const uint32_t targets[] = { 21, 22, 23, 24, 31, 32, 33, 35, 36, 113 };
  for (uint32_t samples : { 2, 4, 8 }) for (uint32_t from : targets) for (uint32_t to : targets) {
    Opts o = options(true); o.color = 15; TDesc s = { RenderTarget, 64, 32, 1, 1, 0, from, 0, samples, 0 }, t = { RenderTarget, 64, 32, 1, 1, 0, to, 0, 0, 0 };
    for (Side* x : sides) { x->begin(o); if (x->create(s) >= 0 && x->create(t) >= 0) { RECT a = { 8, 4, 40, 20 }, b = { 16, 12, 48, 28 }, c = { 0, 0, 16, 8 };
      for (int filter : { 0, 1, 2 }) { x->stretch(0, 0, 0, nullptr, 1, 0, 0, nullptr, filter); x->stretch(0, 0, 0, &a, 1, 0, 0, &b, filter); x->stretch(0, 0, 0, &a, 1, 0, 0, &c, filter); } } x->end(); }
    compare("resolve"); }
  // Depth buffers (D16, D24X8, D24S8), which only resolve as a whole and outside of a scene
  for (uint32_t samples : { 2, 4, 8 }) for (uint32_t format : { 80, 77, 75 }) {
    Opts o = options(true); o.color = 15; TDesc s = { DepthStencil, 64, 32, 1, 1, 0, format, 0, samples, 0 }, t = { DepthStencil, 64, 32, 1, 1, 0, format, 0, 0, 0 };
    for (Side* x : sides) { x->begin(o); if (x->create(s) >= 0 && x->create(t) >= 0) for (int filter : { 0, 1, 2 }) x->stretch(0, 0, 0, nullptr, 1, 0, 0, nullptr, filter); x->end(); }
    compare("depth resolve"); }

  const DWORD flags[] = { D3DLOCK_DISCARD, D3DLOCK_NOOVERWRITE, D3DLOCK_READONLY, D3DLOCK_DONOTWAIT, D3DLOCK_NO_DIRTY_UPDATE, D3DLOCK_NOSYSLOCK };
  for (int n = 0; n < sessions && bad < 20; n++) {
    Opts o = options(r(4) != 0); for (Side* s : sides) s->begin(o);
    bool large = r(100) == 0; uint32_t common = game[r(8)]; // so that copies find a partner
    std::vector<TDesc> d; std::vector<bool> alive;
    auto levels = [&](int i) { auto& t = d[i]; if (t.kind >= RenderTarget) return 1u; uint32_t m = std::max({ t.w, t.h, t.kind == TexVolume ? t.d : 1u }), c = 0; while (m) { c++; m >>= 1; } if (t.usage & D3DUSAGE_AUTOGENMIPMAP) return 1u; return t.levels && t.levels < c ? t.levels : c; };
    auto extent = [&](int i, int l) { auto& t = d[i]; return D3DBOX{ 0, 0, std::max(1u, t.w >> l), std::max(1u, t.h >> l), 0, std::max(1u, (t.kind == TexVolume ? t.d : 1u) >> l) }; };
    auto inside = [&](const D3DBOX& e, bool blocks) { D3DBOX b; auto one = [&](UINT m, UINT& lo, UINT& hi, bool k) { lo = r(m); hi = lo + 1 + r(m - lo); if (k) { lo &= ~3u; hi = (hi + 3) & ~3u; if (hi > m) hi = m; } }; one(e.Right, b.Left, b.Right, blocks); one(e.Bottom, b.Top, b.Bottom, blocks); one(e.Back, b.Front, b.Back, false); return b; };
    // For sizes that are no powers of two, upstream records copies of 0 texels: an offset near the end of the
    // first level is behind the end of a small one
    auto start = [&](int i, D3DBOX& b) { auto p = [](uint32_t v) { return !(v & (v - 1)); }; auto& t = d[i]; if (levels(i) == 1 || (p(t.w) && p(t.h) && (t.kind != TexVolume || p(t.d)))) return; b.Left = b.Top = b.Front = 0; };
    for (int k = 0; k < 150; k++) {
      auto pick = [&] { return d.empty() ? -1 : int(r(uint32_t(d.size()))); };
      // Mostly pairs that fit together
      auto pair = [&](int& i, bool upload, bool textures) { int e = pick(); for (int q = 0; q < 60 && r(20); q++) { i = pick(); e = pick(); if (i == e || !alive[i] || !alive[e] || d[i].format != d[e].format || d[i].pool != (upload ? 2u : 0u) || d[e].pool != 0) continue; if (textures ? d[i].kind != d[e].kind || d[i].kind >= RenderTarget : d[i].kind == TexVolume || d[e].kind == TexVolume) continue; if (r(3) && (d[i].w != d[e].w || d[i].h != d[e].h)) continue; return e; } return e; };
      uint32_t op = r(100); int i = pick(); if (i < 0 || !alive[i]) op = 0; int f = 0, l = 0; if (i >= 0) { f = d[i].kind == TexCube ? r(6) : 0; l = r(levels(i) + (r(20) == 0)); }
      if (op < 8) { if (d.size() >= 14) continue;
        bool block = compressed(common); uint32_t dim = large ? 512 : 64; auto len = [&] { uint32_t v = r(3) ? 1u << r(large ? 10 : 7) : 1 + r(dim); return block ? (v + 3) & ~3u : v; };
        TDesc t = { int(r(KindCount)), len(), len(), len() % 33, r(3) ? 0 : 1 + r(4), 0, r(6) ? common : formats[r(uint32_t(std::size(formats)))], r(4) ? r(2) ? 0u : 2u : pools[r(5)], 0, 0, r(3) == 0, r(4) == 0, false };
        if (t.kind == Plain && r(2)) t.kind = Tex2D; if (!t.d) t.d = 4; if (t.kind == TexVolume) t.w = std::min(t.w, 64u), t.h = std::min(t.h, 64u);
        if (!d.empty() && r(2)) { auto& e = d[r(uint32_t(d.size()))]; t.w = e.w; t.h = e.h; t.d = e.d; if (r(3) == 0 && e.levels != 1) { t.w *= 2; t.h *= 2; } }
        if (t.kind == TexCube) t.h = t.w; if (t.format == CC('N','U','L','L') && (t.pool == 1 || t.pool == 6)) t.pool = 0; // uploads crash
        if (t.kind == TexVolume && (t.format == CC('N','V','1','2') || t.format == CC('Y','V','1','2'))) t.format = common; // read out of bounds
        if (t.kind < RenderTarget) { uint32_t u = r(8); if (u == 0) t.usage = D3DUSAGE_RENDERTARGET, t.pool = 0; if (u == 1 || u == 2) t.usage = D3DUSAGE_DYNAMIC; if (u == 3) t.usage |= D3DUSAGE_AUTOGENMIPMAP; if (t.format == 75 && u < 5) t.usage = D3DUSAGE_DEPTHSTENCIL, t.pool = 0; }
        if (t.kind == DepthStencil) { t.format = r(4) ? 75 : 70 + r(16); t.flag = r(6) == 0; } if (t.kind == RenderTarget || t.kind == DepthStencil) { t.pool = 0; t.samples = r(2) ? 0 : 1 + r(4); t.quality = r(3); }
        if (t.pool == 2 && o.extended && !t.ex && ((t.kind == Tex2D && t.levels == 1) || t.kind == Plain) && t.w % 4 == 0 && !block && r(3) == 0) t.imported = true;
        long a = sides[0]->create(t), b = sides[1]->create(t); if (a >= 0 && b >= 0) { d.push_back(t); alive.push_back(true); i = int(d.size()) - 1; } else i = -1; }
      else if (op < 34) { D3DBOX e = extent(i, l), b = inside(e, compressed(d[i].format) && r(4)); start(i, b); bool whole = r(2); DWORD z = r(3) ? 0 : flags[r(6)] | (r(2) ? flags[r(6)] : 0) | (r(4) ? 0 : flags[r(6)]);
        if (!whole && r(30) == 0) { b.Right += r(9); b.Bottom += r(9); } if (!whole && r(10) == 0) b.Back += r(3); if (!whole && r(60) == 0) b.Right = b.Left; bool via = r(2); uint32_t seed = uint32_t(g());
        for (Side* s : sides) s->lock(i, f, l, whole ? nullptr : &b, z, via, seed); }
      else if (op < 58) { bool via = r(2); for (Side* s : sides) s->unlock(i, f, l, via); if (r(2)) for (int q = 0; q < int(levels(i)); q++) for (Side* s : sides) s->unlock(i, f, q, via); }
      else if (op < 61) { D3DBOX b = inside(extent(i, 0), false); start(i, b); if (r(20) == 0) b.Right += 100; if (r(20) == 0) b.Left = UINT(-3); bool whole = r(4) == 0; for (Side* s : sides) s->dirty(i, f, whole ? nullptr : &b); }
      else if (op < 66) { int e = pair(i, true, false); f = d[i].kind == TexCube ? r(6) : 0; l = r(levels(i)); if (!alive[i] || !alive[e] || d[i].kind == TexVolume || d[e].kind == TexVolume) continue; int ef = d[e].kind == TexCube ? r(6) : 0, el = r(levels(e)); l = std::min<int>(l, levels(i) - 1);
        // Upstream copies outside of the memory, or with rows of the wrong size, if an area ends outside of a level
        bool block = compressed(d[i].format); D3DBOX a = extent(i, l), b = extent(e, el), c = inside(a, block); RECT q = { LONG(c.Left), LONG(c.Top), LONG(c.Right), LONG(c.Bottom) }; POINT p = { LONG(r(b.Right)), LONG(r(b.Bottom)) }; if (block) p.x &= ~3, p.y &= ~3; if (r(20) == 0) q.left -= 1 + r(3); if (r(20) == 0) p.x += 1;
        bool useQ = r(2), useP = r(2); if (!useQ) c = a; if (!useP) p = { 0, 0 }; if (d[i].format == CC('N','U','L','L')) { left++; continue; }
        LONG w = LONG(c.Right) - (useQ ? q.left : 0), h = LONG(c.Bottom - (useQ ? c.Top : 0)); auto ends = [&](LONG at, LONG n, LONG m) { return at >= 0 && at + n <= m && (!block || n % 4 == 0 || at + n == m); };
        if (!ends(p.x, w, LONG(b.Right)) || !ends(p.y, h, LONG(b.Bottom))) { left++; continue; }
        if (getenv("TRACE")) printf("surface %d.%d.%d (%u %ux%u pool %u) q %d %ld %ld %ld %ld -> %d.%d.%d (%u %ux%u pool %u) p %d %ld %ld\n", i, f, l, d[i].format, d[i].w, d[i].h, d[i].pool, useQ, q.left, q.top, q.right, q.bottom, e, ef, el, d[e].format, d[e].w, d[e].h, d[e].pool, useP, p.x, p.y);
        for (Side* s : sides) s->updateSurface(i, f, l, useQ ? &q : nullptr, e, ef, el, useP ? &p : nullptr); }
      else if (op < 72) { int e = pair(i, true, true); if (!alive[i] || !alive[e] || d[i].kind >= RenderTarget || d[e].kind >= RenderTarget) continue; if (d[i].format == CC('N','U','L','L')) { left++; continue; }
        // The same for a single level of another size
        if (levels(i) == 1 && levels(e) == 1 && (d[i].w > d[e].w || d[i].h > d[e].h || (d[i].kind == TexVolume ? d[i].d : 1) > (d[e].kind == TexVolume ? d[e].d : 1))) { left++; continue; }
        for (Side* s : sides) s->updateTexture(i, e); }
      else if (op < 75) { int e = pair(i, true, false); std::swap(i, e); f = d[i].kind == TexCube ? r(6) : 0; l = r(levels(i)); if (!alive[i] || !alive[e] || d[i].kind == TexVolume || d[e].kind == TexVolume || d[i].format == CC('N','U','L','L')) continue; int ef = d[e].kind == TexCube ? r(6) : 0, el = r(levels(e)); for (Side* s : sides) s->readBack(i, f, l, e, ef, el); }
      else if (op < 83) { int e = pair(i, false, false); f = d[i].kind == TexCube ? r(6) : 0; l = r(levels(i)); if (!alive[i] || !alive[e] || d[i].kind == TexVolume || d[e].kind == TexVolume) continue; int ef = d[e].kind == TexCube ? r(6) : 0, el = r(levels(e)); D3DBOX a = inside(extent(i, l), compressed(d[i].format)), b = inside(extent(e, el), compressed(d[e].format)); if (r(2)) b.Right = b.Left + a.Right - a.Left, b.Bottom = b.Top + a.Bottom - a.Top;
        RECT q = { LONG(a.Left), LONG(a.Top), LONG(a.Right), LONG(a.Bottom) }, p = { LONG(b.Left), LONG(b.Top), LONG(b.Right), LONG(b.Bottom) }; if (r(20) == 0) q.right = q.left; if (r(20) == 0) p.left -= 3; bool useQ = r(3) == 0, useP = r(3) == 0; int z = r(5) ? r(3) : 3; for (Side* s : sides) s->stretch(i, f, l, useQ ? &q : nullptr, e, ef, el, useP ? &p : nullptr, z); }
      else if (op < 86) { if (d[i].kind == TexVolume) continue; if (compressed(d[i].format) || d[i].format == CC('R','G','B','G') || d[i].format == CC('G','R','G','B')) { left++; continue; } D3DBOX a = inside(extent(i, l), false); RECT q = { LONG(a.Left), LONG(a.Top), LONG(a.Right), LONG(a.Bottom) }; bool useQ = r(2); uint32_t c = uint32_t(g()); for (Side* s : sides) s->fill(i, f, l, useQ ? &q : nullptr, c); }
      else if (op < 88) { int z = int(r(5)) - 1; for (Side* s : sides) s->mips(i, z); }
      else if (op < 89) { uint32_t z = r(6); for (Side* s : sides) s->lod(i, z); }
      else if (op < 91) { int z = r(2) ? -1 : l; for (Side* s : sides) s->preLoad(i, f, z); }
      else if (op < 93) { if (d[i].kind >= RenderTarget) continue; int slot = int(r(21)); int e = r(4) ? i : -1; for (Side* s : sides) s->bind(slot, e); }
      else if (op < 94) { bool rt = d[i].usage & D3DUSAGE_RENDERTARGET || d[i].kind == RenderTarget, ds = d[i].usage & D3DUSAGE_DEPTHSTENCIL || d[i].kind == DepthStencil; int slot = ds ? 4 : int(r(4)); int e = rt || ds ? i : -1; l = std::min<int>(l, levels(i) - 1); if (d[i].kind == TexVolume) continue; for (Side* s : sides) s->target(slot, e, f, l); }
      else if (op < 95) { uint32_t m = uint32_t(g()) & 0x1fffff; for (Side* s : sides) s->draw(m); }
      else if (op < 96) { int z = int(r(3)); l = std::min<int>(l, levels(i) - 1); for (Side* s : sides) { s->refs(i, f, l, z); s->views(i, f, l); } }
      else if (op < 97) { bool z = r(2); int y = r(3) ? 0 : 1 + int(r(2)); for (Side* s : sides) { s->setScene(z); s->setLost(y); } }
      else if (op < 98) { bool w = r(2); for (Side* s : sides) s->use(i, w); }
      else if (op < 99) { uint32_t z = 1 + r(5000), u = r(2) ? D3DUSAGE_DYNAMIC : 0, p = pools[r(5)]; bool x = r(2); for (int q = r(200) ? 1 : 520; q; q--) for (Side* s : sides) s->buffer(x, z, u, 101, p); } // so many that the initializer submits
      else { alive[i] = false; for (Side* s : sides) { s->sync(); s->destroy(i); } }
      if (i >= 0 && alive[i]) for (Side* s : sides) s->state(i);
      if (r(30) == 0) for (Side* s : sides) s->complete();
      // At least so often that no chunk is full: commands have other sizes in the port
      if (r(3) == 0 || k % 20 == 19) for (Side* s : sides) s->sync();
      if (!compare(("operation " + std::to_string(op)).c_str()) && bad > 10) break;
    }
    for (Side* s : sides) s->end();
    compare("end");
  }
  for (auto& s : seen) printf("  %s: %llu\n", s.first.c_str(), s.second); for (auto& s : results) printf("  %s: %llu\n", s.first.c_str(), s.second);
  printf("intended differences: %llu resolves and %llu blits average linear light, with %llu views; %llu depth resolves take one sample\n", intendedResolves, intendedBlits, intendedViews, intendedDepth);
  // Two views for each of these blits, no more and no less
  if (intendedViews != 2 * intendedBlits) { printf("  sRGB views that belong to no such blit\n"); bad++; }
  printf("left out: %llu\n%llu checks, %llu mismatches\n", left, checks, bad); return bad != 0;
}
