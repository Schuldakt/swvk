// Stands in for <swtor-vk/device.hxx>.
#pragma once
#include <core/config>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>
#include <config/config.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/stats.hxx>
#include <vulkan/loader.hxx>
DAKTLIB_BEGIN_NAMESPACE_SWVK
class SwvkPipelineManager;
#include "../pipelayout/source/vk.inc"
#include "vk_pipeline.inc"
#define N(x) Swvk##x
#include "device.inc"
  const SwvkDescriptorProperties* props;
  const SwvkDescriptorProperties& getDescriptorProperties() const { return *props; }
  void addStatCtr(SwvkStatCounter, uint64_t v) { vk.add({ 13, v }); }
};
#undef N
DAKTLIB_END_NAMESPACE_SWVK
