/// @file sync_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks fences and GPU events on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string_view>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::RealDevice;

/// @brief Signals a timeline semaphore on the graphics queue and waits for the queue
auto signalOnQueue(const SwvkDevice& device, const SwvkFence& fence, uint64t value) -> bool {
  const VkSemaphore Semaphore = fence.handle();

  auto              timeline =
    vk::makeStruct<VkTimelineSemaphoreSubmitInfo>(VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO);
  timeline.signalSemaphoreValueCount = 1U;
  timeline.pSignalSemaphoreValues    = &value;

  auto info                          = vk::makeStruct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
  info.pNext                         = &timeline;
  info.signalSemaphoreCount          = 1U;
  info.pSignalSemaphores             = &Semaphore;

  const auto&   vkd                  = device.vkd();
  const VkQueue Queue                = device.queues().graphics.queueHandle;

  return vkd->vkQueueSubmit(Queue, 1U, &info, VK_NULL_HANDLE)
         == VK_SUCCESS
         && vkd->vkQueueWaitIdle(Queue)
         == VK_SUCCESS;
}

void checkFences(test::Checker& checker, const RealDevice& real) {
  // Above 32 bits, as the frame counters of long sessions
  constexpr uint64t   kInitial = uint64t{7U} << 32U;

  SwvkDevice&         device   = *real.device();
  const auto&         vkd      = device.vkd();

  const Rc<SwvkFence> Zero     = device.createFence({});
  const Rc<SwvkFence> Fence    = device.createFence({.initialValue = kInitial});
  checker.check(Zero->getValue() == 0U && Fence->getValue() == kInitial, "initial values");

  auto signal      = vk::makeStruct<VkSemaphoreSignalInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO);
  signal.semaphore = Fence->handle();
  signal.value     = kInitial + 1U;
  checker.check(vkd->vkSignalSemaphore(vkd->device(), &signal)
                  == VK_SUCCESS
                  && Fence->getValue()
                  == kInitial
                  + 1U,
                "a value that the host signals");

  checker.check(signalOnQueue(device, *Fence, kInitial + 3U) && Fence->getValue() == kInitial + 3U,
                "a value that a queue signals");
  checker.check(Zero->getValue() == 0U, "fences are independent");
}

void checkEventPool(test::Checker& checker, const RealDevice& real) {
  SwvkGpuEventPool& pool   = real.device()->objects().eventPool();
  const auto&       vkd    = real.device()->vkd();
  const auto        Status = [&vkd](const Rc<SwvkGpuEvent>& event) -> VkResult {
    return vkd->vkGetEventStatus(vkd->device(), event->handle());
  };

  Rc<SwvkGpuEvent>       event = pool.allocEvent();
  const Rc<SwvkGpuEvent> Other = pool.allocEvent();
  checker.check(event->handle() != Other->handle() && Status(event) == VK_EVENT_RESET,
                "new events are reset");

  const VkEvent Handle = event->handle();
  checker.check(vkd->vkSetEvent(vkd->device(), Handle)
                  == VK_SUCCESS
                  && Status(event)
                  == VK_EVENT_SET
                  && Status(Other)
                  == VK_EVENT_RESET,
                "the host sets an event");

  event = nullptr;
  event = pool.allocEvent();
  checker.check(event->handle() == Handle && Status(event) == VK_EVENT_RESET,
                "a recycled event is reset");
}

void checkEvents(test::Checker& checker, const RealDevice& real) {
  SwvkDevice&           device  = *real.device();
  const Rc<SwvkEvent>   Event   = device.createGpuEvent();
  const Rc<SwvkContext> Context = device.createContext();
  Context->beginRecording(device.createCommandList());

  checker.check(Event->test() == SwvkGpuEventStatus::kInvalid, "an event that was never used");

  // An event can be used again after it was signaled
  for (uint32t round = 0U; round < 3U; round++) {
    Context->signalGpuEvent(Event);
    checker.check(Event->test() == SwvkGpuEventStatus::kPending, "an event that is not signaled");

    Context->flushCommandList(nullptr, 0U);
    device.waitForIdle();
    checker.check(Event->test()
                    == SwvkGpuEventStatus::kSignaled
                    && Event->test()
                    == SwvkGpuEventStatus::kSignaled,
                  "an event that the GPU has signaled");
  }
}

void run(test::Checker& checker) {
  RealDevice real(checker);

  checkFences(checker, real);
  checkEventPool(checker, real);
  checkEvents(checker, real);

  real.finish();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
