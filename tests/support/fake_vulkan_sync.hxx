/// @file fake_vulkan_sync.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Semaphores and events for the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_SYNC_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_SYNC_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

#include <support/fake_vulkan.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// Usage: call install() once before the first device is created. Every semaphore and event is then
// found in state(), in the order of creation. A test plays the GPU by changing Semaphore::value and
// Event::status. The fake takes no locks.
namespace test::fake::sync {

/// @brief A semaphore. Its address is the Vulkan handle, as for all objects here.
struct Semaphore {
    /// Device it was created on
    VkDevice               device = VK_NULL_HANDLE;
    VkSemaphoreCreateFlags flags  = 0U;
    /// Binary unless the create info says otherwise, as in Vulkan
    VkSemaphoreType type          = VK_SEMAPHORE_TYPE_BINARY;
    uint64t         initialValue  = 0U;
    /// Types of the structures in the @c pNext chain of the create info
    dakt::vector<VkStructureType> chain;

    /// Current counter value. Starts at @ref initialValue.
    uint64t value        = 0U;
    int     destroyCalls = 0;
};

/// @brief An event
struct Event {
    /// Device it was created on
    VkDevice           device = VK_NULL_HANDLE;
    VkEventCreateFlags flags  = 0U;

    /// Returned by @c vkGetEventStatus: @c VK_EVENT_SET, @c VK_EVENT_RESET or an error.
    /// @c vkResetEvent sets it to @c VK_EVENT_RESET.
    VkResult status           = VK_EVENT_RESET;
    int      statusCalls      = 0;
    int      resetCalls       = 0;
    int      destroyCalls     = 0;
};

/// @brief Numbers of upcoming calls that fail, for each function that can. They count down.
///
/// To fail @c vkGetEventStatus, set @ref Event::status to an error.
struct Failures {
    int createSemaphore = 0;
    int getCounterValue = 0;
    int createEvent     = 0;
};

/// @brief What the functions were asked to do, and how they behave
///
/// Objects are listed in the order of their creation, including destroyed ones.
struct State {
    dakt::vector<dakt::unique_ptr<Semaphore>> semaphores;
    dakt::vector<dakt::unique_ptr<Event>>     events;

