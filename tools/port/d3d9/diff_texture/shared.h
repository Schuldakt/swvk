// What both sides of the texture comparison implement. Everything they do is written to a log, which
// has to be the same.
#pragma once
#include <windows.h>
#include <d3d9.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

struct Opts {
  bool explicitFlush, extended, multithreaded, disableA8, cubeDepth, trackMemory;
  bool d24s8, d16s8, df, x4r4g4b4, d16lockable, d32flockable, d24fs8;
  uint32_t color, depth;        // sample counts
  uint32_t noOptimal, noFormat; // which formats the driver supports only in part, or not at all
};

enum Kind { Tex2D, TexCube, TexVolume, RenderTarget, DepthStencil, Plain, KindCount };
struct TDesc { int kind; uint32_t w, h, d, levels, usage, format, pool, samples, quality; bool flag; bool ex; bool imported; };
struct Limits { bool ok; uint32_t w, h, d, levels, layers, samples; };
inline Limits limits(const Opts& o, uint32_t format, uint32_t type, uint32_t tiling, uint32_t usage, uint32_t flags) {
  uint32_t h = (format * 2654435761u) >> 27;
  if ((o.noFormat >> h & 1) || (tiling == 0 && (o.noOptimal >> h & 1)) || (tiling == 1 && (usage & 0x20))) return {};
  // Not every compressed format can be a render target
  if ((usage & 0x10) && format >= 131 && format <= 146) return {};
  return { true, 16384, 16384, type == 2 ? 2048u : 1u, 15, 2048, tiling ? 1u : (usage & 0x20) ? o.depth : o.color };
}

struct Side {
  std::string log;
  std::vector<void*> memory;                        // freed at the end of a session
  std::vector<std::pair<int, uint64_t>> signals;    // of submissions that the GPU has not finished
  std::map<const void*, int> ids;                   // of images, buffers and views
  Opts opts;

  template <typename... A> void add(const char* f, A... a) { char b[512]; snprintf(b, sizeof b, f, a...); log += b; log += '\n'; }
  void* zeroed(size_t n) { memory.push_back(calloc(1, n)); return memory.back(); }
  int id(const void* p) { return p ? ids.try_emplace(p, int(ids.size()) + 1).first->second : 0; }
  static uint64_t hash(const void* p, uint64_t size) {
    uint64_t h = 1469598103934665603ull;
    for (uint64_t i = 0, step = size > 65536 ? 61 : 1; i < size; i += step) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull;
    return h; }
  // The GPU writes something that depends on the image and the part of it
  static void paint(void* p, uint64_t size, uint32_t seed) { auto* b = static_cast<uint8_t*>(p); for (uint64_t i = 0; i < size; i++) b[i] = uint8_t((seed = seed * 1664525u + 1013904223u) >> 24); }

  virtual void begin(const Opts&) = 0;
  virtual void end() = 0;
  virtual long create(const TDesc&) = 0;            // adds an object if it succeeds
  virtual void buffer(bool index, uint32_t size, uint32_t usage, uint32_t format, uint32_t pool) = 0;
  virtual size_t count() = 0;
  virtual bool alive(int) = 0;
  virtual void destroy(int) = 0;
  virtual void lock(int, int face, int level, const D3DBOX*, DWORD flags, bool viaTexture, uint32_t seed) = 0;
  virtual void unlock(int, int face, int level, bool viaTexture) = 0;
  virtual void dirty(int, int face, const D3DBOX*) = 0;
  virtual void updateSurface(int s, int sf, int sl, const RECT*, int d, int df, int dl, const POINT*) = 0;
  virtual void updateTexture(int s, int d) = 0;
  virtual void readBack(int s, int sf, int sl, int d, int df, int dl) = 0;
  virtual void stretch(int s, int sf, int sl, const RECT*, int d, int df, int dl, const RECT*, int filter) = 0;
  virtual void fill(int, int face, int level, const RECT*, uint32_t color) = 0;
  virtual void mips(int, int filter) = 0;           // -1 generates, otherwise sets the filter
  virtual void lod(int, uint32_t) = 0;
  virtual void preLoad(int, int face, int level) = 0; // -1 is the whole texture
  virtual void bind(int slot, int) = 0;             // -1 unbinds
  virtual void target(int slot, int, int face, int level) = 0; // slot 4 is the depth buffer
  virtual void draw(uint32_t mask) = 0;             // uploads and mip maps before a draw
  virtual void refs(int, int face, int level, int op) = 0;
  virtual void views(int, int face, int level) = 0;
  virtual void setScene(bool) = 0;
  virtual void setLost(int) = 0;
  virtual void use(int, bool write) = 0;            // the GPU uses the mapping buffer
  virtual void sync() = 0;
  virtual void complete() = 0;                      // the GPU finishes all submissions
  virtual void state(int) = 0;
};
Side& upstream();
Side& port();
/// How often the port averages linear light where upstream averages stored values
extern unsigned long long intendedResolves, intendedBlits, intendedDepth;
