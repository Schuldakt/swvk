#include <cstdint>
#include <cstring>
#include "dxvk/dxvk_format.h"
#include "dxvk/dxvk_util.h"
using namespace dxvk;
#define NS dxvk::util
#define FMTINFO lookupFormatInfo
#include "util_cases.inc"
extern "C" {
void up_case(int fn, const uint32_t* in, uint32_t* out) { run_case(fn, in, out); }
void up_pack1(void* dst, const void* src, const uint32_t* bc, uint64_t blockSize, uint64_t ppr, uint64_t ppl) {
  util::packImageData(dst, src, VkExtent3D{bc[0], bc[1], bc[2]}, blockSize, ppr, ppl);
}
void up_pack2(void* dst, const void* src, uint64_t srp, uint64_t ssp, uint64_t drp, uint64_t dsp, int type, const uint32_t* e, uint32_t layers, int format, uint32_t aspects) {
  util::packImageData(dst, src, srp, ssp, drp, dsp, VkImageType(type), VkExtent3D{e[0], e[1], e[2]}, layers, lookupFormatInfo(VkFormat(format)), aspects);
}
}
