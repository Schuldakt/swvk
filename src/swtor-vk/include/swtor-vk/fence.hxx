/// @file fence.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Timeline semaphores that command lists wait on and signal
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_FENCE_HXX
#define SWVK_SWTOR_VK_FENCE_HXX

#include <core/config>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Fence create info
struct SwvkFenceCreateInfo {
    uint64t initialValue = 0U;
};

/// @brief Fence
///
/// Wrapper around a Vulkan timeline semaphore.
class SwvkFence : public RcObject {

  public:
    /// @throws SwvkError if the semaphore cannot be created
    SwvkFence(SwvkDevice* device, const SwvkFenceCreateInfo& info);

    ~SwvkFence();

    SwvkFence(const SwvkFence&)                    = delete;
    SwvkFence(SwvkFence&&)                         = delete;
    auto operator=(const SwvkFence&) -> SwvkFence& = delete;
    auto operator=(SwvkFence&&) -> SwvkFence&      = delete;

    /// @returns Semaphore handle
    [[nodiscard]] auto handle() const noexcept -> VkSemaphore { return m_semaphore; }

    /// @brief Retrieves current semaphore value
    /// @returns Current semaphore value, or 0 if it cannot be queried
    [[nodiscard]] auto getValue() const -> uint64t;

  private:
    Rc<vk::DeviceFn> m_vkd;
    VkSemaphore      m_semaphore = VK_NULL_HANDLE;
};

/// @brief Fence-value pair
struct SwvkFenceValuePair {
    Rc<SwvkFence> fence;
    uint64t       value = 0U;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_FENCE_HXX
