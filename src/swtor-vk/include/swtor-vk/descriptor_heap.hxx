/// @file descriptor_heap.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor memory for resources, used with descriptor heaps and descriptor buffers
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_DESCRIPTOR_HEAP_HXX
#define SWVK_SWTOR_VK_DESCRIPTOR_HEAP_HXX

#include <core/config>

#include <atomic>
#include <iterator>
#include <list>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
class SwvkResourceDescriptorHeap;

/// @brief Descriptor heap binding info
///
/// Stores buffer properties for the purpose of binding the descriptor heap.
struct SwvkDescriptorHeapBindingInfo {
    VkBuffer        buffer       = VK_NULL_HANDLE;
    VkDeviceAddress gpuAddress   = 0U;
    VkDeviceSize    reservedSize = 0U;
    VkDeviceSize    bufferSize   = 0U;
};

/// @brief Resource descriptor range
///
/// Provides a reference-counted descriptor range that is suballocated from a larger buffer. The
/// intention is that each range provides a linear allocator to allocate descriptors from, and each
/// buffer serves as a ring buffer that can be bound with the same base address.
///
/// Ranges are owned by their heap. A range that is in use keeps the heap alive.
class SwvkResourceDescriptorRange {
    friend class SwvkResourceDescriptorHeap;

  public:
    /// @param heap The heap that owns the range
    /// @param gpuBuffer Buffer that the range is a part of, not null
    /// @param rangeSize Size of every range in the buffer, in bytes
    /// @param rangeIndex Index of this range in the buffer
    /// @param reservedSize Bytes at the start of the buffer that are reserved for the driver
    SwvkResourceDescriptorRange(SwvkResourceDescriptorHeap* heap,
                                Rc<SwvkBuffer>              gpuBuffer,
                                VkDeviceSize                rangeSize,
                                VkDeviceSize                rangeIndex,
                                VkDeviceSize                reservedSize) noexcept;

    ~SwvkResourceDescriptorRange()                                                     = default;

    SwvkResourceDescriptorRange(const SwvkResourceDescriptorRange&)                    = delete;
    SwvkResourceDescriptorRange(SwvkResourceDescriptorRange&&)                         = delete;
    auto operator=(const SwvkResourceDescriptorRange&) -> SwvkResourceDescriptorRange& = delete;
    auto operator=(SwvkResourceDescriptorRange&&) -> SwvkResourceDescriptorRange&      = delete;

    /// @brief Increments the reference count. The first reference takes one to the heap.
    void incRef() noexcept;

    /// @brief Decrements the reference count
    ///
    /// Dropping the last reference makes the range available again and releases the heap, which
    /// may destroy both.
    void decRef();

    /// @brief Checks whether any live references to this range exist
    ///
    /// Live references consider both CPU-side usage as well as GPU usage tracking. If this returns
    /// @c false for any given range, that range is guaranteed to be safe to use for allocations.
    /// @returns @c true if the descriptor range is in use
    [[nodiscard]] auto isInUse() const noexcept -> bool { return m_use_count.load() != 0U; }

    /// @brief Queries current allocation offset
    ///
    /// Primarily useful for statistics.
    /// @returns Current allocation offset
    [[nodiscard]] auto getAllocationOffset() const noexcept -> VkDeviceSize {
      return m_allocation_offset;
    }

    /// @brief Queries descriptor heap info
    ///
    /// Returns the base address of the descriptor heap rather than the address of the specific
    /// slice. This is done to only bind each buffer once.
    /// @returns Buffer slice for descriptor heap binding
    [[nodiscard]] auto getHeapInfo() const noexcept -> SwvkDescriptorHeapBindingInfo {
      return SwvkDescriptorHeapBindingInfo{
       .buffer       = m_range_info.buffer,
       .gpuAddress   = m_range_info.gpuAddress - m_range_info.offset,
       .reservedSize = m_reserved_size,
       .bufferSize   = m_buffer_size,
      };
    }

    /// @brief Queries underlying buffer ranges
    /// @returns Buffer slice covered by the range
    [[nodiscard]] auto getRangeInfo() const noexcept -> SwvkResourceBufferInfo {
      return m_gpu_buffer->getSliceInfo(m_range_offset, m_range_size);
    }

    /// @brief Checks whether the range can service an allocation
    ///
    /// Use this to test in advance whether this range has enough space for descriptor sets with a
    /// combined size less than or equal to @p size. If this returns @c true, such allocations are
    /// guaranteed to succeed, otherwise a new range must be allocated from the heap.
    /// @param size Maximum size of sets to allocate
    /// @returns @c true if there is enough space, @c false otherwise
    [[nodiscard]] auto testAllocation(VkDeviceSize size) const noexcept -> bool {
      return m_allocation_offset + size <= m_range_size;
    }

