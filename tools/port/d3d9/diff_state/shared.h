// What both sides of the state comparison implement. The driver calls the COM interface of both devices,
// and compares results, a log of what reaches the backend, and the complete state.
#pragma once
#include <windows.h>
#include <d3d9.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

extern uint32_t forcedAnisotropy; extern float anisotropyBias; extern unsigned long long forcedSamplers, singleSamplers, biasedSamplers; // only diff_draw, see up_context.inl
extern unsigned long long volumeSamplers;
struct Opts { uint32_t vendor; bool dma, explicitFlush, biasControl, biasExact, biasFloat, biasUnorm, flushNan, samplerSpec, fp16, sampleShading; uint32_t shaderModel; bool reset; uint32_t alignment; bool ex; uint32_t draws; /* only diff_draw: random bits for its options */ };
struct TexDesc { int kind; /* 0 2D, 1 volume, 2 cube */ uint32_t width, height, depth, levels, usage, format, pool, samples, quality; bool shadow, d32f, fetch4, upload, mipGen; };
struct BDesc { bool index; uint32_t size, usage, format, pool; };

// A part of the state. Refers to live memory, or to a copy in the snapshot.
struct Section { const char* name; const void* data; size_t size; };
struct Snapshot {
  std::vector<Section> parts; std::deque<std::vector<uint32_t>> copies;
  void raw(const char* n, const void* p, size_t size) { parts.push_back({ n, p, size }); }
  void copy(const char* n, std::vector<uint32_t> v) { copies.push_back(std::move(v)); parts.push_back({ n, copies.back().data(), copies.back().size() * 4 }); }
  void clear() { parts.clear(); copies.clear(); }
};

// diff_draw/ builds these files with DIFF_DRAW, for real draws instead of the parts of them that are state.
struct Draw { enum Kind { Plain, Indexed, Up, IndexedUp, Clear, Process } kind; D3DPRIMITIVETYPE type; INT base; UINT first, vertices, start, count, stride; D3DFORMAT format; std::vector<uint32_t> data, indices; std::vector<D3DRECT> rects; DWORD flags, color, stencil; float z; };

struct Side {
  std::string log;
  std::vector<void*> memory;                        // freed at the end of a session
  std::vector<std::pair<int, uint64_t>> signals;    // of submissions that the GPU has not finished
  std::unordered_map<const void*, uint32_t> ids;    // of every object, in the order of their creation
  std::map<const void*, uint32_t> buffers;          // of the backend
  int allocations = 0; uint32_t names = 0;
  int queryStatus = 0; uint64_t queryValues[2] = {};
  int submits = 0;

  template <typename... A> void add(const char* f, A... a) { char b[512]; snprintf(b, sizeof b, f, a...); log += b; log += '\n'; }
  void* zeroed(size_t n) { memory.push_back(_aligned_malloc(n, 64)); memset(memory.back(), 0, n); return memory.back(); }
  void freeAll() { for (void* m : memory) _aligned_free(m); memory.clear(); ids.clear(); buffers.clear(); signals.clear(); allocations = submits = 0; names = 0; log.clear(); }
  uint32_t name(const void* p) { return ids[p] = ++names; } // the address may have belonged to another object
  uint32_t id(const void* p) { if (!p) return 0; auto i = ids.find(p); return i == ids.end() ? 0xFFFFFFFFu : i->second; }
  uint32_t bufferId(const void* p) { if (!p) return 0; auto i = buffers.find(p); return i == buffers.end() ? 0xFFFFFFFFu : i->second; }
  static uint64_t hash(const void* p, size_t n) { uint64_t h = 1469598103934665603ull; for (size_t i = 0; i < n; i++) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull; return h; }

  virtual void begin(const Opts&) = 0;
  virtual void end() = 0;
  virtual IDirect3DDevice9Ex* api() = 0;
  virtual IDirect3DBaseTexture9* texture(const TexDesc&) = 0;
  virtual IDirect3DSurface9* surface(const TexDesc&, bool foreign) = 0;
  virtual IDirect3DVertexBuffer9* vertexBuffer(const BDesc&) = 0;
  virtual IDirect3DIndexBuffer9* indexBuffer(const BDesc&) = 0;
  virtual void afterCall() { }                       // of the interface, only for upstream
  virtual void sync() = 0;                           // runs what was recorded
  virtual void complete() = 0;                       // the GPU finishes all submissions
  virtual void setLost(int state) = 0;
  virtual void draw(bool points) = 0;                // the parts of PrepareDraw that are state
  virtual void contents() = 0;                       // runs what was recorded and logs the constants
  virtual void clean(uint32_t flags) = 0;            // clears dirty flags, as a draw does. The upper bits are the textures of the fixed function.
  virtual void snapshot(Snapshot&) = 0;
  virtual void block(IDirect3DStateBlock9*, Snapshot&) = 0;
  virtual void defaults(bool autoDepth, Snapshot&) = 0;
  virtual long textureState(IDirect3DBaseTexture9*) = 0;
  virtual long references(IUnknown*, int kind) = 0;  // private count
#ifdef DIFF_DRAW
  virtual const char* excluded(const Draw&) = 0;     // why upstream is wrong for this draw in the current state, or null
#endif
};
Side& upstream();
Side& port();
