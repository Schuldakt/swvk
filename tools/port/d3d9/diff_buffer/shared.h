// What both sides of the buffer comparison implement. Everything they do is written to a log, which
// has to be the same.
#pragma once
#include <windows.h>
#include <d3d9.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

struct Opts { bool direct, discard, drawUpload, cached, ignoreRange, explicitFlush; };
struct BDesc { bool index; uint32_t size, usage, format, pool, fvf; bool ext; };

struct Side {
  std::string log;
  std::vector<void*> memory;                        // freed at the end of a session
  std::vector<std::pair<int, uint64_t>> signals;    // of submissions that the GPU has not finished
  int allocations = 0;

  template <typename... A> void add(const char* f, A... a) { char b[256]; snprintf(b, sizeof b, f, a...); log += b; log += '\n'; }
  void* zeroed(size_t n) { memory.push_back(calloc(1, n)); return memory.back(); }
  void copy(uint64_t dst, uint64_t size, const void* src) {
    uint64_t h = 1469598103934665603ull;
    // All of it, or a sample if it is large
    for (uint64_t i = 0, step = size > 65536 ? 997 : 1; i < size; i += step) h = (h ^ static_cast<const uint8_t*>(src)[i]) * 1099511628211ull;
    add("copy %llu +%llu %llx", (unsigned long long)dst, (unsigned long long)size, (unsigned long long)h);
  }

  virtual void begin(const Opts&) = 0;
  virtual void end() = 0;
  virtual int create(const BDesc&) = 0;
  virtual void destroy(int buffer) = 0;
  virtual void bind(int slot, int buffer) = 0;      // -1 unbinds
  virtual void lock(int buffer, UINT offset, UINT size, DWORD flags, bool noOutput, uint32_t seed) = 0;
  virtual void unlock(int buffer) = 0;
  virtual void preLoad(int buffer) = 0;
  virtual void sync() = 0;
  virtual void complete() = 0;                      // the GPU finishes all submissions
  virtual void setLost(int state) = 0;
  virtual void setReadback(int buffer) = 0;
  virtual void use(int buffer, bool write, bool on) = 0;
  virtual void state(int buffer) = 0;
  virtual long validate(const BDesc&) = 0;
};
Side& upstream();
Side& port();

// Writes to the locked part, as far as it exists
inline void fill(void* p, UINT offset, UINT size, UINT total, uint32_t seed) {
  if (offset >= total) return;
  UINT n = size && size < total - offset ? size : total - offset;
  for (UINT i = 0, step = n > 65536 ? 997 : 1; i < n; i += step) static_cast<uint8_t*>(p)[i] = uint8_t((seed = seed * 1664525u + 1013904223u) >> 24);
}
