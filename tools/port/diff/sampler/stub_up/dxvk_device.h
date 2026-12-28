// Stands in for upstream's device: only what the sources under test use.
#pragma once
#include "dxvk_buffer.h"
#include "dxvk_descriptor_info.h"
#include "dxvk_device_info.h"
#include "dxvk_format.h"
#include "dxvk_stats.h"
namespace dxvk {
#define N(x) Dxvk##x
#include "device.inc"
#undef N
inline Rc<DxvkBuffer> DxvkDevice::createBuffer(const DxvkBufferCreateInfo& i, VkMemoryPropertyFlags m) { return new DxvkBuffer(vk, i, m); }
}
