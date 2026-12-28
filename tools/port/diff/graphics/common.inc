// What both halves see: the random numbers, the trace and the modules.
#include "../pipelayout/common.inc"
using Module = std::vector<uint32_t>;
struct Counts { uint64_t pipelines = 0, handles = 0, linked = 0, full = 0, null = 0, errors = 0, other = 0; };
