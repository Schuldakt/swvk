#include <cstdint>
struct In { int mode; uint64_t sizes[16]; uint64_t al[4]; uint32_t n; uint32_t types[16]; uint32_t offs[16]; uint32_t setSize; const char* src; };
struct Out { uint64_t setAlign, maxSize; uint32_t info[11]; char nulls[11][256]; uint32_t nEntries; uint64_t ranges[64]; };
