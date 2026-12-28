// Same random inputs to both; every observable result goes to the trace.
#include <cstdint>
#include <vector>
using Trace = std::vector<uint64_t>;
struct Rng { uint64_t s; uint32_t operator()(){ s^=s<<13; s^=s>>7; s^=s<<17; return uint32_t(s>>16);} uint32_t operator()(uint32_t n){return (*this)()%n;} };
