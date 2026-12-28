/// @file descriptor_pool.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor set allocator of the legacy binding model
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_DESCRIPTOR_POOL_HXX
#define SWVK_SWTOR_VK_DESCRIPTOR_POOL_HXX

#include <core/config>

#include <span>

#include <rc/rc.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/stats.hxx>
#include <util/small_vector.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Descriptor pool
///
/// Legacy descriptor pool allocator with submission-based lifetime tracking. Sets are allocated
/// by one thread; only @ref notifyCompletion may be called from another one.
class SwvkDescriptorPool : public RcObject {

  public:
    explicit SwvkDescriptorPool(SwvkDevice* device);

    ~SwvkDescriptorPool();

    SwvkDescriptorPool(const SwvkDescriptorPool&)                    = delete;
    SwvkDescriptorPool(SwvkDescriptorPool&&)                         = delete;
    auto operator=(const SwvkDescriptorPool&) -> SwvkDescriptorPool& = delete;
    auto operator=(SwvkDescriptorPool&&) -> SwvkDescriptorPool&      = delete;

    /// @brief Allocates one or multiple descriptor sets
    /// @param trackingId Submission tracking ID
    /// @param layout Pipeline layout
    /// @param setMask Descriptor set mask
    /// @param sets Receives the descriptor sets. Indexed by set, so entries whose bit is not in
    ///        the mask are left alone.
    /// @throws SwvkError if a set cannot be allocated
    void alloc(uint64t                     trackingId,
               const SwvkPipelineLayout*   layout,
               uint32t                     setMask,
               dakt::span<VkDescriptorSet> sets);

    /// @brief Allocates a single descriptor set
    /// @param trackingId Submission tracking ID
    /// @param layout Descriptor set layout
    /// @returns The descriptor set
    /// @throws SwvkError if the set cannot be allocated
    [[nodiscard]] auto alloc(uint64t trackingId, const SwvkDescriptorSetLayout* layout)
      -> VkDescriptorSet;

    /// @brief Allocates a single descriptor set
    /// @param trackingId Submission tracking ID
    /// @param layout Vulkan descriptor set layout
    /// @returns The descriptor set
    /// @throws SwvkError if the set cannot be allocated
    [[nodiscard]] auto alloc(uint64t trackingId, VkDescriptorSetLayout layout) -> VkDescriptorSet;

    /// @brief Declares given submission ID as complete
    ///
    /// Used for tracking descriptor pool lifetimes.
    /// @param trackingId Last completed tracking ID
    void notifyCompletion(uint64t trackingId);

    /// @brief Adds the number of sets allocated since the last call to the stat counters
    /// @param counters Stat counters
    void updateStats(SwvkStatCounters& counters);

  private:
    /// Number of pools stored without a heap allocation
    static constexpr usize kEmbeddedPools = 64U;

    enum class Status : uint8t {
      kReset    = 0U, ///< Pool has no live sets and can be used
      kInUse    = 1U, ///< Sets are being allocated from the pool
      kInFlight = 2U, ///< Pool is full and waits for its last submission to complete
    };

    struct DescriptorPool {
        VkDescriptorPool pool       = VK_NULL_HANDLE;
        uint64t          trackingId = 0U;
        Status           status     = Status::kReset;
    };

    /// Copy of the pool that sets are allocated from, and its index in the list. The copy can be
    /// changed without the lock and is written back once the pool is full.
    struct CurrentPool {
        usize          index = 0U;
        DescriptorPool pool;
    };

    SwvkDevice*                                 m_device         = nullptr;

    uint64t                                     m_sets_allocated = 0U;

    Mutex                                       m_mutex;

    SmallVector<DescriptorPool, kEmbeddedPools> m_pools;
    CurrentPool                                 m_pool;

    [[nodiscard]] auto                          getNextPool() -> CurrentPool;

    [[nodiscard]] auto                          createDescriptorPool() const -> VkDescriptorPool;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_DESCRIPTOR_POOL_HXX
