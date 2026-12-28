#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <ostream>
#include <span>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>
#include <core/config>
#define private public
#include <swtor-vk/descriptor_info.hxx>
#undef private
#include <support/check.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_spirv.hxx>
#include <log/log.hxx>
#include <util/error.hxx>
#include <built_in_modules.inc>
#include "common.inc"
using namespace dakt::swvk;
#define N(x) Swvk##x
#define FACTORY SwvkPipelineLayoutFactory
#define LIBRARY(dev, f, stats, key) Library(&dev, &f, &stats, key)
static uint64_t g_libraries, g_errors, g_thrown;
namespace dakt::swvk { Logger Logger::instance(dakt::string_view{});
  SwvkDescriptorUpdateList::SwvkDescriptorUpdateList(SwvkDevice*, uint32t, std::span<const SwvkDescriptorUpdateInfo>) { }
  SwvkDescriptorProperties::SwvkDescriptorProperties(SwvkDevice*) { } }
namespace { using Stats = SwvkPipelineStats; struct Range { const SwvkShaderDescriptor* p; size_t n; Range(SwvkPipelineBindingRange r) : p(r.data()), n(r.size()) { } }; }
static void setProps(SwvkDevice& d) { static SwvkDescriptorProperties p(nullptr); for (auto& t : p.m_descriptor_types) t = { 32, 32 }; p.m_set_alignment = 64; d.props = &p; }
static SwvkPipelineLayout* newLayout(SwvkDevice* d, const SwvkPipelineLayoutKey& k) { return new SwvkPipelineLayout(d, k, { d->samplerSet, d->specSet, d->reserved }); }
static Rc<SwvkShader> newShader(const std::vector<SwvkBindingInfo>& b, uint32_t flat, SwvkPushDataBlock shared, SwvkPushDataBlock local, SwvkShaderBinding heap, SwvkShaderBinding spec, uint32_t patch, std::string name, const Module& m) {
  SwvkSpirvShaderCreateInfo i; i.bindings = b; i.flatShadingInputs = flat; i.sharedPushData = shared; i.localPushData = local; i.samplerHeap = heap; i.specDataBuffer = spec; i.patchVertexCount = patch; i.debugName = name;
  return makeRc<SwvkSpirvShader>(i, SpirvCodeBuffer(std::span(m))); }
static std::string what(const SwvkError& e) { return e.msg(); }
static void addStats(StubVk& t, SwvkPipelineLayoutFactory&, Stats& s) { t.add({ s.numGraphicsLibraries, s.numComputePipelines, s.numGraphicsPipelines }); }
#include "body.inc"
void case_up(uint64_t seed, const std::vector<Module>& m, Trace& out);
void counts_up(uint64_t* c);
int main(int argc, char** argv) {
  test::Checker quiet; std::vector<Module> mods = builtInModules(); uint64_t cases = std::strtoull(argv[1], nullptr, 10); size_t builtIn = mods.size();
  for (int i = 2; i < argc; i++) { std::ifstream f(argv[i], std::ios::binary); std::string s((std::istreambuf_iterator<char>(f)), {}); Module m(s.size() / 4); std::memcpy(m.data(), s.data(), m.size() * 4); mods.push_back(std::move(m)); }
  uint64_t values = 0, bad = 0, badCases = 0; Trace a, b;
  for (uint64_t n = 0; n < cases; n++) { a.clear(); b.clear(); case_up(n, mods, a); runCase(n, mods, b); values += a.size(); uint64_t here = a.size() != b.size();
    for (size_t i = 0; i < std::min(a.size(), b.size()); i++) here += a[i] != b[i];
    if (here && badCases++ < 5) { size_t i = 0; while (i < std::min(a.size(), b.size()) && a[i] == b[i]) i++; std::printf("case %llu: %zu / %zu values, first difference at %zu\n", (unsigned long long)n, a.size(), b.size(), i); } bad += here; }
  uint64_t c[3]; counts_up(c);
  std::printf("%zu modules (%zu built-in), %llu cases, %llu libraries, %llu errors, %llu other exceptions\n", mods.size(), builtIn, (unsigned long long)cases, (unsigned long long)c[0], (unsigned long long)c[1], (unsigned long long)c[2]);
  std::printf("%llu checks, %llu mismatches\n", (unsigned long long)values, (unsigned long long)bad); return bad != 0;
}
