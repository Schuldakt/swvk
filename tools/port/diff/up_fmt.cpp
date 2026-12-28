#include <cstdint>
#include "dxvk/dxvk_format.h"
using namespace dxvk;
extern "C" {
// Flattens one format info into numbers; returns 0 if the format is unknown
int up_fmt(int32_t format, uint64_t* out) {
  const DxvkFormatInfo* i = lookupFormatInfo(VkFormat(format));
  if (!i) return 0;
  out[0] = i->elementSize; out[1] = i->componentMask; out[2] = i->aspectMask; out[3] = i->flags.raw();
  out[4] = i->blockSize.width; out[5] = i->blockSize.height; out[6] = i->blockSize.depth;
  for (int p = 0; p < 3; p++) { out[7 + 3*p] = i->planes[p].elementSize; out[8 + 3*p] = i->planes[p].blockSize.width; out[9 + 3*p] = i->planes[p].blockSize.height; }
  out[16] = uint64_t(getDefaultResolveMode(i)); out[17] = uint64_t(getLinearFormat(VkFormat(format)));
  return 1;
}
}
