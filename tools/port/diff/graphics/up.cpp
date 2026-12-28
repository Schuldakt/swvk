#include "dxvk_device.h"
#include "dxvk_shader_spirv.h"
#include "common.inc"
using namespace dxvk;
#define N(x) Dxvk##x
#define MAXRT 8
#define SCCOUNT MaxNumSpecConstants
#define RTINFO(f, d, a) DxvkRtInfo(8, f.data(), d, a)
#define PRERASTER(dev, s, sh) DxvkGraphicsPipelinePreRasterizationState(&dev, s, sh)
namespace dxvk { Logger Logger::s_instance("");
  bool DxvkDevice::canUseMixedSamples(const Rc<DxvkShader>& s) const { return mixed && s && s->metadata().flags.test(DxvkShaderFlag::UsesSampleMask); }
  VkDescriptorSetLayout DxvkDevice::getSpecDataSetLayout() const { return manager->getSpecDataSetLayout(); }
  DxvkDescriptorUpdateList::DxvkDescriptorUpdateList(DxvkDevice*, uint32_t, uint32_t, const DxvkDescriptorUpdateInfo*) { }
  DxvkDescriptorUpdateList::~DxvkDescriptorUpdateList() { } }
static Counts g_counts;
static void setProps(DxvkDevice&) { }
static Rc<DxvkShader> newShader(const std::vector<DxvkBindingInfo>& b, uint32_t flat, DxvkPushDataBlock shared, DxvkPushDataBlock local, DxvkShaderBinding heap, DxvkShaderBinding spec, std::string name, const Module& m) {
  DxvkSpirvShaderCreateInfo i; i.bindingCount = b.size(); i.bindings = b.data(); i.flatShadingInputs = flat; i.sharedPushData = shared; i.localPushData = local; i.samplerHeap = heap; i.specDataBuffer = spec; i.debugName = name;
  return new DxvkSpirvShader(i, SpirvCodeBuffer(m.size(), m.data())); }
#include "body.inc"
void case_up(uint64_t seed, const std::vector<Module>& m, Trace& out) { runCase(seed, m, out, g_counts); }
