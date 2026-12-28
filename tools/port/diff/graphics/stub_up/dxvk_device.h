// Stands in for upstream's device.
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
#include "dxvk_framebuffer.h"
#include "../util/util_env.h"
#include "../util/config/config.h"
#include "../util/sync/sync_spinlock.h"
#include "dxvk_shader.h"
namespace dxvk {
class DxvkPipelineManager;
#include "../pipelayout/source/vk.inc"
#include "vk_pipeline.inc"
struct StubProps {
  DxvkDescriptorTypeInfo getDescriptorTypeInfo(VkDescriptorType) const { return { 32, 32 }; }
  VkDeviceSize getDescriptorSetAlignment() const { return 64; } };
#define N(x) Dxvk##x
#include "device.inc"
  StubProps props;
  const StubProps& getDescriptorProperties() const { return props; }
  void addStatCtr(DxvkStatCounter, uint64_t v) { vk.add({ 13, v }); }
};
#undef N
}
#include "dxvk_pipemanager.h"
