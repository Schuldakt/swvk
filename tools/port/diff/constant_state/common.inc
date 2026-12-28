// Every operation reads kIn random words and writes kOut words. Both halves run the same batches.
#include <cstdint>
#include <cstddef>
#include <cstring>
constexpr size_t kIn = 24, kOut = 24;
constexpr uint32_t kUnused = 0xCDCDCDCDu; // output words that an operation does not write, not counted
using Batch = void (*)(const uint32_t* in, uint32_t* out, size_t count);
struct Op { const char* name; Batch run; };
struct Api {
  const Op* ops; size_t opCount;
  void (*blend)(uint32_t first, uint32_t* out, size_t count);     // normalizes the blend modes with these bits
  void (*stencil)(uint32_t first, uint32_t* out, size_t count);   // bits 0-15 ops, 16-23 write mask, 24-26 depth op
  void (*input)(uint32_t first, uint32_t* out, size_t count);     // reads 32 bits as attribute and as binding
  void (*words)(uint32_t* out);                                   // reads all 2^16 values of the 16-bit states
  size_t sizes[12];
};
