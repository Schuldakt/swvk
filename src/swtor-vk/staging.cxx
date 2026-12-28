/// @file staging.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Linear allocator for data uploads
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory_report.hxx>
#include <swtor-vk/staging.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Alignment of every slice
constexpr VkDeviceSize          kSliceAlignment = 256U;

constexpr VkMemoryPropertyFlags kMemoryFlags =
  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

} // namespace

SwvkStagingBuffer::SwvkStagingBuffer(Rc<SwvkDevice> device, VkDeviceSize size)
    : m_device(dakt::move(device))
    , m_size(size) {
}

SwvkStagingBuffer::~SwvkStagingBuffer() = default;

auto SwvkStagingBuffer::alloc(VkDeviceSize size) -> SwvkBufferSlice {
  SwvkBufferCreateInfo info = {
   .size       = size,
   .usage      = VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                 | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT
                 | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
   .stages     = VK_PIPELINE_STAGE_TRANSFER_BIT
                 | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                 | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
   .access     = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT,
   .debugName  = "Staging buffer",
   .memoryKind = SwvkMemoryKind::kUpload,
  };

  const VkDeviceSize AlignedSize  = align(size, kSliceAlignment);
  m_allocation_counter           += AlignedSize;

  if (2U * AlignedSize > m_size) {
    return SwvkBufferSlice(m_device->createBuffer(info, kMemoryFlags));
  }

  if (m_offset + AlignedSize > m_size || m_buffer == nullptr) {
    info.size = m_size;

    // Free resources first if possible, in some rare situations this may help avoid a memory
    // allocation.
    m_buffer  = nullptr;
    m_buffer  = m_device->createBuffer(info, kMemoryFlags);
    m_offset  = 0U;
  }

  SwvkBufferSlice slice(m_buffer, m_offset, size);
  m_offset += AlignedSize;
  return slice;
}

void SwvkStagingBuffer::reset() {
  m_buffer                            = nullptr;
  m_offset                            = 0U;

  m_allocation_counter_value_on_reset = m_allocation_counter;
}

DAKTLIB_END_NAMESPACE_SWVK
