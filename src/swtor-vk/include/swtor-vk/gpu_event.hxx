/// @file gpu_event.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Events that the GPU signals, and the pool that recycles them
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_GPU_EVENT_HXX
#define SWVK_SWTOR_VK_GPU_EVENT_HXX

#include <core/config>

#include <atomic>
#include <memory>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <sync/spinlock.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
class SwvkGpuEventPool;

/// @brief Event status
///
/// Reports whether the event is in a signaled or unsignaled state.
enum class SwvkGpuEventStatus : uint8t {
  kInvalid  = 0,
  kPending  = 1,
  kSignaled = 2,
};

/// @brief Event handle
///
/// Stores the event handle itself as well as a pointer to the pool that the event was allocated
/// from.
class SwvkGpuEvent {

  public:
    /// @throws SwvkError if the event cannot be created
    explicit SwvkGpuEvent(SwvkGpuEventPool* parent);

    ~SwvkGpuEvent();

    SwvkGpuEvent(const SwvkGpuEvent&)                    = delete;
    SwvkGpuEvent(SwvkGpuEvent&&)                         = delete;
    auto operator=(const SwvkGpuEvent&) -> SwvkGpuEvent& = delete;
    auto operator=(SwvkGpuEvent&&) -> SwvkGpuEvent&      = delete;

    /// @brief Increments reference count
    DAKTLIB_ALWAYS_INLINE void incRef() noexcept { m_refs.fetch_add(1U); }

    /// @brief Decrements reference count
    ///
    /// Returns event to the pool if no further references exist for this event.
    DAKTLIB_ALWAYS_INLINE void decRef() {
      if (m_refs.fetch_sub(1U) == 1U) {
        free();
      }
    }

    /// @returns Event handle
    [[nodiscard]] auto handle() const noexcept -> VkEvent { return m_event; }

  private:
    SwvkGpuEventPool*     m_pool  = nullptr;
    VkEvent               m_event = VK_NULL_HANDLE;

    dakt::atomic<uint32t> m_refs  = {0U};

    /// @brief Hands this object back to the pool, which owns it from then on
    void free();
};

/// @brief GPU event
///
/// An event managed by the GPU which allows the application to check whether a specific command
/// has completed execution.
class SwvkEvent {
    friend class SwvkContext;

  public:
    explicit SwvkEvent(Rc<SwvkDevice> device);

    ~SwvkEvent();

    SwvkEvent(const SwvkEvent&)                    = delete;
    SwvkEvent(SwvkEvent&&)                         = delete;
    auto operator=(const SwvkEvent&) -> SwvkEvent& = delete;
    auto operator=(SwvkEvent&&) -> SwvkEvent&      = delete;

    /// @brief Increments reference count
    DAKTLIB_ALWAYS_INLINE void incRef() noexcept { m_ref_count.fetch_add(1U); }

    /// @brief Decrements reference count
    ///
    /// Frees the event as necessary.
    DAKTLIB_ALWAYS_INLINE void decRef() {
      if (m_ref_count.fetch_sub(1U) == 1U) {
        delete this;
      }
    }

    /// @brief Retrieves event status
    ///
    /// Only valid after the event has been recorded into a command buffer.
    /// @returns Event status
    [[nodiscard]] auto test() -> SwvkGpuEventStatus;

  private:
    dakt::atomic<uint32t> m_ref_count = {0U};

    sync::Spinlock        m_mutex;
    VkResult              m_status = VK_NOT_READY;

    Rc<SwvkDevice>        m_device;
    Rc<SwvkGpuEvent>      m_gpu_event;

    /// @brief Sets the Vulkan event to query and resets the status
    void assignGpuEvent(Rc<SwvkGpuEvent> event);
};

/// @brief Event pool
///
/// Thread-safe event allocator that provides a way to create and recycle Vulkan events.
class SwvkGpuEventPool {
    friend SwvkGpuEvent;

  public:
    explicit SwvkGpuEventPool(const SwvkDevice* device);

    ~SwvkGpuEventPool();

    SwvkGpuEventPool(const SwvkGpuEventPool&)                    = delete;
    SwvkGpuEventPool(SwvkGpuEventPool&&)                         = delete;
    auto operator=(const SwvkGpuEventPool&) -> SwvkGpuEventPool& = delete;
    auto operator=(SwvkGpuEventPool&&) -> SwvkGpuEventPool&      = delete;

    /// @brief Allocates an event
    ///
    /// Either returns a recycled event, or creates a new one if necessary. The event is reset.
    /// @returns An event handle
    [[nodiscard]] auto allocEvent() -> Rc<SwvkGpuEvent>;

    /// @brief Recycles an event
    /// @param event Event object to free
    void freeEvent(dakt::unique_ptr<SwvkGpuEvent> event);

  private:
    // Destroying an event uses the loader of its pool, so the loader has to be declared first
    Rc<vk::DeviceFn>                             m_vkd;

    Mutex                                        m_mutex;
    dakt::vector<dakt::unique_ptr<SwvkGpuEvent>> m_free_events;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_GPU_EVENT_HXX
