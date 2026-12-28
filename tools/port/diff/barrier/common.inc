#pragma once
// What both halves see: the random numbers and the trace.
#include "../pipelayout/common.inc"
#include <array>
#include <cstdlib>
#include <cstring>
struct Counts { uint64_t inserts = 0, finds = 0, hits = 0, clears = 0, batches = 0, memory = 0, images = 0, nodes = 0; };
