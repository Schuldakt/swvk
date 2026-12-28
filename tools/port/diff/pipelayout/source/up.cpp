#include "dxvk_device.h"
#include "dxvk_descriptor_pool.h"
#include "../common.inc"
using namespace dxvk;
#define N(x) Dxvk##x
static StubVk* g_vk;
namespace dxvk {
  DxvkDescriptorUpdateList::DxvkDescriptorUpdateList(DxvkDevice*, uint32_t size, uint32_t n, const DxvkDescriptorUpdateInfo* p) {
    g_vk->add({ 20, size, n }); for (uint32_t i = 0; i < n; i++) g_vk->add({ uint64_t(p[i].descriptorType), p[i].offset }); }
  DxvkDescriptorUpdateList::~DxvkDescriptorUpdateList() { }
}
static DxvkDescriptorFlags mkFlags(uint32_t b) { DxvkDescriptorFlags f; for (int i = 0; i < 3; i++) if (b >> i & 1) f.set(DxvkDescriptorFlag(i)); return f; }
static DxvkAccessOp mkOp(uint32_t k) { return DxvkAccessOp(DxvkAccessOp::OpType(k)); }
static void setProps(DxvkDevice& d, const std::array<std::array<uint16_t, 2>, 11>& t, VkDeviceSize a) { for (int i = 0; i < 11; i++) d.props.types[i] = { t[i][0], t[i][1] }; d.props.alignment = a; }
static void addBindings(DxvkPipelineLayoutBuilder& b, const std::vector<DxvkShaderDescriptor>& v) { b.addBindings(v.size(), v.data()); }
namespace { struct Range { const DxvkShaderDescriptor* p; size_t n; Range(DxvkPipelineBindingRange r) : p(r.bindings), n(r.bindingCount) { } }; }
static DxvkPipelineLayout* newLayout(DxvkDevice* d, const DxvkPipelineLayoutKey& k) { return new DxvkPipelineLayout(d, k); }
static DxvkPipelineLayoutKey mkKey(uint32_t ty, bool s, uint32_t st, const std::vector<DxvkPushDataBlock>& b, std::vector<const DxvkDescriptorSetLayout*> l) {
  DxvkPipelineLayoutFlags f; if (s) f.set(DxvkPipelineLayoutFlag::UsesSamplerHeap); return DxvkPipelineLayoutKey(DxvkPipelineLayoutType(ty), f, st, b.size(), b.data(), l.size(), l.data(), 0, nullptr); }
static void gather(const DxvkPipelineLayout& l, std::array<uint8_t, 256>& d, const std::array<uint8_t, 256>& a, const std::array<uint8_t, 256>& b) { l.gatherPushData(d.data(), a.data(), b.data()); }
static void spec(const DxvkPipelineLayout& l, std::vector<uint8_t>& d, const std::array<uint32_t, 20>& s) { l.writeSpecData(d.data(), s.data()); }
static std::string what(const DxvkError& e) { return e.message(); }
static uint64_t setCount(DxvkDescriptorPool& p) { DxvkStatCounters c; p.updateStats(c); return c.getCtr(DxvkStatCounter::DescriptorSetCount); }
#define FACTORY DxvkPipelineManager
#include "body.inc"
Trace trace_up() { return run(); }
