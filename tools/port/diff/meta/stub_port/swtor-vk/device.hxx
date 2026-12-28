// Stands in for the device: writes what built-in pipelines are created with to the trace.
#pragma once
#include <core/config>
#include <span>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/util.hxx>
#include <vulkan/loader.hxx>
#include "trace.inc"
DAKTLIB_BEGIN_NAMESPACE_SWVK
SwvkPipelineLayoutFlags& flagsOf(SwvkPipelineLayout&);
struct StubFeatures { VkFormatFeatureFlags2 optimal, linear, buffer; };
struct StubHints { bool preferComputeMipGen; };
class SwvkDevice { public:
  const Rc<vk::DeviceFn>& vkd();
  StubFeatures getFormatFeatures(VkFormat) { return { g_caps.features, 0u, 0u }; }
  StubHints perfHints() { return { g_caps.prefer }; }
  const SwvkDeviceFeatures& features() { static SwvkDeviceFeatures f = { }; f.vk12.shaderFloat16 = g_caps.float16; f.khrShaderSubgroupUniformControlFlow.shaderSubgroupUniformControlFlow = g_caps.control; return f; }
  const SwvkDeviceInfo& properties() { static SwvkDeviceInfo i = { }; i.core.properties.limits.maxComputeSharedMemorySize = g_caps.lds; return i; }
  const SwvkPipelineLayout* createBuiltInPipelineLayout(SwvkPipelineLayoutFlags flags, VkShaderStageFlags stages, uint32_t size, std::span<const SwvkDescriptorSetLayoutBinding> b) {
    g_result->put(flags.raw()); g_result->put(stages); g_result->put(size); g_result->put(b.size());
    for (auto& e : b) { g_result->put(e.getDescriptorType()); g_result->put(e.getDescriptorCount()); g_result->put(e.getStageMask()); }
    alignas(SwvkPipelineLayout) static char data[2][sizeof(SwvkPipelineLayout)] = { }; bool heap = flags.test(SwvkPipelineLayoutFlag::kUsesSamplerHeap);
    auto l = reinterpret_cast<SwvkPipelineLayout*>(data[heap]); flagsOf(*l) = flags; return l;
  }
  VkPipeline createBuiltInComputePipeline(const SwvkPipelineLayout*, const util::SwvkBuiltInShaderStage& s) { traceStage(s.code.data(), s.size(), s.spec); return traceHandle(); }
  VkPipeline createBuiltInGraphicsPipeline(const SwvkPipelineLayout*, const util::SwvkBuiltInGraphicsState& s) {
    traceStage(s.vs.code.data(), s.vs.size(), s.vs.spec); traceStage(s.gs.code.data(), s.gs.size(), s.gs.spec); traceStage(s.fs.code.data(), s.fs.size(), s.fs.spec);
    for (auto f : s.colorFormats) g_result->put(f); g_result->put(s.depthFormat); g_result->put(s.sampleCount);
    g_result->put(s.viState != nullptr); g_result->put(s.iaState != nullptr); g_result->put(s.rsState != nullptr);
    traceDepthStencil(s.dsState); traceBlend(s.cbAttachment, kMaxNumRenderTargets);
    g_result->put(s.dynamicStates.size()); for (auto d : s.dynamicStates) g_result->put(d);
    return traceHandle();
  }
};
DAKTLIB_END_NAMESPACE_SWVK
