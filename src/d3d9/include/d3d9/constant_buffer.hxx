/// @file constant_buffer.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Buffers that the device writes the constants of each draw to
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_CONSTANT_BUFFER_HXX
#define SWVK_D3D9_CONSTANT_BUFFER_HXX

#include <core/config>

#include <cstddef>
#include <span>

#include <d3d9/shader_resource_mapping.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class D3D9DeviceEx;

/// @brief Constant buffer
///
/// Hands out one piece of a buffer after the other, and binds it to the slot that the buffer is
/// for. At the end it starts again with new memory, since the GPU may still read the old one.
class D3D9ConstantBuffer {

  public:
    /// @param device The device, which owns this object
    /// @param index What the buffer is for
    D3D9ConstantBuffer(D3D9DeviceEx& device, D3D9ConstantBufferIndex index);

    ~D3D9ConstantBuffer()                                            = default;

    // Belongs to one binding slot of one device
    D3D9ConstantBuffer(const D3D9ConstantBuffer&)                    = delete;
    D3D9ConstantBuffer(D3D9ConstantBuffer&&)                         = delete;
    auto operator=(const D3D9ConstantBuffer&) -> D3D9ConstantBuffer& = delete;
    auto operator=(D3D9ConstantBuffer&&) -> D3D9ConstantBuffer&      = delete;

    /// @brief Queries alignment
    ///
    /// Useful to pad copies with initialized data.
    /// @returns Data alignment
    [[nodiscard]] auto getAlignment() const noexcept -> VkDeviceSize { return m_align; }

    /// @brief Allocates a given amount of memory, and binds it
    ///
    /// All data has to be written before the next command is recorded, otherwise the GPU may read
    /// stale data.
    /// @param size Number of bytes to allocate
    /// @returns The memory. Its size is a multiple of the alignment.
    [[nodiscard]] auto alloc(VkDeviceSize size) -> dakt::span<dakt::byte>;

    /// @brief Allocates typed data
    /// @tparam T Type of the data. It is written to as it is, without a constructor.
    /// @param count Number of items to allocate
    template <typename T> [[nodiscard]] auto allocTyped(usize count) -> dakt::span<T> {
      const dakt::span<dakt::byte> Memory = alloc(count * sizeof(T));
      return {static_cast<T*>(static_cast<void*>(Memory.data())), count};
    }

    /// @brief Resets current stream command
    ///
    /// This @e must unconditionally be called when the device's current CS chunk gets submitted to
    /// the worker to avoid accessing stale data.
    void resetStreamCommand() noexcept { m_stream_command = nullptr; }

  private:
    /// @brief The range that a recorded upload copies. Grows until the chunk is submitted.
    struct StreamCommand {
        VkDeviceSize offset = 0U;
        VkDeviceSize size   = 0U;
    };

    D3D9DeviceEx*           m_device;

    D3D9ConstantBufferIndex m_index;
    VkDeviceSize            m_size;
    VkBufferUsageFlags      m_usage;
    VkShaderStageFlags      m_stages;
    VkDeviceSize            m_align;
    VkMemoryPropertyFlags   m_memory_type;
    VkDeviceSize            m_offset = 0U;
    /// Whether the GPU reads a copy in its own memory
    bool           m_use_dma;

    Rc<SwvkBuffer> m_cpu_buffer;
    Rc<SwvkBuffer> m_gpu_buffer;

    /// The memory that is written to. The buffer only gets it when the CS thread is there.
    Rc<SwvkResourceAllocation> m_cpu_slice;

    /// In the current CS chunk, null if it has no upload yet
    StreamCommand* m_stream_command = nullptr;

    void           createBuffer();

    /// @brief Starts again at the beginning of the buffer, with new memory
    void discard(VkDeviceSize size);

    /// @brief Copies a range to the memory of the GPU, if it has its own
    /// @param offset First byte
    /// @param size Number of bytes
    /// @param discard Whether the copy needs new memory as well
    void setupStreamCommand(VkDeviceSize offset, VkDeviceSize size, bool discard);
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_CONSTANT_BUFFER_HXX
