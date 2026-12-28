#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <ostream>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include <core/config>
#define private public
#include <swtor-vk/descriptor_info.hxx>
#undef private
#include <swtor-vk/device.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <util/error.hxx>
#include "../common.inc"
using namespace dakt::swvk;
#define N(x) Swvk##x
static StubVk* g_vk;
namespace dakt::swvk {
  SwvkDescriptorUpdateList::SwvkDescriptorUpdateList(SwvkDevice*, uint32t size, std::span<const SwvkDescriptorUpdateInfo> p) {
    g_vk->add({ 20, size, p.size() }); for (auto& i : p) g_vk->add({ uint64_t(i.descriptorType), i.offset }); }
  SwvkDescriptorProperties::SwvkDescriptorProperties(SwvkDevice*) { }
}
static SwvkDescriptorFlags mkFlags(uint32_t b) { SwvkDescriptorFlags f; for (int i = 0; i < 3; i++) if (b >> i & 1) f.set(SwvkDescriptorFlag(1u << i)); return f; }
static SwvkAccessOp mkOp(uint32_t k) { return SwvkAccessOp(SwvkAccessOpType(k)); }
static void setProps(SwvkDevice& d, const std::array<std::array<uint16_t, 2>, 11>& t, VkDeviceSize a) {
  static SwvkDescriptorProperties p(nullptr); for (int i = 0; i < 11; i++) p.m_descriptor_types[i] = { t[i][0], t[i][1] }; p.m_set_alignment = a; d.props = &p; }
static void addBindings(SwvkPipelineLayoutBuilder& b, const std::vector<SwvkShaderDescriptor>& v) { b.addBindings(v); }
namespace { struct Range { const SwvkShaderDescriptor* p; size_t n; Range(SwvkPipelineBindingRange r) : p(r.data()), n(r.size()) { } }; }
static SwvkPipelineLayout* newLayout(SwvkDevice* d, const SwvkPipelineLayoutKey& k) { return new SwvkPipelineLayout(d, k, { d->samplerSet, d->specSet, d->reserved }); }
static SwvkPipelineLayoutKey mkKey(uint32_t ty, bool s, uint32_t st, const std::vector<SwvkPushDataBlock>& b, const std::vector<const SwvkDescriptorSetLayout*>& l) {
  SwvkPipelineLayoutFlags f; if (s) f.set(SwvkPipelineLayoutFlag::kUsesSamplerHeap); return SwvkPipelineLayoutKey(SwvkPipelineLayoutType(ty), f, st, b, l, {}); }
static void gather(const SwvkPipelineLayout& l, std::array<uint8_t, 256>& d, const std::array<uint8_t, 256>& a, const std::array<uint8_t, 256>& b) {
  l.gatherPushData(std::as_writable_bytes(std::span(d)), std::as_bytes(std::span(a)), std::as_bytes(std::span(b))); }
static void spec(const SwvkPipelineLayout& l, std::vector<uint8_t>& d, const std::array<uint32_t, 20>& s) { l.writeSpecData(std::as_writable_bytes(std::span(d)), s); }
static std::string what(const SwvkError& e) { return e.msg(); }
static uint64_t setCount(SwvkDescriptorPool& p) { SwvkStatCounters c; p.updateStats(c); return c.getCtr(SwvkStatCounter::kDescriptorSetCount); }
#define FACTORY SwvkPipelineLayoutFactory
#include "body.inc"
Trace trace_up();
int main() {
  auto a = trace_up(), b = run(); size_t bad = 0;
  if (a.size() != b.size()) printf("size %zu %zu\n", a.size(), b.size());
  for (size_t i = 0; i < a.size() && i < b.size(); i++) if (a[i] != b[i] && bad++ < 5) printf("at %zu: %llx %llx\n", i, (unsigned long long)a[i], (unsigned long long)b[i]);
  printf("cases: %llu valid pipelines, %llu errors\n", (unsigned long long)g_valid, (unsigned long long)g_errors);
  printf("%zu checks, %zu mismatches\n", a.size(), bad);
  return bad || a.size() != b.size();
}
