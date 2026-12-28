// Stands in for <swtor-vk/device.hxx>: only what the two sources under test use.
#pragma once
#include <core/config>
#include <array>
#include <cstdint>
#include <map>
#include <vector>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/stats.hxx>
#include <vulkan/loader.hxx>
DAKTLIB_BEGIN_NAMESPACE_SWVK
#include "vk.inc"
struct StubHints { bool preferDescriptorByteOffsets; };
struct StubInfo { struct { VkPhysicalDeviceProperties properties; } core; };
class SwvkDevice { public:
  StubVk vk; const SwvkDescriptorProperties* props; StubHints hints; StubInfo info = {}; bool heap, buffer, gpl; VkPipelineStageFlags stages;
  VkDescriptorSetLayout samplerSet, specSet; VkDeviceSize reserved;
  StubVk* vkd() { return &vk; }
  bool canUseDescriptorHeap() const { return heap; }
  bool canUseDescriptorBuffer() const { return buffer; }
  bool canUseGraphicsPipelineLibrary() const { return gpl; }
  const SwvkDescriptorProperties& getDescriptorProperties() const { return *props; }
  StubHints perfHints() const { return hints; }
  const StubInfo& properties() const { return info; }
  VkPipelineStageFlags getShaderPipelineStages() const { return stages; }
  void addStatCtr(SwvkStatCounter, uint64_t v) { vk.add({ 13, v }); }
};
DAKTLIB_END_NAMESPACE_SWVK
