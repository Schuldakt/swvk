#pragma once
namespace dxvk {
#include "stubs.inc"
struct DxvkStubVk { VkDevice device() { return nullptr; } void vkDestroyPipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks* a) { destroyStub(d, p, a); } };
struct DxvkStubAdapter { VkPhysicalDeviceMemoryProperties memoryProperties() { return dxvk::memoryProperties(); } };
class DxvkCommandList : public Counted { public:
  void cmdBeginRendering(DxvkCmdBuffer b, const VkRenderingInfo* i) { Recorder::rendering(b, *i); } void cmdEndRendering(DxvkCmdBuffer b) { Recorder::misc(b, 20u, { }); }
  void cmdSetViewport(uint32_t, const VkViewport* v) { Recorder::viewport(*v); } void cmdSetScissor(uint32_t, const VkRect2D* r) { Recorder::scissor(*r); }
  void cmdPipelineBarrier(DxvkCmdBuffer b, const VkDependencyInfo* d) { Recorder::barrier(b, *d); }
  void cmdBindPipeline(DxvkCmdBuffer b, VkPipelineBindPoint p, VkPipeline h) { Recorder::bindPipeline(b, p, h); }
  void bindResources(DxvkCmdBuffer b, const DxvkPipelineLayout* l, uint32_t n, const DxvkDescriptorWrite* w, size_t size, const void* data) { Recorder::bind(b, l, n, w, size, data); }
  void cmdDraw(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { Recorder::draw(a, b, c, d); } void cmdDrawIndirect(VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { Recorder::drawIndirect(b, o, n, s); }
  void cmdCopyBufferToImage(DxvkCmdBuffer b, const VkCopyBufferToImageInfo2* i) { Recorder::copyToImage(b, *i); } void cmdCopyBuffer(DxvkCmdBuffer b, const VkCopyBufferInfo2* i) { Recorder::copyBuffer(b, *i); }
  void cmdBeginDebugUtilsLabel(DxvkCmdBuffer b, const VkDebugUtilsLabelEXT& l) { Recorder::label(b, l); } void cmdEndDebugUtilsLabel(DxvkCmdBuffer b) { Recorder::misc(b, 21u, { }); }
  void cmdResetQueryPool(DxvkCmdBuffer b, VkQueryPool p, uint32_t f, uint32_t n) { Recorder::misc(b, 22u, { idOf(p), f, n }); } void cmdWriteTimestamp(DxvkCmdBuffer b, VkPipelineStageFlags2 s, VkQueryPool p, uint32_t q) { Recorder::misc(b, 23u, { s, idOf(p), q }); }
  void cmdCopyQueryPoolResults(DxvkCmdBuffer b, VkQueryPool p, uint32_t f, uint32_t n, VkBuffer d, VkDeviceSize o, VkDeviceSize s, VkQueryResultFlags g) { Recorder::misc(b, 24u, { idOf(p), f, n, idOf(d), o, s, g }); }
  void cmdDispatch(DxvkCmdBuffer b, uint32_t x, uint32_t y, uint32_t z) { Recorder::misc(b, 25u, { x, y, z }); } void cmdFillBuffer(DxvkCmdBuffer b, VkBuffer d, VkDeviceSize o, VkDeviceSize s, uint32_t v) { Recorder::misc(b, 26u, { idOf(d), o, s, v }); }
  template <typename T> void track(const T& o) { trackAny(o); } template <typename T> void track(const T& o, DxvkAccess) { trackAny(o); }
};
class DxvkDevice : public DxvkDeviceBase { public:
  DxvkOptions m_options;
  DxvkStubVk* vkd() { static DxvkStubVk v; return &v; } DxvkStubAdapter* adapter() { static DxvkStubAdapter a; return &a; }
  const DxvkOptions& config() { m_options.hud = g.c->config; return m_options; } DxvkDebugFlags debugFlags() const { return g.c->capture ? DxvkDebugFlags(DxvkDebugFlag::Capture) : DxvkDebugFlags(); }
  const DxvkDeviceInfo& properties() { static DxvkDeviceInfo i; i = { }; fillInfo(i); return i; }
  const DxvkPipelineLayout* createBuiltInPipelineLayout(DxvkPipelineLayoutFlags f, VkShaderStageFlags s, VkDeviceSize n, uint32_t c, const DxvkDescriptorSetLayoutBinding* b) { return putLayout(f.raw(), s, n, b, c); }
  static void stage(std::vector<uint64_t>& s, const util::DxvkBuiltInShaderStage& i) { putStage(s, i.code, i.size, i.spec); }
  VkPipeline createBuiltInComputePipeline(const DxvkPipelineLayout* l, const util::DxvkBuiltInShaderStage& i) { auto& s = stream("pipelines"); uint64_t id = newId("pipeline"); s.push_back(id); s.push_back(layoutId(l)); stage(s, i); return asHandle<VkPipeline>(id); }
  VkPipeline createBuiltInGraphicsPipeline(const DxvkPipelineLayout* l, const util::DxvkBuiltInGraphicsState& s) { return putGraphics(layoutId(l), s, stage, s.dynamicStateCount); }
};
}
