// Stands in for <swtor-vk/device.hxx>: only what the sources under test use.
#pragma once
#include <core/config>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/stats.hxx>
#include <vulkan/loader.hxx>
DAKTLIB_BEGIN_NAMESPACE_SWVK
#include "../pipelayout/source/vk.inc"
#include "vk_pipeline.inc"
struct StubHints { bool preferDescriptorByteOffsets; };
struct StubInfo { struct { VkPhysicalDeviceProperties properties; } core; };
class SwvkDevice { public:
  ShaderVk vk; const SwvkDescriptorProperties* props; StubHints hints; StubInfo info = {}; SwvkDeviceFeatures feat = {}; bool heap, buffer, gpl, locations, track; VkPipelineStageFlags stages;
  VkDescriptorSetLayout samplerSet, specSet; VkDeviceSize reserved;
  ShaderVk* vkd() const { return const_cast<ShaderVk*>(&vk); }
  bool canUseDescriptorHeap() const { return heap; }
  bool canUseDescriptorBuffer() const { return buffer; }
  bool canUseGraphicsPipelineLibrary() const { return gpl; }
  bool canUseSampleLocations(VkSampleCountFlags n) const { return locations && !n; }
  bool mustTrackPipelineLifetime() const { return track; }
  const SwvkDeviceFeatures& features() const { return feat; }
  const SwvkDescriptorProperties& getDescriptorProperties() const { return *props; }
  StubHints perfHints() const { return hints; }
  const StubInfo& properties() const { return info; }
  VkPipelineStageFlags getShaderPipelineStages() const { return stages; }
  void addStatCtr(SwvkStatCounter, uint64_t v) { vk.add({ 13, v }); }
};
DAKTLIB_END_NAMESPACE_SWVK
