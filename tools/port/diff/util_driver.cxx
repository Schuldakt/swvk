#include <core/config>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
#include <swtor-vk/format.hxx>
#include <swtor-vk/util.hxx>
using namespace dakt::swvk;
#define NS dakt::swvk::util
#define FMTINFO lookupFormatInfo
#include "util_cases.inc"
extern "C" {
void up_case(int, const uint32_t*, uint32_t*);
void up_pack1(void*, const void*, const uint32_t*, uint64_t, uint64_t, uint64_t);
void up_pack2(void*, const void*, uint64_t, uint64_t, uint64_t, uint64_t, int, const uint32_t*, uint32_t, int, uint32_t);
}
int main() {
  std::mt19937 rng(11);
  long checks = 0, mismatches = 0;
  for (int n = 0; n < 4000000; n++) {
    int fn = n % 21;
    uint32_t in[16];
    for (auto& v : in) { uint32_t r = rng(); switch (rng() % 4) { case 0: v = r; break; case 1: v = r % 9; break; case 2: v = r % 4097; break; default: v = 1 + r % 8; } }
    // block sizes and divisors must not be zero; offsets must be non-negative and inside the image
    if (fn == 2 || fn == 3 || fn == 6 || fn == 7 || fn == 8 || fn == 9) { for (int i = 0; i < 3; i++) { in[i] &= 0x7FFFFFFF; if (!in[3 + i]) in[3 + i] = 1; if (!in[6 + i]) in[6 + i] = 4; } }
    if (fn == 17 || fn == 18) { const float fs[] = {0.f, 1.f, -1.f, 0.5f, 0.25f, 2.f, -3.f, 0.999f, 0.001f, -0.5f}; for (int i = 0; i < 16; i++) { float f = (rng() % 3) ? fs[rng() % 10] : float(int(rng() % 4001) - 2000) / 1000.f; std::memcpy(&in[i], &f, 4); } in[0 + (fn == 18 ? 0 : 1)] = rng(); if (fn == 17) { in[1] = rng(); } else in[0] = rng(); }
    uint32_t a[8] = {}, b[8] = {};
    up_case(fn, in, a); run_case(fn, in, b);
    checks++;
    if (std::memcmp(a, b, sizeof(a)) && mismatches++ < 10) std::printf("MISMATCH fn %d: %u %u %u %u vs %u %u %u %u\n", fn, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
  }
  const size_t N = 1u << 20;
  std::vector<unsigned char> src(N), d1(N), d2(N);
  for (auto& c : src) c = (unsigned char)rng();
  for (int n = 0; n < 20000; n++) {
    uint32_t bc[3] = {1 + rng() % 16, 1 + rng() % 16, 1 + rng() % 6};
    uint64_t bs = 1 + rng() % 16, bpr = bc[0] * bs;
    uint64_t ppr = (rng() % 2) ? bpr : bpr + rng() % 32, ppl = (rng() % 2) ? bpr * bc[1] : ppr * bc[1] + rng() % 64;
    if (ppl < ppr * (bc[1] - 1) + bpr) ppl = ppr * bc[1];
    std::fill(d1.begin(), d1.end(), 0xCD); std::fill(d2.begin(), d2.end(), 0xCD);
    up_pack1(d1.data(), src.data(), bc, bs, ppr, ppl);
    util::packImageData(std::as_writable_bytes(std::span(d2)), std::as_bytes(std::span(src)), VkExtent3D{bc[0], bc[1], bc[2]}, bs, ppr, ppl);
    checks++; if (d1 != d2 && mismatches++ < 10) std::printf("MISMATCH pack1\n");
  }
  struct F { VkFormat f; uint32_t aspects; uint32_t align; };
  const F fmts[] = {{VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 1}, {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_IMAGE_ASPECT_COLOR_BIT, 1}, {VK_FORMAT_BC3_UNORM_BLOCK, VK_IMAGE_ASPECT_COLOR_BIT, 1}, {VK_FORMAT_R8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 1},
                    {VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 1}, {VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT, 2}, {VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, VK_IMAGE_ASPECT_PLANE_1_BIT, 2}};
  for (int n = 0; n < 40000; n++) {
    const F& f = fmts[rng() % 7];
    int type = rng() % 3;
    uint32_t e[3] = {f.align * (1 + rng() % 12), type >= 1 ? f.align * (1 + rng() % 12) : 1, type == 2 ? 1 + rng() % 5 : 1};
    uint32_t layers = type == 2 ? 1 : 1 + rng() % 3;
    const SwvkFormatInfo* info = lookupFormatInfo(f.f);
    uint64_t maxRow = uint64_t((e[0] + 3) / 4 * 16 + e[0] * 8), rows = e[1];
    uint64_t srp = (rng() % 2) ? 0 : maxRow + rng() % 16, ssp, drp = (rng() % 3 == 0) ? 0 : maxRow + rng() % 16, dsp;
    // tight pitches for the first plane/aspect when "0" was drawn for the source
    VkExtent3D bcount = util::computeBlockCount(VkExtent3D{e[0], e[1], e[2]}, info->blockSize);
    uint64_t es = info->flags.test(SwvkFormatFlag::kMultiPlane) ? info->planes[f.aspects == VK_IMAGE_ASPECT_PLANE_1_BIT ? 1 : 0].elementSize : info->elementSize;
    if (!srp) srp = bcount.width * es;
    ssp = (rng() % 2) ? srp * bcount.height : srp * rows + rng() % 32;
    dsp = (rng() % 3 == 0 || !drp) ? 0 : drp * rows + rng() % 32;
    std::fill(d1.begin(), d1.end(), 0xCD); std::fill(d2.begin(), d2.end(), 0xCD);
    up_pack2(d1.data(), src.data(), srp, ssp, drp, dsp, type, e, layers, f.f, f.aspects);
    util::packImageData(std::as_writable_bytes(std::span(d2)), std::as_bytes(std::span(src)), srp, ssp, drp, dsp, VkImageType(type), VkExtent3D{e[0], e[1], e[2]}, layers, info, f.aspects);
    checks++; if (d1 != d2 && mismatches++ < 10) std::printf("MISMATCH pack2 fmt %d type %d e %u %u %u layers %u srp %llu ssp %llu drp %llu dsp %llu\n", int(f.f), type, e[0], e[1], e[2], layers, (unsigned long long)srp, (unsigned long long)ssp, (unsigned long long)drp, (unsigned long long)dsp);
  }
  std::printf("%ld checks, %ld mismatches\n", checks, mismatches);
  return mismatches != 0;
}
