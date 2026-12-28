// Stands in for upstream's pipeline manager: layouts and the counters.
#pragma once
#include "dxvk_device.h"
namespace dxvk {
struct DxvkPipelineStats { std::atomic<uint32_t> numGraphicsPipelines = { 0u }, numGraphicsLibraries = { 0u }, numComputePipelines = { 0u }; };
class DxvkPipelineManager { public:
  DxvkPipelineStats m_stats;
  virtual const DxvkDescriptorSetLayout* createDescriptorSetLayout(const DxvkDescriptorSetLayoutKey&) = 0;
  virtual const DxvkPipelineLayout* createPipelineLayout(const DxvkPipelineLayoutKey&) = 0;
};
}
