#include <cstdint>
#include <cstring>
#include "dxvk/dxvk_shader_key.h"
#include "dxvk/dxvk_shader_io.h"
using namespace dxvk;
struct Var { uint32_t builtIn; uint8_t location, componentIndex, componentCount, isPatchConstant; uint32_t semanticIndex; const char* name; };
static DxvkShaderIo build(const Var* v, uint32_t n) {
  DxvkShaderIo io;
  for (uint32_t i = 0; i < n; i++) { DxvkShaderIoVar x; x.builtIn = spv::BuiltIn(v[i].builtIn); x.location = v[i].location; x.componentIndex = v[i].componentIndex; x.componentCount = v[i].componentCount; x.isPatchConstant = v[i].isPatchConstant; x.semanticIndex = v[i].semanticIndex; x.semanticName = v[i].name; io.add(std::move(x)); }
  return io;
}
extern "C" {
uint64_t up_key(uint32_t stage, uint32_t size, const uint8_t* h, size_t hs, const uint8_t* m, size_t ms, char* text, uint32_t* stageOut) {
  DxvkShaderHash k(VkShaderStageFlagBits(stage), size, h, hs, m, ms);
  std::strcpy(text, k.toString().c_str()); *stageOut = uint32_t(k.stage());
  return k.hash();
}
int up_key_eq(uint32_t s1, uint32_t z1, const uint8_t* h1, uint32_t s2, uint32_t z2, const uint8_t* h2) {
  return DxvkShaderHash(VkShaderStageFlagBits(s1), z1, h1, 20).eq(DxvkShaderHash(VkShaderStageFlagBits(s2), z2, h2, 20));
}
uint64_t up_io(const Var* in, uint32_t nin, const Var* out, uint32_t nout, uint32_t stage, uint32_t prev, int match, uint32_t* order, uint64_t* hashes) {
  DxvkShaderIo i = build(in, nin), o = build(out, nout);
  for (uint32_t k = 0; k < i.getVarCount(); k++) { auto v = i.getVar(k); order[k] = (uint32_t(v.builtIn) << 16) | (uint32_t(v.location) << 8) | v.componentIndex; hashes[k] = v.hash(); }
  uint64_t r = DxvkShaderIo::checkStageCompatibility(VkShaderStageFlagBits(stage), i, VkShaderStageFlagBits(prev), o, match);
  return r | (uint64_t(i.computeMask()) << 8) | (uint64_t(DxvkShaderIo::forVertexBindings(i.computeMask()).getVarCount()) << 40);
}
}
