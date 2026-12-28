// What both halves see: the cases, and what one results in.
#pragma once
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
struct Rng {
  uint64_t s;
  uint64_t next() { uint64_t z = (s += 0x9e3779b97f4a7c15ull); z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull; z = (z ^ (z >> 27)) * 0x94d049bb133111ebull; return z ^ (z >> 31); }
  uint32_t operator()(uint32_t n) { return uint32_t(next() % n); }
};
constexpr uint32_t kCounters = 25u, kHeaps = 3u, kTypes = 4u;
struct Chunk { uint64_t capacity, used; uint32_t pageMaskOffset; uint16_t pageCount; bool mapped, active; };
struct Type { uint32_t flags, heap, first, count; };
struct View { uint32_t format, samples, space, width, height; };
struct Rect { int32_t x, y; uint32_t w, h; };
struct Frame {
  int64_t ticks;                            // of the performance counter, before the frame
  std::array<uint64_t, kCounters> counters;
  std::array<std::array<uint64_t, 3>, kHeaps> heaps; // allocated, used, budget
  std::array<Type, kTypes> types; std::vector<Chunk> chunks; std::vector<uint32_t> masks; uint32_t requests, misses; uint64_t cacheSize;
  uint64_t frameId, presentTime;            // feedback of the presenter
  uint32_t gamma, cursor;                   // what to set before the frame: 0 nothing, 1 remove, 2 set
  std::vector<uint16_t> gammaData; uint32_t cursorW, cursorH, cursorFormat; std::vector<uint8_t> cursorData;
  bool setPos; Rect pos; bool hud, sameImage; View src, dst; Rect srcRect, dstRect; std::array<uint32_t, 4> clear;
};
struct Case {
  std::string env, config, deviceName, driverName, driverInfo, api; uint32_t driverVersion; float timestampPeriod; std::array<uint32_t, kHeaps> heapFlags;
  bool capture, unified, changedText; std::vector<Frame> frames;
};
struct Text { std::string text; uint32_t size, color; int32_t x, y; bool operator==(const Text&) const = default; };
struct Result {
  // One list per command buffer and per kind of object, so that only an order that matters is compared
  std::map<std::string, std::vector<uint64_t>> streams;
  std::vector<std::vector<Text>> texts;     // Text of each frame
  std::set<uint64_t> tracked;               // Objects that the command list keeps alive
};
void fakeTime(int64_t ticks);
