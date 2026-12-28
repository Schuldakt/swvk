#include <algorithm>
#include <cstdio>
#include <vector>
#include <core/config>
#include <swtor-vk/constant_state.hxx>
#include "common.inc"
using namespace dakt::swvk;
#define N(x) Swvk##x
#include "body.inc"
const Api& api_up();

static uint64_t g_checks, g_bad;
static void compareAll(const char* name, const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
  g_checks += a.size() - std::count(a.begin(), a.end(), kUnused);
  if (memcmp(a.data(), b.data(), a.size() * 4)) for (size_t i = 0; i < a.size(); i++) if (a[i] != b[i] && g_bad++ < 10) printf("%s, word %zu: %x %x\n", name, i, a[i], b[i]);
}
int main() {
  const Api &up = api_up(), &port = g_api;
  for (size_t i = 0; i < 12; i++) { g_checks++; if (up.sizes[i] != port.sizes[i]) { g_bad++; printf("size %zu: %zu %zu\n", i, up.sizes[i], port.sizes[i]); } }
  constexpr size_t kBatch = 65536; uint64_t s = 0xA0761D6478BD642Full;
  auto rnd = [&s] { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return uint32_t(s >> 16); };
  { std::vector<uint32_t> in(kBatch * kIn), a(kBatch * kOut), b(kBatch * kOut);
    for (size_t op = 0; op < port.opCount; op++) for (int n = 0; n < 160; n++) { for (auto& x : in) x = rnd();
      std::fill(a.begin(), a.end(), kUnused); std::fill(b.begin(), b.end(), kUnused); up.ops[op].run(in.data(), a.data(), kBatch); port.ops[op].run(in.data(), b.data(), kBatch); compareAll(port.ops[op].name, a, b); } }
  { std::vector<uint32_t> a(kBatch * 24), b(kBatch * 24); up.words(a.data()); port.words(b.data()); compareAll("16-bit states", a, b); }
  // Exhaustive: every bit pattern of a blend mode, every stencil op with every depth op
  { std::vector<uint32_t> a(kBatch), b(kBatch); for (uint64_t i = 0; i < 1ull << 32; i += kBatch) { up.blend(uint32_t(i), a.data(), kBatch); port.blend(uint32_t(i), b.data(), kBatch); compareAll("blend normalize", a, b); } }
  { std::vector<uint32_t> a(kBatch * 2), b(kBatch * 2); for (uint32_t i = 0; i < 1u << 27; i += kBatch) { up.stencil(i, a.data(), kBatch); port.stencil(i, b.data(), kBatch); compareAll("stencil normalize", a, b); } }
  { std::vector<uint32_t> a(kBatch * 8), b(kBatch * 8); for (uint64_t i = 0; i < 1ull << 32; i += kBatch * 61) { up.input(uint32_t(i), a.data(), kBatch); port.input(uint32_t(i), b.data(), kBatch); compareAll("vertex input", a, b); } }
  printf("%llu checks, %llu mismatches\n", (unsigned long long)g_checks, (unsigned long long)g_bad);
  return g_bad != 0;
}