    Failures                                  failures;
    /// Calls with an object that was already destroyed or belongs to another device
    int invalidCalls = 0;
};

/// @returns The one state of the test. Assign a new object to it to start over.
inline auto state() -> State& {
  static State instance;
  return instance;
}

/// @returns The fake object behind a Vulkan handle
[[nodiscard]] inline auto fromHandle(VkSemaphore handle) noexcept -> Semaphore& {
  return *static_cast<Semaphore*>(static_cast<void*>(handle));
}

/// @returns The fake object behind a Vulkan handle
[[nodiscard]] inline auto fromHandle(VkEvent handle) noexcept -> Event& {
  return *static_cast<Event*>(static_cast<void*>(handle));
}

/// @returns The number of semaphores that are not destroyed
[[nodiscard]] inline auto liveSemaphores() -> usize {
  return static_cast<usize>(dakt::ranges::count_if(
    state().semaphores, [](const auto& item) -> bool { return item->destroyCalls == 0; }));
}

/// @returns The number of events that are not destroyed
[[nodiscard]] inline auto liveEvents() -> usize {
  return static_cast<usize>(dakt::ranges::count_if(
    state().events, [](const auto& item) -> bool { return item->destroyCalls == 0; }));
}

namespace detail {

/// @returns Whether this call fails
[[nodiscard]] inline auto takeFailure(int& count) noexcept -> bool {
  if (count == 0) {
    return false;
  }

  count -= 1;
  return true;
}

/// @brief Counts the call as invalid if @p object cannot be used on @p device
template <typename T> void validate(VkDevice device, const T& object) {
  if (object.device != device || object.destroyCalls != 0) {
    state().invalidCalls += 1;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL createSemaphore(VkDevice                     device,
                                                  const VkSemaphoreCreateInfo* info,
                                                  const VkAllocationCallbacks* /*allocator*/,
                                                  VkSemaphore* out) -> VkResult {
  if (takeFailure(state().failures.createSemaphore)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  Semaphore& semaphore = *state().semaphores.emplace_back(dakt::make_unique<Semaphore>());
  semaphore.device     = device;
  semaphore.flags      = info->flags;

  vk::iterChain(info->pNext, [&semaphore](const VkBaseInStructure* item) -> void {
    semaphore.chain.push_back(item->sType);

    if (item->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO) {
      const auto* pType =
        static_cast<const VkSemaphoreTypeCreateInfo*>(static_cast<const void*>(item));
      semaphore.type         = pType->semaphoreType;
      semaphore.initialValue = pType->initialValue;
      semaphore.value        = pType->initialValue;
    }
  });

  *out = static_cast<VkSemaphore>(static_cast<void*>(&semaphore));
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroySemaphore(VkDevice    device,
                                                   VkSemaphore handle,
                                                   const VkAllocationCallbacks* /*allocator*/) {
  if (handle != VK_NULL_HANDLE) {
    validate(device, fromHandle(handle));
    fromHandle(handle).destroyCalls += 1;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL getSemaphoreCounterValue(VkDevice    device,
                                                           VkSemaphore handle,
                                                           uint64t*    value) -> VkResult {
  validate(device, fromHandle(handle));

  if (takeFailure(state().failures.getCounterValue)) {
    return VK_ERROR_DEVICE_LOST;
  }

  *value = fromHandle(handle).value;
  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL createEvent(VkDevice                 device,
                                              const VkEventCreateInfo* info,
                                              const VkAllocationCallbacks* /*allocator*/,
                                              VkEvent* out) -> VkResult {
  if (takeFailure(state().failures.createEvent)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  Event& event = *state().events.emplace_back(dakt::make_unique<Event>());
  event.device = device;
  event.flags  = info->flags;

  *out         = static_cast<VkEvent>(static_cast<void*>(&event));
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyEvent(VkDevice device,
                                               VkEvent  handle,
                                               const VkAllocationCallbacks* /*allocator*/) {
  if (handle != VK_NULL_HANDLE) {
    validate(device, fromHandle(handle));
    fromHandle(handle).destroyCalls += 1;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL getEventStatus(VkDevice device, VkEvent handle) -> VkResult {
  Event& event = fromHandle(handle);
  validate(device, event);

  event.statusCalls += 1;
  return event.status;
}

VKAPI_ATTR inline auto VKAPI_CALL resetEvent(VkDevice device, VkEvent handle) -> VkResult {
  Event& event = fromHandle(handle);
  validate(device, event);

  event.resetCalls += 1;
  event.status      = VK_EVENT_RESET;
  return VK_SUCCESS;
}

} // namespace detail

/// @brief Adds the device-level functions to the fake driver. Call once per test program.
inline void install() {
  using util::functionCast;

  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkCreateSemaphore", functionCast<PFN_vkVoidFunction>(&detail::createSemaphore)},
    {"vkDestroySemaphore", functionCast<PFN_vkVoidFunction>(&detail::destroySemaphore)},
    {"vkGetSemaphoreCounterValue", functionCast<PFN_vkVoidFunction>(&detail::getSemaphoreCounterValue)},
    {"vkCreateEvent", functionCast<PFN_vkVoidFunction>(&detail::createEvent)},
    {"vkDestroyEvent", functionCast<PFN_vkVoidFunction>(&detail::destroyEvent)},
    {"vkGetEventStatus", functionCast<PFN_vkVoidFunction>(&detail::getEventStatus)},
    {"vkResetEvent", functionCast<PFN_vkVoidFunction>(&detail::resetEvent)},
  }));
  // clang-format on
}

} // namespace test::fake::sync

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_SYNC_HXX
