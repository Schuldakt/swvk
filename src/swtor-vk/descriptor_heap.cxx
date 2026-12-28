/// @file descriptor_heap.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor memory for resources, used with descriptor heaps and descriptor buffers
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/stats.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Use a fixed heap size regardless of descriptor size. This avoids creating unnecessarily large
/// buffers in simple apps on devices that have pathologically large descriptors.
constexpr VkDeviceSize kMaxHeapSize = VkDeviceSize{8U} << 20U;

/// Number of ranges per buffer
constexpr uint32t kSliceCount       = 8U;

/// Shift that converts bytes to kilobytes for the log
constexpr uint32t kKilobyteShift    = 10U;

} // namespace

SwvkResourceDescriptorRange::SwvkResourceDescriptorRange(SwvkResourceDescriptorHeap* heap,
                                                         Rc<SwvkBuffer>              gpuBuffer,
                                                         VkDeviceSize                rangeSize,
                                                         VkDeviceSize                rangeIndex,
                                                         VkDeviceSize reservedSize) noexcept
    : m_heap(heap)
    , m_gpu_buffer(dakt::move(gpuBuffer))
    , m_range_offset((rangeSize * rangeIndex) + reservedSize)
    , m_range_size(rangeSize)
    , m_reserved_size(reservedSize)
    , m_buffer_size(m_gpu_buffer->info().size)
    , m_range_info(m_gpu_buffer->getSliceInfo(m_range_offset, m_range_size)) {
}

SwvkResourceDescriptorHeap::SwvkResourceDescriptorHeap(SwvkDevice* device)
    : m_device(device)
    , m_reserved_size(device->canUseDescriptorHeap()
                        ? device->properties().extDescriptorHeap.minResourceHeapReservedRange
                        : 0U) {
}

auto SwvkResourceDescriptorHeap::allocRange() -> Rc<SwvkResourceDescriptorRange> {
  VkDeviceAddress baseAddress = 0U;

  if (m_current_range != nullptr) [[likely]] {
    baseAddress = m_current_range->getHeapInfo().gpuAddress;
  }

  // Check if there are any existing ranges not in use, and prioritize a range with the same base
  // address as the current one.
  SwvkResourceDescriptorRange* pNewRange = nullptr;

  for (SwvkResourceDescriptorRange& range : m_ranges) {
    if (!range.isInUse()) {
      pNewRange = &range;

      if (range.getHeapInfo().gpuAddress == baseAddress) {
        break;
      }
    }
  }

  // If there is no unused range, allocate a new one.
  if (pNewRange == nullptr) {
    pNewRange = addRanges();
  }

  pNewRange->reset();

  m_current_range = pNewRange;
  return Rc<SwvkResourceDescriptorRange>(pNewRange);
}

auto SwvkResourceDescriptorHeap::addRanges() -> SwvkResourceDescriptorRange* {
  // Check selected heap size against device capabilities. If the device gives us indices in place
  // of real descriptors, we might only get a smaller maximum supported size as well.
  VkDeviceSize       deviceHeapSize = kMaxHeapSize;
  const VkDeviceSize SetAlignment = m_device->getDescriptorProperties().getDescriptorSetAlignment();

  if (m_device->canUseDescriptorHeap()) {
    const auto& properties = m_device->properties().extDescriptorHeap;
    deviceHeapSize         = dakt::min(
      deviceHeapSize, properties.maxResourceHeapSize - properties.minResourceHeapReservedRange);
  }

  if (m_device->canUseDescriptorBuffer()) {
    deviceHeapSize = dakt::min(
      deviceHeapSize, m_device->properties().extDescriptorBuffer.maxResourceDescriptorBufferRange);
  }

  // Ensure that the selected slice size meets all alignment requirements.
  const VkDeviceSize SliceSize        = (deviceHeapSize / kSliceCount) & ~(SetAlignment - 1U);

  // Create buffer and add ranges all using one slice of that new buffer
  const Rc<SwvkBuffer>         Buffer = createBuffer(SliceSize * kSliceCount);

  SwvkResourceDescriptorRange* pFirst = nullptr;

  for (uint32t i = 0U; i < kSliceCount; i++) {
    SwvkResourceDescriptorRange& range =
      m_ranges.emplace_back(this, Buffer, SliceSize, i, m_reserved_size);

    if (pFirst == nullptr) {
      pFirst = &range;
    }
  }

  return pFirst;
}

auto SwvkResourceDescriptorHeap::createBuffer(VkDeviceSize baseSize) -> Rc<SwvkBuffer> {
  constexpr VkMemoryPropertyFlags kMemoryFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
                                                 | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                 | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

  SwvkBufferCreateInfo            info;
  info.size      = baseSize + m_reserved_size;
  info.usage     = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  info.debugName = "Resource heap";

  if (m_device->canUseDescriptorHeap()) {
    info.usage |= VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT;
  }

  if (m_device->canUseDescriptorBuffer()) {
    info.usage |= VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;
  }

  Logger::info(
    str::format("Creating resource descriptor heap (", info.size >> kKilobyteShift, " kB)"));

  m_device->addStatCtr(SwvkStatCounter::kDescriptorHeapSize, info.size);
  m_device->addStatCtr(SwvkStatCounter::kDescriptorHeapCount, 1U);
  return m_device->createBuffer(info, kMemoryFlags);
}

DAKTLIB_END_NAMESPACE_SWVK