    /// @brief Allocates descriptor memory from the range
    ///
    /// Must only be used after verifying that the range has enough memory left to service the
    /// allocation.
    /// @param size Size of the set to allocate. Must be a multiple of the maximum required
    ///             descriptor set alignment.
    /// @returns Properties of the allocated buffer slice
    [[nodiscard]] auto alloc(VkDeviceSize size) noexcept -> SwvkResourceBufferInfo {
      const VkDeviceSize Offset  = m_allocation_offset;
      m_allocation_offset       += size;

      return SwvkResourceBufferInfo{
       .buffer = m_range_info.buffer,
       .offset = m_range_info.offset + Offset,
       .size   = size,
       .mapPtr = dakt::next(static_cast<char*>(m_range_info.mapPtr), static_cast<ptrdifft>(Offset)),
       .gpuAddress = m_range_info.gpuAddress + Offset,
      };
    }

  private:
    SwvkResourceDescriptorHeap* m_heap      = nullptr;

    dakt::atomic<uint32t>       m_use_count = {0U};

    Rc<SwvkBuffer>              m_gpu_buffer;

    VkDeviceSize                m_range_offset      = 0U;
    VkDeviceSize                m_range_size        = 0U;

    VkDeviceSize                m_allocation_offset = 0U;

    VkDeviceSize                m_reserved_size     = 0U;
    VkDeviceSize                m_buffer_size       = 0U;

    SwvkResourceBufferInfo      m_range_info;

    void                        reset() noexcept { m_allocation_offset = 0U; }
};

/// @brief Resource descriptor heap
///
/// Manages descriptor memory for view and buffer descriptors. Only for devices that use descriptor
/// heaps or descriptor buffers. Create it with @c makeRc.
class SwvkResourceDescriptorHeap : public RcObject {

  public:
    /// @param device The device. Has to outlive the heap.
    explicit SwvkResourceDescriptorHeap(SwvkDevice* device);

    ~SwvkResourceDescriptorHeap()                                                    = default;

    SwvkResourceDescriptorHeap(const SwvkResourceDescriptorHeap&)                    = delete;
    SwvkResourceDescriptorHeap(SwvkResourceDescriptorHeap&&)                         = delete;
    auto operator=(const SwvkResourceDescriptorHeap&) -> SwvkResourceDescriptorHeap& = delete;
    auto operator=(SwvkResourceDescriptorHeap&&) -> SwvkResourceDescriptorHeap&      = delete;

    /// @brief Retrieves current descriptor range
    ///
    /// This will always be the most recently allocated range. It is not guaranteed to be empty or
    /// be able to service any allocations.
    /// @returns Current descriptor range
    [[nodiscard]] auto getRange() -> Rc<SwvkResourceDescriptorRange> {
      if (m_current_range == nullptr) [[unlikely]] {
        m_current_range = addRanges();
      }

      return Rc<SwvkResourceDescriptorRange>(m_current_range);
    }

    /// @brief Allocates a new descriptor range
    ///
    /// Returns an empty and unused descriptor range. Subsequent calls to @ref getRange will return
    /// the same range. If the base address of the underlying descriptor heap changes, it must be
    /// bound to the command list.
    /// @returns Newly allocated descriptor range
    [[nodiscard]] auto allocRange() -> Rc<SwvkResourceDescriptorRange>;

  private:
    SwvkDevice*                             m_device        = nullptr;

    VkDeviceSize                            m_reserved_size = 0U;

    dakt::list<SwvkResourceDescriptorRange> m_ranges;

    SwvkResourceDescriptorRange*            m_current_range = nullptr;

    /// @returns The first range of a new buffer
    [[nodiscard]] auto addRanges() -> SwvkResourceDescriptorRange*;

    [[nodiscard]] auto createBuffer(VkDeviceSize baseSize) -> Rc<SwvkBuffer>;
};

inline void SwvkResourceDescriptorRange::incRef() noexcept {
  if (m_use_count.fetch_add(1U) == 0U) {
    m_heap->incRef();
  }
}

inline void SwvkResourceDescriptorRange::decRef() {
  if (m_use_count.fetch_sub(1U) == 1U) {
    // Takes over the reference from incRef(). This range is gone if it was the last one.
    const auto Release = Rc<SwvkResourceDescriptorHeap>::unsafeCreate(m_heap);
  }
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_DESCRIPTOR_HEAP_HXX
