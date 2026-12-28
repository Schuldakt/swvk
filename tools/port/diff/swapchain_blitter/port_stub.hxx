// Included before everything else in the port's half: the real headers with other class names, and
// then classes of the harness under the real names. The guards keep the real ones out after that.
#pragma once
#define HUD_VARIABLE "SWVK_HUD"
#define N(x) Swvk##x
#define SwvkDevice RealDevice
#define SwvkCommandList RealCommandList
#define SwvkImage RealImage
#define SwvkImageView RealImageView
#define SwvkBuffer RealBuffer
#define SwvkBufferView RealBufferView
#define SwvkSampler RealSampler
#define SwvkGpuQuery RealGpuQuery
#define SwvkResourceAllocation RealResourceAllocation
#define Presenter RealPresenter
#include <swtor-vk/device.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/image.hxx>
#undef SwvkDevice
#undef SwvkCommandList
#undef SwvkImage
#undef SwvkImageView
#undef SwvkBuffer
#undef SwvkBufferView
#undef SwvkSampler
#undef SwvkGpuQuery
#undef SwvkResourceAllocation
#undef Presenter
#include "common.inc"
DAKTLIB_BEGIN_NAMESPACE_SWVK
class SwvkBuffer; class SwvkBufferView; class SwvkImage; class SwvkImageView; class SwvkSampler; class SwvkGpuQuery; class SwvkCommandList; class SwvkDevice; class Presenter;
using std::uint8_t; using std::uint16_t; using std::uint32_t; using std::uint64_t; using std::int32_t; using std::size_t;
#include "stubs.inc"
struct SwvkStubAdapter { VkPhysicalDeviceMemoryProperties memoryProperties() { return dakt::swvk::memoryProperties(); } };
class SwvkCommandList : public Counted { public:
  void cmdBeginRendering(SwvkCmdBuffer b, const VkRenderingInfo& i) { Recorder::rendering(b, i); } void cmdEndRendering(SwvkCmdBuffer b) { Recorder::misc(b, 20u, { }); }
  void cmdSetViewport(std::span<const VkViewport> v) { Recorder::viewport(v[0]); } void cmdSetScissor(std::span<const VkRect2D> r) { Recorder::scissor(r[0]); }
  void cmdPipelineBarrier(SwvkCmdBuffer b, const VkDependencyInfo& d) { Recorder::barrier(b, d); }
  void cmdBindPipeline(SwvkCmdBuffer b, VkPipelineBindPoint p, VkPipeline h) { Recorder::bindPipeline(b, p, h); }
  void bindResources(SwvkCmdBuffer b, const SwvkPipelineLayout* l, std::span<const SwvkDescriptorWrite> w, std::span<const std::byte> data) { Recorder::bind(b, l, w.size(), w.data(), data.size(), data.data()); }
  void cmdDraw(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { Recorder::draw(a, b, c, d); } void cmdDrawIndirect(VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { Recorder::drawIndirect(b, o, n, s); }
  void cmdCopyBufferToImage(SwvkCmdBuffer b, const VkCopyBufferToImageInfo2& i) { Recorder::copyToImage(b, i); } void cmdCopyBuffer(SwvkCmdBuffer b, const VkCopyBufferInfo2& i) { Recorder::copyBuffer(b, i); }
  void cmdBeginDebugUtilsLabel(SwvkCmdBuffer b, const VkDebugUtilsLabelEXT& l) { Recorder::label(b, l); } void cmdEndDebugUtilsLabel(SwvkCmdBuffer b) { Recorder::misc(b, 21u, { }); }
  void cmdResetQueryPool(SwvkCmdBuffer b, VkQueryPool p, uint32_t f, uint32_t n) { Recorder::misc(b, 22u, { idOf(p), f, n }); } void cmdWriteTimestamp(SwvkCmdBuffer b, VkPipelineStageFlags2 s, VkQueryPool p, uint32_t q) { Recorder::misc(b, 23u, { s, idOf(p), q }); }
  void cmdCopyQueryPoolResults(SwvkCmdBuffer b, VkQueryPool p, uint32_t f, uint32_t n, VkBuffer d, VkDeviceSize o, VkDeviceSize s, VkQueryResultFlags g) { Recorder::misc(b, 24u, { idOf(p), f, n, idOf(d), o, s, g }); }
  void cmdDispatch(SwvkCmdBuffer b, uint32_t x, uint32_t y, uint32_t z) { Recorder::misc(b, 25u, { x, y, z }); } void cmdFillBuffer(SwvkCmdBuffer b, VkBuffer d, VkDeviceSize o, VkDeviceSize s, uint32_t v) { Recorder::misc(b, 26u, { idOf(d), o, s, v }); }
  template <typename T> void track(const T& o) { trackAny(o); } template <typename T> void track(const T& o, SwvkAccess) { trackAny(o); }
};
class SwvkDevice : public SwvkDeviceBase { public:
  const Rc<vk::DeviceFn>& vkd() {
    // A function table without a driver, of which only one entry is used
    static Rc<vk::DeviceFn> fn = [] { alignas(vk::DeviceFn) static char data[sizeof(vk::DeviceFn)] = { }; auto p = reinterpret_cast<vk::DeviceFn*>(data); const_cast<PFN_vkDestroyPipeline&>(p->vkDestroyPipeline) = &destroyStub; p->incRef(); return Rc<vk::DeviceFn>(p); }();
    return fn; }
  SwvkStubAdapter* adapter() { static SwvkStubAdapter a; return &a; }
  const SwvkOptions& config() const { static SwvkOptions o { Config() }; o.hud = g.c->config; return o; } SwvkDebugFlags debugFlags() const { return g.c->capture ? SwvkDebugFlags(SwvkDebugFlag::kCapture) : SwvkDebugFlags(); }
  const SwvkDeviceInfo& properties() const { static SwvkDeviceInfo i; fillInfo(i); return i; }
  const SwvkPipelineLayout* createBuiltInPipelineLayout(SwvkPipelineLayoutFlags f, VkShaderStageFlags s, uint32_t n, std::span<const SwvkDescriptorSetLayoutBinding> b) const { return putLayout(f.raw(), s, n, b.data(), b.size()); }
  static void stage(std::vector<uint64_t>& s, const util::SwvkBuiltInShaderStage& i) { putStage(s, i.code.data(), i.size(), i.spec); }
  VkPipeline createBuiltInComputePipeline(const SwvkPipelineLayout* l, const util::SwvkBuiltInShaderStage& i) const { auto& s = stream("pipelines"); uint64_t id = newId("pipeline"); s.push_back(id); s.push_back(layoutId(l)); stage(s, i); return asHandle<VkPipeline>(id); }
  VkPipeline createBuiltInGraphicsPipeline(const SwvkPipelineLayout* l, const util::SwvkBuiltInGraphicsState& s) const { return putGraphics(layoutId(l), s, stage, s.dynamicStates.size()); }
};
DAKTLIB_END_NAMESPACE_SWVK
