#include "dxvk_device.h"
#include "dxvk_pipemanager.h"
#include "dxvk_shader_spirv.h"
#include "common.inc"
using namespace dxvk;
#define N(x) Dxvk##x
#define FACTORY DxvkPipelineManager
#define LIBRARY(dev, f, stats, key) Library(&dev, &f, key)
namespace dxvk { Logger Logger::s_instance("");
  DxvkDescriptorUpdateList::DxvkDescriptorUpdateList(DxvkDevice*, uint32_t, uint32_t, const DxvkDescriptorUpdateInfo*) { }
  DxvkDescriptorUpdateList::~DxvkDescriptorUpdateList() { } }
static uint64_t g_libraries, g_errors, g_thrown;
namespace { struct Stats { }; struct Range { const DxvkShaderDescriptor* p; size_t n; Range(DxvkPipelineBindingRange r) : p(r.bindings), n(r.bindingCount) { } }; }
static void setProps(DxvkDevice&) { }
static DxvkPipelineLayout* newLayout(DxvkDevice* d, const DxvkPipelineLayoutKey& k) { return new DxvkPipelineLayout(d, k); }
static Rc<DxvkShader> newShader(const std::vector<DxvkBindingInfo>& b, uint32_t flat, DxvkPushDataBlock shared, DxvkPushDataBlock local, DxvkShaderBinding heap, DxvkShaderBinding spec, uint32_t patch, std::string name, const Module& m) {
  DxvkSpirvShaderCreateInfo i; i.bindingCount = b.size(); i.bindings = b.data(); i.flatShadingInputs = flat; i.sharedPushData = shared; i.localPushData = local; i.samplerHeap = heap; i.specDataBuffer = spec; i.patchVertexCount = patch; i.debugName = name;
  return new DxvkSpirvShader(i, SpirvCodeBuffer(m.size(), m.data())); }
static std::string what(const DxvkError& e) { return e.message(); }
static void addStats(StubVk& t, DxvkPipelineManager& m, Stats&) { t.add({ m.m_stats.numGraphicsLibraries, m.m_stats.numComputePipelines, m.m_stats.numGraphicsPipelines }); }
#include "body.inc"
void case_up(uint64_t seed, const std::vector<Module>& m, Trace& out) { runCase(seed, m, out); }
void counts_up(uint64_t* c) { c[0] = g_libraries; c[1] = g_errors; c[2] = g_thrown; }
