// What both halves see: the random numbers and what a case results in.
#include <cstdint>
#include <string>
#include <vector>
struct Rng {
  uint64_t s;
  uint64_t next() { uint64_t z = (s += 0x9e3779b97f4a7c15ull); z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull; z = (z ^ (z >> 27)) * 0x94d049bb133111ebull; return z ^ (z >> 31); }
  uint32_t operator()(uint32_t n) { return uint32_t(next() % n); }
};
struct Result {
  std::vector<uint32_t> code;   // the module
  std::vector<uint32_t> values; // what the functions without IR return
  std::string           text;   // what printShader writes to the log
};
// Formats to try: the core ones, and those of the extensions that the table knows
constexpr uint32_t kCoreFormats = 185u;
constexpr uint32_t kViewTypes = 7u, kSampleCounts = 5u, kAspects = 3u;
constexpr uint32_t kSweep = (kCoreFormats - 1u) * kViewTypes * kSampleCounts * kAspects;
// Counts how often each step of the random programs ran
constexpr uint32_t kSteps = 24u;
