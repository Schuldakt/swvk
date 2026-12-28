#include <core/config>
#include <cstdio>
#include <swtor-vk/format.hxx>
extern "C" int up_fmt(int32_t, uint64_t*);
using namespace dakt::swvk;
int main() {
  long checked = 0, known = 0, mismatches = 0;
  // Every value in the core range, and every extension block that Vulkan formats live in
  for (int64_t f = 0; f <= 1000700000; f++) {
    if (f > 4096 && (f % 1000) > 64) { f += 1000 - (f % 1000) - 1; continue; }
    uint64_t a[18] = {}, b[18] = {};
    int ua = up_fmt(int32_t(f), a);
    const SwvkFormatInfo* i = lookupFormatInfo(VkFormat(f));
    int ub = i != nullptr;
    if (i) {
      b[0] = i->elementSize; b[1] = i->componentMask; b[2] = i->aspectMask; b[3] = i->flags.raw();
      b[4] = i->blockSize.width; b[5] = i->blockSize.height; b[6] = i->blockSize.depth;
      for (int p = 0; p < 3; p++) { b[7 + 3*p] = i->planes[p].elementSize; b[8 + 3*p] = i->planes[p].blockSize.width; b[9 + 3*p] = i->planes[p].blockSize.height; }
      b[16] = uint64_t(getDefaultResolveMode(i)); b[17] = uint64_t(getLinearFormat(VkFormat(f)));
      known++;
    }
    checked++;
    bool same = ua == ub;
    for (int k = 0; k < 18 && same; k++) same = a[k] == b[k];
    if (!same && mismatches++ < 10) std::printf("MISMATCH format %lld (upstream known=%d, port known=%d)\n", (long long)f, ua, ub);
  }
  std::printf("%ld values checked, %ld known formats, %ld mismatches\n", checked, known, mismatches);
  return mismatches != 0;
}
