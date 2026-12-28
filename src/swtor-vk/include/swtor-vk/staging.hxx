/// @file staging.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Linear allocator for data uploads
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_STAGING_HXX
#define SWVK_SWTOR_VK_STAGING_HXX

#include <core/config>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Staging buffer statistics
///
/// Can optionally be used to throttle resource uploads through the staging buffer.
struct SwvkStagingBufferStats {
    /// Total amount allocated since the buffer was created
    VkDeviceSize allocatedTotal          = 0U;
    /// Amount allocated since the last time the buffer was reset
    VkDeviceSize allocatedSinceLastReset = 0U;
};

/// @brief Staging buffer
///
/// Provides a simple linear staging buffer allocator for data uploads.
class SwvkStagingBuffer {

  public:
    /// @brief Creates staging buffer. Allocates no memory yet.
    /// @param device The device
    /// @param size Buffer size
    SwvkStagingBuffer(Rc<SwvkDevice> device, VkDeviceSize size);

    /// @brief Frees staging buffer
    ~SwvkStagingBuffer();

    SwvkStagingBuffer(const SwvkStagingBuffer&)                    = delete;
    SwvkStagingBuffer(SwvkStagingBuffer&&)                         = delete;
    auto operator=(const SwvkStagingBuffer&) -> SwvkStagingBuffer& = delete;
    auto operator=(SwvkStagingBuffer&&) -> SwvkStagingBuffer&      = delete;

    /// @brief Allocates staging buffer memory
    ///
    /// Tries to suballocate from existing buffer, or creates a new buffer if necessary. A slice
    /// that takes up more than half of the buffer size gets a buffer of its own.
    /// @param size Number of bytes to allocate
    /// @returns Allocated slice. It keeps its buffer alive.
    [[nodiscard]] auto alloc(VkDeviceSize size) -> SwvkBufferSlice;

    /// @brief Resets staging buffer and allocator
    void reset();

    /// @brief Retrieves allocation statistics
    /// @returns Current allocation statistics
    [[nodiscard]] auto getStatistics() const noexcept -> SwvkStagingBufferStats {
      return {
       .allocatedTotal          = m_allocation_counter,
       .allocatedSinceLastReset = m_allocation_counter - m_allocation_counter_value_on_reset,
      };
    }

  private:
    Rc<SwvkDevice> m_device;
    Rc<SwvkBuffer> m_buffer;
    VkDeviceSize   m_offset                            = 0U;
    VkDeviceSize   m_size                              = 0U;

    VkDeviceSize   m_allocation_counter                = 0U;
    VkDeviceSize   m_allocation_counter_value_on_reset = 0U;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_STAGING_HXX
