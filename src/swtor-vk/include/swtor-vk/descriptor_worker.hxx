/// @file descriptor_worker.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Worker thread that writes descriptor sets to descriptor memory
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_DESCRIPTOR_WORKER_HXX
#define SWVK_SWTOR_VK_DESCRIPTOR_WORKER_HXX

#include <core/config>

#include <array>
#include <cstddef>
#include <span>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <sync/signal.hxx>
#include <util/math.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Buffer descriptor update
///
/// Stores the address range and descriptor metadata for a uniform buffer update.
struct SwvkDescriptorCopyBuffer {
    VkDeviceAddress gpuAddress     = 0U;
    uint32t         size           = 0U;
    uint16t         indexInSet     = 0U;
    uint16t         descriptorType = 0U;
};

/// @brief Descriptor copy metadata
///
/// Stores info for a single descriptor set update.
struct SwvkDescriptorCopyRange {
    const SwvkDescriptorSetLayout* layout = nullptr;
    dakt::span<dakt::byte>         descriptorMemory;
    uint32t                        descriptorCount = 0U;
    uint32t                        bufferCount     = 0U;
};

/// @brief Allocated descriptor copy
///
/// The descriptor and buffer arrays to fill in. Both arrays are tightly packed.
struct SwvkDescriptorCopy {
    /// One entry per descriptor in the set. The worker fills in those of uniform buffers.
    dakt::span<const SwvkDescriptor*> descriptors;
    /// One entry per uniform buffer descriptor
    dakt::span<SwvkDescriptorCopyBuffer> buffers;
};

/// @brief Descriptor copy worker
///
/// Off-loads descriptor uploads to a worker thread using a small ring buffer. This is useful for
/// moving the API call overhead from uniform buffer updates away from the main worker thread,
/// without adding much latency to the command submission.
///
/// Only does something on devices that use descriptor heaps or descriptor buffers. All methods must
/// be called from the same thread.
class SwvkDescriptorCopyWorker {

  public:
    /// Number of descriptors that fit in a block. No single update can have more.
    static constexpr usize kDescriptorCount = 4'096U;
    /// Number of updates that fit in a block
    static constexpr usize kRangeCount      = 256U;
    /// Number of blocks in the ring buffer
    static constexpr usize kBlockCount      = 4U;

    explicit SwvkDescriptorCopyWorker(Rc<SwvkDevice> device);

    /// @brief Completes the updates that were flushed, and stops the thread
    ///
    /// Updates that were allocated after the last call to @ref getSyncHandle may be dropped.
    ~SwvkDescriptorCopyWorker();

    SwvkDescriptorCopyWorker(const SwvkDescriptorCopyWorker&)                    = delete;
    SwvkDescriptorCopyWorker(SwvkDescriptorCopyWorker&&)                         = delete;
    auto operator=(const SwvkDescriptorCopyWorker&) -> SwvkDescriptorCopyWorker& = delete;
    auto operator=(SwvkDescriptorCopyWorker&&) -> SwvkDescriptorCopyWorker&      = delete;

    /// @brief Allocates ring buffer entry for a descriptor update
    ///
    /// The returned arrays have to be filled in before the next call to any method. The layout, the
    /// memory and the descriptors have to stay valid until the update is complete.
    /// @param layout Descriptor set layout
    /// @param descriptorMemory Allocated descriptor storage, at least as large as the set
    /// @param descriptorCount Total number of descriptors
    /// @param bufferCount Number of uniform buffer descriptors, at most @p descriptorCount and
    ///                    @c kMaxNumUniformBufferSlots
    /// @returns Allocated descriptor update range
    [[nodiscard]] auto allocEntry(const SwvkDescriptorSetLayout* layout,
                                  dakt::span<dakt::byte>         descriptorMemory,
                                  uint32t                        descriptorCount,
                                  uint32t bufferCount) -> SwvkDescriptorCopy {
      Block* pBlock = &m_blocks[m_block_index];

      if (pBlock->descriptorCount
          + descriptorCount
          > kDescriptorCount
          || pBlock->rangeCount
          == kRangeCount) {
        pBlock = &flushBlock();
      }

      const SwvkDescriptorCopy Result = {
       .descriptors =
         dakt::span(pBlock->descriptors).subspan(pBlock->descriptorCount, descriptorCount),
       .buffers = dakt::span(pBlock->buffers).subspan(pBlock->bufferCount, bufferCount),
      };

      pBlock->ranges[pBlock->rangeCount] = {
       .layout           = layout,
       .descriptorMemory = descriptorMemory,
       .descriptorCount  = descriptorCount,
       .bufferCount      = bufferCount,
      };

      pBlock->descriptorCount += descriptorCount;
      pBlock->bufferCount     += bufferCount;
      pBlock->rangeCount      += 1U;
      return Result;
    }

    /// @brief Flushes pending copies and retrieves sync handle
    ///
    /// The sync point can be used to ensure that all previously recorded descriptor updates
    /// complete before submitting a command list.
    /// @returns Sync handle
    [[nodiscard]] auto getSyncHandle() -> sync::SyncPoint {
      flushBlock();
      return {m_consume_fence, m_append_fence->value()};
    }

  private:
    struct alignas(kCacheLineSize) Block {
        usize                                                   descriptorCount = 0U;
        usize                                                   bufferCount     = 0U;
        usize                                                   rangeCount      = 0U;

        dakt::array<const SwvkDescriptor*, kDescriptorCount>    descriptors     = {};
        dakt::array<SwvkDescriptorCopyBuffer, kDescriptorCount> buffers         = {};
        dakt::array<SwvkDescriptorCopyRange, kRangeCount>       ranges          = {};
    };

    /// Append value that stops the worker thread
    static constexpr uint64t        kStopValue = ~uint64t{0U};

    dakt::array<Block, kBlockCount> m_blocks;
    usize                           m_block_index = 0U;

    Rc<SwvkDevice>                  m_device;
    Rc<vk::DeviceFn>                m_vkd;

    /// Number of blocks that were handed to the worker
    Rc<sync::Fence> m_append_fence;
    /// Number of blocks that the worker is done with
    Rc<sync::Fence> m_consume_fence;

    Thread          m_thread;

    /// @brief Hands the current block to the worker, unless it is empty
    /// @returns The block to use next
    auto flushBlock() -> Block&;

    void processBlock(Block& block) const;

    void runWorker();

    /// @brief Creates descriptors for buffers, with the function of the binding model in use
    void writeBufferDescriptors(dakt::span<SwvkDescriptor>                 descriptors,
                                dakt::span<const SwvkDescriptorCopyBuffer> buffers) const;

    void writeHeapDescriptors(dakt::span<SwvkDescriptor>                 descriptors,
                              dakt::span<const SwvkDescriptorCopyBuffer> buffers) const;

    void getBufferDescriptors(dakt::span<SwvkDescriptor>                 descriptors,
                              dakt::span<const SwvkDescriptorCopyBuffer> buffers) const;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_DESCRIPTOR_WORKER_HXX
