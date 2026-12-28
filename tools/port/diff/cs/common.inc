// Shared by both halves. Every observable result goes to a trace; the traces have to be equal.
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <utility>
#include <vector>
using Trace = std::vector<uint64_t>;
struct Result {
  Trace chunk;    // commands in chunks on one thread, structure sizes that are multiples of 8
  Trace odd;      // the same with structures of 20 bytes, where upstream misaligns commands
  Trace oddFits;  // the number of chunks it took, which may differ
  Trace turns;    // several threads that take turns: exact order of execution
  Trace race;     // several threads at once: what does not depend on timing
  Trace fail;     // the first command of a chunk throws
  Trace stop;     // the thread stops with pending chunks
  Trace late;     // a later command of a chunk throws: upstream destroys the earlier ones twice
  size_t leaked = 0;  // cases that left memory behind
  double seconds = 0.0;
};
struct Rng { uint64_t s; uint32_t operator()(){ s^=s<<13; s^=s>>7; s^=s<<17; return uint32_t(s>>16);} uint32_t operator()(uint32_t n){return (*this)()%n;} };
int64_t liveAllocations();
