// Stands in for <swtor-vk/buffer.hxx>: only what the sources under test use.
#pragma once
#include <core/config>
#include <array>
#include <cstring>
#include <map>
#include <vector>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/stats.hxx>
#include <vulkan/loader.hxx>
DAKTLIB_BEGIN_NAMESPACE_SWVK
#include "vk.inc"
struct SwvkBufferCreateInfo { VkDeviceSize size = 0; VkBufferUsageFlags usage = 0; VkPipelineStageFlags stages = 0; VkAccessFlags access = 0; VkBufferCreateFlags flags = 0; const char* debugName = nullptr; };
class SwvkBuffer;
#define N(x) Swvk##x
#include "device.inc"
#undef N
class SwvkBuffer : public RcObject { public:
  SwvkBufferCreateInfo m_info; uint64_t h;
  SwvkBuffer(StubVk& vk, const SwvkBufferCreateInfo& i, VkMemoryPropertyFlags m) : m_info(i), h(vk.buffer(i.size, i.usage, i.stages | i.access | i.flags, i.debugName, m)) { }
  SwvkBuffer(SwvkDevice* d, const SwvkBufferCreateInfo& i, SwvkMemoryAllocator&, VkMemoryPropertyFlags m) : SwvkBuffer(d->vk, i, m) { }
  const SwvkBufferCreateInfo& info() const noexcept { return m_info; }
  void* mapPtr(VkDeviceSize o) const noexcept { return (void*)((h << 32) + o); }
  SwvkResourceBufferInfo getSliceInfo() const noexcept { return getSliceInfo(0, m_info.size); }
  SwvkResourceBufferInfo getSliceInfo(VkDeviceSize o, VkDeviceSize l) const noexcept { return { VkBuffer(h), h % 7 * 4096 + o, l, mapPtr(o), (h << 40) + h % 7 * 4096 + o }; }
};
inline Rc<SwvkBuffer> SwvkDevice::createBuffer(const SwvkBufferCreateInfo& i, VkMemoryPropertyFlags m) { return makeRc<SwvkBuffer>(vk, i, m); }
DAKTLIB_END_NAMESPACE_SWVK
