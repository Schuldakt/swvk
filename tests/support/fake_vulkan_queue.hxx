/// @file fake_vulkan_queue.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Queues that several threads use, for the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_QUEUE_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_QUEUE_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <rc/rc_ptr.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_hang.hxx>
#include <support/fake_vulkan_presenter.hxx>
#include <support/fake_vulkan_sync.hxx>
#include <swtor-vk/device.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// Usage: call install() once, and nothing else's install(): it brings in the command, presenter and
// hang fakes and joins them, so that one device can submit command lists and present images. Create
// devices with createDevice(), or with createHangDevice() for hang debugging.
//
// The functions of this header may be called by several threads. Set results before a device is
// used, or through the functions below, which lock.
namespace test::fake::queue {

/// @brief What the functions were asked to do, and how they behave
struct State {
    /// "submit", "present" and "idle" in the order of the calls, and what the test adds
    dakt::vector<dakt::string> log;

    /// While set, the GPU makes no progress: waits for semaphores or the device do not return
    bool held           = false;
    /// Result of waits for semaphores that do not time out
    VkResult waitResult = VK_SUCCESS;
    /// Results of the next semaphore creations. When they are used up, calls succeed.
    dakt::vector<VkResult> semaphoreResults;
    /// Calls to @c vkGetQueueCheckpointDataNV, which only a hang report makes
    int checkpointQueries = 0;
    /// Waits for semaphores that ran into their timeout
    int timeouts          = 0;
    /// Uses of a queue by two threads at once, and other mistakes
    int errors            = 0;
};

namespace detail {

/// @brief The state and what protects it, which is never reset
struct Shared {
    Mutex             mutex;
    ConditionVariable cond;
    State             state;
    dakt::atomic<int> queueUsers = {0};
};

inline auto shared() -> Shared& {
  static Shared instance;
  return instance;
}

/// @brief Uses a queue, and notices if another thread does so as well
template <typename Fn> auto useQueue(dakt::string_view what, const Fn& fn) -> VkResult {
  Shared&    all    = shared();
  const bool bAlone = all.queueUsers.fetch_add(1) == 0;

  // Gives other threads a chance to get here
  this_thread::yield();

  {
    const dakt::scoped_lock Lock(all.mutex);
    all.state.log.emplace_back(what);
    all.state.errors += bAlone ? 0 : 1;
  }

  const VkResult Status = fn();
  all.queueUsers.fetch_sub(1);
  return Status;
}

VKAPI_ATTR inline auto VKAPI_CALL queueSubmit(VkQueue              queue,
                                              uint32t              count,
                                              const VkSubmitInfo2* info,
                                              VkFence              fence) -> VkResult {
  return useQueue("submit", [queue, count, info, fence]() -> VkResult {
    const dakt::scoped_lock Lock(shared().mutex);
    return cmd::detail::queueSubmit(queue, count, info, fence);
  });
}

VKAPI_ATTR inline auto VKAPI_CALL queuePresent(VkQueue queue, const VkPresentInfoKHR* info)
  -> VkResult {
  return useQueue("present", [queue, info]() -> VkResult {
    return presenter::detail::queuePresent(queue, info);
  });
}

VKAPI_ATTR inline auto VKAPI_CALL deviceWaitIdle(VkDevice device) -> VkResult {
  return useQueue("idle", [device]() -> VkResult {
    ConditionVariable::Lock lock(shared().mutex);
    shared().cond.wait(lock, []() -> bool { return !shared().state.held; });
    return fake::detail::deviceWaitIdle(device);
  });
}

VKAPI_ATTR inline auto VKAPI_CALL waitSemaphores(VkDevice                   device,
                                                 const VkSemaphoreWaitInfo* info,
                                                 uint64t                    timeout) -> VkResult {
  const auto              IsReady = []() -> bool { return !shared().state.held; };

  ConditionVariable::Lock lock(shared().mutex);

  if (timeout == dakt::numeric_limits<uint64t>::max()) {
    shared().cond.wait(lock, IsReady);
  } else if (!shared().cond.waitFor(
               lock, dakt::chrono::nanoseconds(static_cast<int64t>(timeout)), IsReady)) {
    shared().state.timeouts += 1;
    return VK_TIMEOUT;
  }

  if (shared().state.waitResult != VK_SUCCESS) {
    return shared().state.waitResult;
  }

  // A submission is complete right away, so nobody may wait for a value that is still to come
  const VkResult Status  = cmd::detail::waitSemaphores(device, info, timeout);
  shared().state.errors += Status == VK_SUCCESS ? 0 : 1;
  return Status;
}

VKAPI_ATTR inline void VKAPI_CALL getQueueCheckpointData(VkQueue             queue,
                                                         uint32t*            count,
                                                         VkCheckpointDataNV* out) {
  const dakt::scoped_lock Lock(shared().mutex);
  shared().state.checkpointQueries += 1;
  hang::detail::getQueueCheckpointData(queue, count, out);
}

VKAPI_ATTR inline auto VKAPI_CALL createCommandPool(VkDevice                       device,
                                                    const VkCommandPoolCreateInfo* info,
                                                    const VkAllocationCallbacks*   allocator,
                                                    VkCommandPool* out) -> VkResult {
  const dakt::scoped_lock Lock(shared().mutex);
  return cmd::detail::createCommandPool(device, info, allocator, out);
}

/// @brief Timeline semaphores belong to the command fakes, all others to those of the presenter
VKAPI_ATTR inline auto VKAPI_CALL createSemaphore(VkDevice                     device,
                                                  const VkSemaphoreCreateInfo* info,
                                                  const VkAllocationCallbacks* allocator,
                                                  VkSemaphore*                 out) -> VkResult {
  if (vk::scanChain(info->pNext, VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO) == nullptr) {
    return presenter::detail::createSemaphore(device, info, allocator, out);
  }

  const dakt::scoped_lock Lock(shared().mutex);

  if (auto& results = shared().state.semaphoreResults; !results.empty()) {
    const VkResult Status = results.front();
    results.erase(results.begin());

    if (Status != VK_SUCCESS) {
      return Status;
    }
  }

  return sync::detail::createSemaphore(device, info, allocator, out);
}

VKAPI_ATTR inline void VKAPI_CALL destroySemaphore(VkDevice                     device,
                                                   VkSemaphore                  handle,
                                                   const VkAllocationCallbacks* allocator) {
  {
    const dakt::scoped_lock Lock(shared().mutex);
    const void*             pHandle = handle;

    if (dakt::ranges::any_of(sync::state().semaphores, [pHandle](const auto& semaphore) -> bool {
          return semaphore.get() == pHandle;
        })) {
      sync::detail::destroySemaphore(device, handle, allocator);
      return;
    }
  }

  presenter::detail::destroySemaphore(device, handle, allocator);
}

} // namespace detail

/// @brief Changes or reads the state while no fake function runs, and wakes up those that wait
template <typename Fn> auto access(const Fn& fn) {
  detail::Shared&         all = detail::shared();
  const dakt::scoped_lock Lock(all.mutex);
  all.cond.notifyAll();
  return fn(all.state);
}

/// @brief Adds an entry of the test to the log
inline void note(dakt::string_view text) {
  access([text](State& state) -> void { state.log.emplace_back(text); });
}

/// @returns The log since the last call
[[nodiscard]] inline auto takeLog() -> dakt::vector<dakt::string> {
  return access(
    [](State& state) -> dakt::vector<dakt::string> { return dakt::exchange(state.log, {}); });
}

/// @brief Stops the GPU or lets it continue
inline void hold(bool held) {
  access([held](State& state) -> void { state.held = held; });
}

/// @returns The number of submissions that reached the driver and were accepted
[[nodiscard]] inline auto submissionCount() -> usize {
  return access([](const State&) -> usize { return cmd::state().submissions.size(); });
}

/// @brief Adds the functions to the fake driver. Call it once, before a device is created.
inline void install() {
  using util::functionCast;

  // The first function of a name is the one that is used, so these replace the ones they call
  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkQueueSubmit2", functionCast<PFN_vkVoidFunction>(&detail::queueSubmit)},
    {"vkQueuePresentKHR", functionCast<PFN_vkVoidFunction>(&detail::queuePresent)},
    {"vkDeviceWaitIdle", functionCast<PFN_vkVoidFunction>(&detail::deviceWaitIdle)},
    {"vkWaitSemaphores", functionCast<PFN_vkVoidFunction>(&detail::waitSemaphores)},
    {"vkGetQueueCheckpointDataNV", functionCast<PFN_vkVoidFunction>(&detail::getQueueCheckpointData)},
    {"vkCreateCommandPool", functionCast<PFN_vkVoidFunction>(&detail::createCommandPool)},
    {"vkCreateSemaphore", functionCast<PFN_vkVoidFunction>(&detail::createSemaphore)},
    {"vkDestroySemaphore", functionCast<PFN_vkVoidFunction>(&detail::destroySemaphore)},
  }));
  // clang-format on

  cmd::install();
  hang::install();
  presenter::install();
}

/// @brief Forgets everything and prepares the state for the next device
inline void reset() {
  cmd::reset();
  presenter::state() = presenter::State();
  hang::state()      = hang::State();
  access([](State& state) -> void { state = State(); });
}

/// @brief Creates a device that can have swap chains, with one queue
[[nodiscard]] inline auto createDevice(const presenter::Features& features = {}) -> Rc<SwvkDevice> {
  ::SetEnvironmentVariableA("SWVK_DEBUG", "");
  return presenter::createDevice(features);
}

/// @brief Creates a device with hang debugging and a second queue for transfers
[[nodiscard]] inline auto createHangDevice() -> Rc<SwvkDevice> {
  return cmd::createDevice(
    {.debug = "hang", .extension = VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME});
}

/// @returns Whether every object was destroyed exactly once and Vulkan was used correctly
[[nodiscard]] inline auto isClean() -> bool {
  return cmd::isClean()
         && presenter::state().empty()
         && presenter::state().errors
         == 0
         && access([](const State& state) -> int { return state.errors; })
         == 0;
}

} // namespace test::fake::queue

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_QUEUE_HXX
