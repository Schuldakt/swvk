// What both halves see: the cases, and what one results in.
#pragma once
#include <array>
#include <cstdint>
#include <vector>
struct Rng {
  uint64_t s;
  uint64_t next() { uint64_t z = (s += 0x9e3779b97f4a7c15ull); z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull; z = (z ^ (z >> 27)) * 0x94d049bb133111ebull; return z ^ (z >> 31); }
  uint32_t operator()(uint32_t n) { return uint32_t(next() % n); }
};
enum Kind : uint32_t { Clear, Blit, MipGen, MipGenSupport, MipGenViews, ImageCopy, InputCopy, BufferToImage, ImageToBuffer, CopyFormats, Resolve, ResolveViews, KindCount };
struct Case { uint32_t kind = 0u; std::array<uint32_t, 16> p = {}; };
struct Result {
  std::vector<std::vector<uint32_t>> modules; // SPIR-V, in the order in which it reaches the device
  std::vector<uint32_t> trace;                // every value that reaches the device, and every result
  void put(uint64_t v) { trace.push_back(uint32_t(v)); trace.push_back(uint32_t(v >> 32)); }
};
// The device's answers for MipGenSupport
struct Caps { bool prefer, float16, control; uint64_t features; uint32_t lds; };
extern Caps g_caps;
extern Result* g_result;
