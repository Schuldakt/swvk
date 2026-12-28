// Stands in for upstream's device: only what the two sources under test use.
#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include "dxvk_pipelayout.h"
#include "dxvk_format.h"
#include "dxvk_util.h"
#include "dxvk_graphics_state.h"
#include "dxvk_stats.h"
namespace dxvk {
#include "vk.inc"
struct StubProps { DxvkDescriptorTypeInfo types[16]; VkDeviceSize alignment;
  DxvkDescriptorTypeInfo getDescriptorTypeInfo(VkDescriptorType t) const { return types[uint32_t(t)]; }
  VkDeviceSize getDescriptorSetAlignment() const { return alignment; } };
struct StubHints { bool preferDescriptorByteOffsets; };
struct StubSet { VkDescriptorSetLayout layout; };
struct StubHeap { VkDeviceSize reservedSize; };
struct StubInfo { struct { VkPhysicalDeviceProperties properties; } core; };
class DxvkDevice { public:
  StubVk vk; StubProps props; StubHints hints; StubInfo info = {}; bool heap, buffer, gpl; VkPipelineStageFlags stages;
  VkDescriptorSetLayout samplerSet, specSet; VkDeviceSize reserved;
  StubVk* vkd() { return &vk; }
  bool canUseDescriptorHeap() const { return heap; }
  bool canUseDescriptorBuffer() const { return buffer; }
  bool canUseGraphicsPipelineLibrary() const { return gpl; }
  const StubProps& getDescriptorProperties() const { return props; }
  StubHints perfHints() const { return hints; }
  const StubInfo& properties() const { return info; }
  VkPipelineStageFlags getShaderPipelineStages() const { return stages; }
  StubSet getSamplerDescriptorSet() const { return { samplerSet }; }
  VkDescriptorSetLayout getSpecDataSetLayout() const { return specSet; }
  StubHeap getSamplerDescriptorHeap() const { return { reserved }; }
  void addStatCtr(DxvkStatCounter c, uint64_t v) { vk.add({ 13, v }); }
};
class DxvkPipelineManager { public:
  virtual const DxvkDescriptorSetLayout* createDescriptorSetLayout(const DxvkDescriptorSetLayoutKey&) = 0;
  virtual const DxvkPipelineLayout* createPipelineLayout(const DxvkPipelineLayoutKey&) = 0;
};
}
