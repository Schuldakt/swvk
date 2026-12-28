// Stands in for upstream's buffer: only what the sources under test use.
#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include "dxvk_include.h"
namespace dxvk {
#include "vk.inc"
struct DxvkResourceBufferInfo { VkBuffer buffer = VK_NULL_HANDLE; VkDeviceSize offset = 0; VkDeviceSize size = 0; void* mapPtr = nullptr; VkDeviceSize gpuAddress = 0; };
struct DxvkBufferCreateInfo { VkDeviceSize size = 0; VkBufferUsageFlags usage = 0; VkPipelineStageFlags stages = 0; VkAccessFlags access = 0; VkBufferCreateFlags flags = 0; const char* debugName = nullptr; };
class DxvkBuffer : public RcObject { public:
  DxvkBufferCreateInfo m_info; uint64_t h;
  DxvkBuffer(StubVk& vk, const DxvkBufferCreateInfo& i, VkMemoryPropertyFlags m) : m_info(i), h(vk.buffer(i.size, i.usage, i.stages | i.access | i.flags, i.debugName, m)) { }
  const DxvkBufferCreateInfo& info() const { return m_info; }
  void* mapPtr(VkDeviceSize o) const { return (void*)((h << 32) + o); }
  DxvkResourceBufferInfo getSliceInfo() const { return getSliceInfo(0, m_info.size); }
  DxvkResourceBufferInfo getSliceInfo(VkDeviceSize o, VkDeviceSize l) const { return { VkBuffer(h), h % 7 * 4096 + o, l, mapPtr(o), (h << 40) + h % 7 * 4096 + o }; }
};
}
