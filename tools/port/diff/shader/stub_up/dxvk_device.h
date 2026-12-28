// Stands in for upstream's device: only what the sources under test use.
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
#include "dxvk_device_info.h"
#include "dxvk_pipelayout.h"
#include "dxvk_format.h"
#include "dxvk_util.h"
#include "dxvk_graphics_state.h"
#include "dxvk_stats.h"
#include "../util/util_env.h"
namespace dxvk {
#include "../pipelayout/source/vk.inc"
#include "vk_pipeline.inc"
struct StubProps {
  DxvkDescriptorTypeInfo getDescriptorTypeInfo(VkDescriptorType) const { return { 32, 32 }; }
  VkDeviceSize getDescriptorSetAlignment() const { return 64; } };
struct StubHints { bool preferDescriptorByteOffsets; };
struct StubSet { VkDescriptorSetLayout layout; };
struct StubHeap { VkDeviceSize reservedSize; };
struct StubInfo { struct { VkPhysicalDeviceProperties properties; } core; };
class DxvkDevice { public:
  ShaderVk vk; StubProps props; StubHints hints; StubInfo info = {}; DxvkDeviceFeatures feat = {}; bool heap, buffer, gpl, locations, track; VkPipelineStageFlags stages;
  VkDescriptorSetLayout samplerSet, specSet; VkDeviceSize reserved;
  ShaderVk* vkd() const { return const_cast<ShaderVk*>(&vk); }
  bool canUseDescriptorHeap() const { return heap; }
  bool canUseDescriptorBuffer() const { return buffer; }
  bool canUseGraphicsPipelineLibrary() const { return gpl; }
  bool canUseSampleLocations(VkSampleCountFlags n) const { return locations && !n; }
  bool mustTrackPipelineLifetime() const { return track; }
  const DxvkDeviceFeatures& features() const { return feat; }
  const StubProps& getDescriptorProperties() const { return props; }
  StubHints perfHints() const { return hints; }
  const StubInfo& properties() const { return info; }
  VkPipelineStageFlags getShaderPipelineStages() const { return stages; }
  StubSet getSamplerDescriptorSet() const { return { samplerSet }; }
  VkDescriptorSetLayout getSpecDataSetLayout() const { return specSet; }
  StubHeap getSamplerDescriptorHeap() const { return { reserved }; }
  void addStatCtr(DxvkStatCounter, uint64_t v) { vk.add({ 13, v }); }
};
}
#include "dxvk_pipemanager.h"
