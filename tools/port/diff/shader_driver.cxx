#include <core/config>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/shader_key.hxx>
struct Var { uint32_t builtIn; uint8_t location, componentIndex, componentCount, isPatchConstant; uint32_t semanticIndex; const char* name; };
extern "C" {
uint64_t up_key(uint32_t, uint32_t, const uint8_t*, size_t, const uint8_t*, size_t, char*, uint32_t*);
int up_key_eq(uint32_t, uint32_t, const uint8_t*, uint32_t, uint32_t, const uint8_t*);
uint64_t up_io(const Var*, uint32_t, const Var*, uint32_t, uint32_t, uint32_t, int, uint32_t*, uint64_t*);
}
using namespace dakt::swvk;
static long checks = 0, mismatches = 0;
#define CHECK(c, what) do { checks++; if (!(c) && mismatches++ < 10) std::printf("MISMATCH %s\n", what); } while (0)
static SwvkShaderIo build(const std::vector<Var>& v) {
  SwvkShaderIo io;
  for (auto& s : v) { SwvkShaderIoVar x; x.builtIn = spv::BuiltIn(s.builtIn); x.location = s.location; x.componentIndex = s.componentIndex; x.componentCount = s.componentCount; x.isPatchConstant = s.isPatchConstant; x.semanticIndex = s.semanticIndex; x.semanticName = s.name; io.add(std::move(x)); }
  return io;
}
int main() {
  std::mt19937 rng(7);
  const uint32_t stages[] = {1, 2, 4, 8, 16, 32, 64, 0x7FFFFFFF};
  const uint32_t builtIns[] = {uint32_t(spv::BuiltInMax), uint32_t(spv::BuiltInMax), uint32_t(spv::BuiltInMax), uint32_t(spv::BuiltInPosition), uint32_t(spv::BuiltInPrimitiveId), uint32_t(spv::BuiltInClipDistance), uint32_t(spv::BuiltInSampleMask), uint32_t(spv::BuiltInFragCoord)};
  const char* names[] = {"POSITION", "position", "TEXCOORD", "TexCoord", "COLOR", "NORMAL", ""};
  for (int n = 0; n < 200000; n++) {
    uint8_t h[20], m[20], h2[20];
    for (auto& b : h) b = uint8_t(rng()); for (auto& b : m) b = uint8_t(rng());
    std::memcpy(h2, h, 20); if (rng() % 2) h2[rng() % 20] ^= uint8_t(1u << (rng() % 8));
    uint32_t stage = stages[rng() % 8], size = rng(), ms = (rng() % 3) ? 0 : 20;
    char text[64]; uint32_t stageOut = 0;
    uint64_t uh = up_key(stage, size, h, 20, ms ? m : nullptr, ms, text, &stageOut);
    SwvkShaderHash k(VkShaderStageFlagBits(stage), size, h, dakt::span<const uint8t>(m, ms));
    CHECK(k.toString() == text, "toString"); CHECK(k.hash() == uh, "hash"); CHECK(uint32_t(k.stage()) == stageOut, "stage");
    uint32_t stage2 = (rng() % 4) ? stage : stages[rng() % 8], size2 = (rng() % 4) ? size : rng();
    CHECK(int(SwvkShaderHash(VkShaderStageFlagBits(stage), size, h).eq(SwvkShaderHash(VkShaderStageFlagBits(stage2), size2, h2))) == up_key_eq(stage, size, h, stage2, size2, h2), "eq");
  }
  for (int n = 0; n < 300000; n++) {
    auto gen = [&](uint32_t count) { std::vector<Var> v; for (uint32_t i = 0; i < count; i++) v.push_back({builtIns[rng() % 8], uint8_t(rng() % 6), uint8_t(rng() % 3), uint8_t(1 + rng() % 4), uint8_t(rng() % 8 == 0), uint32_t(rng() % 2), names[rng() % 7]}); return v; };
    std::vector<Var> out = gen(rng() % 10), in;
    if (rng() % 2) { in = out; for (auto& v : in) { if (rng() % 6 == 0) v.componentCount = uint8_t(1 + rng() % 4); if (rng() % 8 == 0) v.name = names[rng() % 7]; } if (!in.empty() && rng() % 3 == 0) in.erase(in.begin() + rng() % in.size()); }
    else in = gen(rng() % 10);
    uint32_t stage = stages[rng() % 6], prev = stages[rng() % 6]; int match = rng() % 2;
    uint32_t order[16]; uint64_t hashes[16];
    uint64_t ur = up_io(in.data(), in.size(), out.data(), out.size(), stage, prev, match, order, hashes);
    SwvkShaderIo i = build(in), o = build(out);
    uint64_t pr = uint64_t(SwvkShaderIo::checkStageCompatibility(VkShaderStageFlagBits(stage), i, VkShaderStageFlagBits(prev), o, match)) | (uint64_t(i.computeMask()) << 8) | (uint64_t(SwvkShaderIo::forVertexBindings(i.computeMask()).getVarCount()) << 40);
    CHECK(ur == pr, "checkStageCompatibility/computeMask/forVertexBindings");
    for (uint32_t k = 0; k < i.getVarCount(); k++) { const auto& v = i.getVar(k); CHECK(order[k] == ((uint32_t(v.builtIn) << 16) | (uint32_t(v.location) << 8) | v.componentIndex), "order"); CHECK(hashes[k] == v.hash(), "var hash"); }
  }
  std::printf("%ld checks, %ld mismatches\n", checks, mismatches);
  return mismatches != 0;
}
