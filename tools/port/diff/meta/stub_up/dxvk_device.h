// Destroying a null pipeline does nothing and is left out: upstream does it for the pipeline of
// packed buffer copies, which the port does not have.
//
// Stands in for upstream's device: writes what built-in pipelines are created with to the trace.
#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>
#include "dxvk_format.h"
#include "dxvk_shader.h"
#include "dxvk_util.h"
#include "dxvk_device_info.h"
#include "trace.inc"
namespace dxvk {
DxvkPipelineLayoutFlags& flagsOf(DxvkPipelineLayout&);
struct StubVk { VkDevice device() { return nullptr; } void vkDestroyPipeline(VkDevice, VkPipeline p, void*) { if (p) g_result->put(1u); } };
struct StubFeatures { VkFormatFeatureFlags2 optimal, linear, buffer; };
struct StubAdapter { StubFeatures getFormatFeatures(VkFormat) { return { g_caps.features, 0u, 0u }; } };
struct StubHints { bool preferComputeMipGen; };
class DxvkDevice { public:
  DxvkShaderOptions getShaderCompileOptions() const { return { }; }
  StubVk* vkd() { static StubVk v; return &v; }
  StubAdapter* adapter() { static StubAdapter a; return &a; }
  StubHints perfHints() { return { g_caps.prefer }; }
  const DxvkDeviceFeatures& features() { static DxvkDeviceFeatures f = { }; f.vk12.shaderFloat16 = g_caps.float16; f.khrShaderSubgroupUniformControlFlow.shaderSubgroupUniformControlFlow = g_caps.control; return f; }
  const DxvkDeviceInfo& properties() { static DxvkDeviceInfo i = { }; i.core.properties.limits.maxComputeSharedMemorySize = g_caps.lds; return i; }
  const DxvkPipelineLayout* createBuiltInPipelineLayout(DxvkPipelineLayoutFlags flags, VkShaderStageFlags stages, VkDeviceSize size, uint32_t count, const DxvkDescriptorSetLayoutBinding* b) {
    g_result->put(flags.raw()); g_result->put(stages); g_result->put(size); g_result->put(count);
    for (uint32_t i = 0; i < count; i++) { g_result->put(b[i].getDescriptorType()); g_result->put(b[i].getDescriptorCount()); g_result->put(b[i].getStageMask()); }
    alignas(DxvkPipelineLayout) static char data[2][sizeof(DxvkPipelineLayout)] = { }; bool heap = flags.test(DxvkPipelineLayoutFlag::UsesSamplerHeap);
    auto l = reinterpret_cast<DxvkPipelineLayout*>(data[heap]); flagsOf(*l) = flags; return l;
  }
  VkPipeline createBuiltInComputePipeline(const DxvkPipelineLayout*, const util::DxvkBuiltInShaderStage& s) { traceStage(s.code, s.size, s.spec); return traceHandle(); }
  VkPipeline createBuiltInGraphicsPipeline(const DxvkPipelineLayout*, const util::DxvkBuiltInGraphicsState& s) {
    traceStage(s.vs.code, s.vs.size, s.vs.spec); traceStage(s.gs.code, s.gs.size, s.gs.spec); traceStage(s.fs.code, s.fs.size, s.fs.spec);
    for (auto f : s.colorFormats) g_result->put(f); g_result->put(s.depthFormat); g_result->put(s.sampleCount);
    g_result->put(s.viState != nullptr); g_result->put(s.iaState != nullptr); g_result->put(s.rsState != nullptr);
    traceDepthStencil(s.dsState); traceBlend(s.cbAttachment, MaxNumRenderTargets);
    g_result->put(s.dynamicStateCount); for (uint32_t i = 0; i < s.dynamicStateCount; i++) g_result->put(s.dynamicStates[i]);
    return traceHandle();
  }
};
}
