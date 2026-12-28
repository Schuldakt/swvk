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
#include <queue>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <core/config>
#define private public
#include <swtor-vk/descriptor_info.hxx>
#undef private
#include <support/check.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/shader_spirv.hxx>
#include <log/log.hxx>
#include <util/error.hxx>
#include <built_in_modules.inc>
#include "common.inc"
using namespace dakt::swvk;
#define N(x) Swvk##x
#define MAXRT 8
#define SCCOUNT kMaxNumSpecConstants
#define RTINFO(f, d, a) SwvkRtInfo(f, d, a)
#define PRERASTER(dev, s, sh) SwvkGraphicsPipelinePreRasterizationState(s, sh)
namespace dakt::swvk { Logger Logger::instance(dakt::string_view{});
  bool SwvkDevice::canUseMixedSamples(const Rc<SwvkShader>& s) const { return mixed && s != nullptr && s->metadata().flags.test(SwvkShaderFlag::kUsesSampleMask); }
  SwvkDescriptorUpdateList::SwvkDescriptorUpdateList(SwvkDevice*, uint32t, std::span<const SwvkDescriptorUpdateInfo>) { }
  SwvkDescriptorProperties::SwvkDescriptorProperties(SwvkDevice*) { }
  // Known pipelines and the cache of the driver are not in upstream, and turned off here
  SwvkDriverCache::SwvkDriverCache(SwvkDevice*, std::string) { }
  SwvkDriverCache::~SwvkDriverCache() { }
  SwvkPipelineDatabase::SwvkPipelineDatabase(std::string, usize) { }
  SwvkPipelineStore::SwvkPipelineStore(SwvkDevice*, std::function<void()>) : m_database({}), m_driver_cache(nullptr, {}) { }
  SwvkPipelineStore::~SwvkPipelineStore() { }
  bool SwvkPipelineStore::isEnabled() { return false; }
  void SwvkPipelineStore::addSeed(std::string_view) { }
  usize SwvkPipelineStore::addShader(const Rc<SwvkShader>&) { return 0; }
  bool SwvkPipelineStore::usesShader(SwvkShader&) const { return false; }
  std::optional<SwvkPipelineStore::Pipeline> SwvkPipelineStore::takeNext() { return { }; }
  void SwvkPipelineStore::addUse(const SwvkGraphicsPipelineShaders&, const SwvkGraphicsPipelineStateInfo&) { }
  void SwvkPipelineStore::notifyIdle() { } }
static void setProps(SwvkDevice& d) { static SwvkDescriptorProperties p(nullptr); for (auto& t : p.m_descriptor_types) t = { 32, 32 }; p.m_set_alignment = 64; d.props = &p; }
static Rc<SwvkShader> newShader(const std::vector<SwvkBindingInfo>& b, uint32_t flat, SwvkPushDataBlock shared, SwvkPushDataBlock local, SwvkShaderBinding heap, SwvkShaderBinding spec, std::string name, const Module& m) {
  SwvkSpirvShaderCreateInfo i; i.bindings = b; i.flatShadingInputs = flat; i.sharedPushData = shared; i.localPushData = local; i.samplerHeap = heap; i.specDataBuffer = spec; i.debugName = name;
  return makeRc<SwvkSpirvShader>(i, SpirvCodeBuffer(std::span(m))); }
#include "body.inc"
void case_up(uint64_t seed, const std::vector<Module>& m, Trace& out);
int main(int argc, char** argv) {
  test::Checker quiet; std::vector<Module> mods = builtInModules(); uint64_t cases = std::strtoull(argv[1], nullptr, 10);
  for (int i = 2; i < argc; i++) { std::ifstream f(argv[i], std::ios::binary); std::string s((std::istreambuf_iterator<char>(f)), {}); Module m(s.size() / 4); std::memcpy(m.data(), s.data(), m.size() * 4); mods.push_back(std::move(m)); }
  uint64_t values = 0, bad = 0, badCases = 0; Trace a, b; Counts c;
  for (uint64_t n = 0; n < cases; n++) { a.clear(); b.clear(); case_up(n, mods, a); runCase(n, mods, b, c); values += a.size(); uint64_t here = a.size() != b.size();
    for (size_t i = 0; i < std::min(a.size(), b.size()); i++) here += a[i] != b[i];
    if (here && badCases++ < 5) { size_t i = 0; while (i < std::min(a.size(), b.size()) && a[i] == b[i]) i++; std::printf("case %llu: %zu / %zu values, first difference at %zu:", (unsigned long long)n, a.size(), b.size(), i);
      for (size_t k = i > 12 ? i - 12 : 0; k < std::min({ i + 4, a.size(), b.size() }); k++) std::printf(" %llx/%llx", (unsigned long long)a[k], (unsigned long long)b[k]); std::printf("\n"); } bad += here; }
  std::printf("%zu modules, %llu cases, %llu pipelines, %llu states: %llu linked, %llu optimized, %llu null; %llu errors, %llu other exceptions\n", mods.size(), (unsigned long long)cases, (unsigned long long)c.pipelines, (unsigned long long)c.handles, (unsigned long long)c.linked, (unsigned long long)c.full, (unsigned long long)c.null, (unsigned long long)c.errors, (unsigned long long)c.other);
  std::printf("%llu checks, %llu mismatches\n", (unsigned long long)values, (unsigned long long)bad); return bad != 0;
}
