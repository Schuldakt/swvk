/// @file gpu_event_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the GPU event types
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_sync.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <swtor-vk/instance.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake     = test::fake::sync;
namespace commands = test::fake::cmd;

/// @brief Whether objects of a type stay where they are created
template <typename T>
constexpr bool kIsPinned = !dakt::is_copy_constructible_v<T>
                           && !dakt::is_move_constructible_v<T>
                           && !dakt::is_copy_assignable_v<T>
                           && !dakt::is_move_assignable_v<T>;

static_assert(kIsPinned<SwvkGpuEvent> && kIsPinned<SwvkEvent> && kIsPinned<SwvkGpuEventPool>);

static_assert(dakt::is_constructible_v<SwvkGpuEvent, SwvkGpuEventPool*>);
static_assert(!dakt::is_convertible_v<SwvkGpuEventPool*, SwvkGpuEvent>);
static_assert(dakt::is_constructible_v<SwvkGpuEventPool, const SwvkDevice*>);
static_assert(!dakt::is_convertible_v<const SwvkDevice*, SwvkGpuEventPool>);

static_assert(dakt::is_same_v<decltype(dakt::declval<const SwvkGpuEvent&>().handle()), VkEvent>);
static_assert(dakt::is_same_v<decltype(dakt::declval<SwvkEvent&>().test()), SwvkGpuEventStatus>);
static_assert(
  dakt::is_same_v<decltype(dakt::declval<SwvkGpuEventPool&>().allocEvent()), Rc<SwvkGpuEvent>>);

// The pool takes ownership of what it recycles
static_assert(dakt::is_invocable_v<decltype(&SwvkGpuEventPool::freeEvent),
                                   SwvkGpuEventPool&,
                                   dakt::unique_ptr<SwvkGpuEvent>>);

/// @returns A device on the fake driver
auto createDevice() -> Rc<SwvkDevice> {
  const test::fake::Device Physical;
  test::fake::driver().devices = {Physical};

  const Rc<SwvkInstance> Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &test::fake::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @returns The fake Vulkan event with the given index, in the order of creation
auto eventAt(usize index) -> fake::Event& {
  return *fake::state().events.at(index);
}

/// @returns The number of Vulkan events created so far
auto createdEvents() -> usize {
  return fake::state().events.size();
}

void checkAllocation(test::Checker& checker, const Rc<SwvkDevice>& device) {
  fake::state() = {};

  {
    SwvkGpuEventPool pool(device.ptr());
    checker.check(createdEvents() == 0U, "events are created on demand");

    Rc<SwvkGpuEvent> first  = pool.allocEvent();
    Rc<SwvkGpuEvent> second = pool.allocEvent();
    checker.check(createdEvents()
                    == 2U
                    && &fake::fromHandle(first->handle())
                    == &eventAt(0U)
                    && &fake::fromHandle(second->handle())
                    == &eventAt(1U),
                  "events in use at the same time are different ones");
    checker.check(eventAt(0U).device == device->handle() && eventAt(0U).flags == 0U,
                  "device and flags of an event");
    checker.check(eventAt(0U).resetCalls == 1 && eventAt(1U).resetCalls == 1,
                  "a new event is reset");

    // Recycling, with a second reference that delays it
    Rc<SwvkGpuEvent>    other    = first;
    const SwvkGpuEvent* pFirst   = first.ptr();
    const VkEvent       Handle   = first->handle();
    eventAt(0U).status           = VK_EVENT_SET;

    first                        = nullptr;
    const Rc<SwvkGpuEvent> Third = pool.allocEvent();
    checker.check(createdEvents() == 3U && Third->handle() != Handle,
                  "an event with a reference left is not recycled");

    other = nullptr;
    checker.check(fake::liveEvents() == 3U, "an unused event is kept");

    first = pool.allocEvent();
    checker.check(createdEvents() == 3U && first == pFirst && first->handle() == Handle,
                  "the last reference returns the event to the pool");
    checker.check(eventAt(0U).resetCalls == 2 && eventAt(0U).status == VK_EVENT_RESET,
                  "a recycled event is reset");

    // The event that was returned last is used first
    const VkEvent SecondHandle = second->handle();
    first                      = nullptr;
    second                     = nullptr;
    first                      = pool.allocEvent();
    second                     = pool.allocEvent();
    checker.check(
      first->handle() == SecondHandle && second->handle() == Handle && createdEvents() == 3U,
      "events are recycled last in, first out");
  }

  checker.check(
    eventAt(0U).destroyCalls == 1 && eventAt(1U).destroyCalls == 1 && eventAt(2U).destroyCalls == 1,
    "the pool destroys each event once");
  checker.check(fake::state().invalidCalls == 0, "no invalid calls");
}

void checkCreationFailure(test::Checker& checker, const Rc<SwvkDevice>& device) {
  fake::state() = {};

  {
    SwvkGpuEventPool pool(device.ptr());
    dakt::string     message;

    fake::state().failures.createEvent = 1;

    try {
      const Rc<SwvkGpuEvent> Event = pool.allocEvent();
    } catch (const SwvkError& error) {
      message = error.msg();
    }

    checker.check(message == "Failed to create event: VK_ERROR_OUT_OF_DEVICE_MEMORY",
                  "creation failure is reported");
    checker.check(createdEvents() == 0U, "no event is created");

    const Rc<SwvkGpuEvent> Event = pool.allocEvent();
    checker.check(createdEvents() == 1U && Event->handle() != VK_NULL_HANDLE,
                  "the pool works after a failure");
  }

  checker.check(fake::liveEvents() == 0U && fake::state().invalidCalls == 0,
                "nothing is left of the pool");
}

/// @brief A new device with a context, the only class that gives an event its Vulkan event
class Recording {

  public:
    Recording()
        : m_device((commands::reset(), commands::createDevice({})))
        , m_context(m_device->createContext()) {
      m_context->beginRecording(m_device->createCommandList());
    }

    [[nodiscard]] auto pool() const noexcept -> SwvkGpuEventPool& {
      return m_device->objects().eventPool();
    }

    [[nodiscard]] auto createEvent() const -> Rc<SwvkEvent> { return m_device->createGpuEvent(); }

    void signal(const Rc<SwvkEvent>& event) const { m_context->signalGpuEvent(event); }

    /// @brief Submits the command list and waits until it has released its Vulkan events
    void submit() const {
      m_context->flushCommandList(nullptr, 0U);
      m_device->waitForIdle();
    }

  private:
    Rc<SwvkDevice>  m_device;
    Rc<SwvkContext> m_context;
};

void checkStatus(test::Checker& checker) {
  {
    const Recording     Context;
    SwvkGpuEventPool&   pool  = Context.pool();
    const Rc<SwvkEvent> Event = Context.createEvent();

    checker.check(Event->test() == SwvkGpuEventStatus::kInvalid,
                  "an event that was never signaled is invalid");

    Context.signal(Event);
    Context.submit();
    fake::Event& gpuEvent = eventAt(0U);
    checker.check(gpuEvent.statusCalls == 0, "no query without a Vulkan event");
    checker.check(Event->test() == SwvkGpuEventStatus::kPending, "a reset event is pending");

    gpuEvent.status = VK_ERROR_DEVICE_LOST;
    checker.check(Event->test() == SwvkGpuEventStatus::kInvalid, "an error makes it invalid");

    gpuEvent.status = VK_EVENT_RESET;
    checker.check(Event->test() == SwvkGpuEventStatus::kPending, "an error is not remembered");

    gpuEvent.status = VK_EVENT_SET;
    checker.check(Event->test() == SwvkGpuEventStatus::kSignaled, "a set event is signaled");

    const int iCalls = gpuEvent.statusCalls;
    checker.check(iCalls == 4, "one query per test");

    // The Vulkan event went back to the pool, and somebody else resets it
    const Rc<SwvkGpuEvent> Recycled = pool.allocEvent();
    checker.check(createdEvents() == 1U && &fake::fromHandle(Recycled->handle()) == &gpuEvent,
                  "a signaled event returns its Vulkan event to the pool");
    checker.check(Event->test() == SwvkGpuEventStatus::kSignaled && gpuEvent.statusCalls == iCalls,
                  "a signaled event stays signaled without a query");

    Context.signal(Event);
    Context.submit();
    checker.check(createdEvents() == 2U && Event->test() == SwvkGpuEventStatus::kPending,
                  "an event that is used again is pending again");

    // A new Vulkan event replaces one that is still pending
    Context.signal(Event);
    Context.submit();
    const Rc<SwvkGpuEvent> Replaced = pool.allocEvent();
    checker.check(createdEvents() == 3U && &fake::fromHandle(Replaced->handle()) == &eventAt(1U),
                  "a replaced Vulkan event returns to the pool");
  }

  checker.check(fake::liveEvents() == 0U && fake::state().invalidCalls == 0, "no leaked events");
  checker.check(commands::isClean(), "nothing else is left either");
}

void checkEventReferences(test::Checker& checker) {
  {
    const Recording   Context;
    SwvkGpuEventPool& pool  = Context.pool();
    Rc<SwvkEvent>     event = Context.createEvent();
    Rc<SwvkEvent>     other = event;

    // The command list holds the Vulkan event until the GPU is done with it
    Context.signal(event);
    auto* const pHandle = static_cast<VkEvent>(static_cast<void*>(&eventAt(0U)));

    event               = nullptr;
    checker.check(other->test() == SwvkGpuEventStatus::kPending,
                  "an event lives as long as there is a reference");

    other = nullptr;
    checker.check(pool.allocEvent()->handle() != pHandle && createdEvents() == 2U,
                  "a tracked Vulkan event outlives the event");

    Context.submit();
    checker.check(pool.allocEvent()->handle() == pHandle && createdEvents() == 2U,
                  "and returns to the pool afterwards");

    // Without anything else that holds the Vulkan event, destroying the event returns it
    event = Context.createEvent();
    Context.signal(event);
    Context.submit();
    event = nullptr;
    checker.check(pool.allocEvent()->handle() == pHandle && createdEvents() == 2U,
                  "destroying a pending event returns its Vulkan event to the pool");
  }

  checker.check(fake::liveEvents() == 0U && fake::state().invalidCalls == 0, "no leaked events");
  checker.check(commands::isClean(), "nothing else is left either");
}

void checkThreads(test::Checker& checker, const Rc<SwvkDevice>& device) {
  constexpr usize   kThreads    = 4U;
  constexpr uint32t kIterations = 2'000U;

  fake::state()                 = {};

  {
    SwvkGpuEventPool pool(device.ptr());

    {
      dakt::vector<dakt::jthread> threads;
      threads.reserve(kThreads);

      // The pool calls the fake driver under its lock only
      for (usize i = 0U; i < kThreads; i++) {
        threads.emplace_back([&pool] -> void {
          for (uint32t n = 0U; n < kIterations; n++) {
            const Rc<SwvkGpuEvent> First  = pool.allocEvent();
            const Rc<SwvkGpuEvent> Second = pool.allocEvent();
          }
        });
      }
    }

    checker.check(createdEvents() >= 2U && createdEvents() <= 2U * kThreads,
                  "threads share recycled events");

    usize resetCalls = 0U;
    for (const auto& event : fake::state().events) {
      resetCalls += static_cast<usize>(event->resetCalls);
    }
    checker.check(resetCalls == 2U * kThreads * kIterations, "every allocation resets its event");
  }

  checker.check(fake::liveEvents() == 0U && fake::state().invalidCalls == 0, "no leaked events");
}

auto run() -> int {
  test::Checker checker;

  checker.check(dakt::to_underlying(SwvkGpuEventStatus::kInvalid)
                  == 0U
                  && dakt::to_underlying(SwvkGpuEventStatus::kPending)
                  == 1U
                  && dakt::to_underlying(SwvkGpuEventStatus::kSignaled)
                  == 2U,
                "event status values are upstream's");
  checker.check(SwvkGpuEventStatus{} == SwvkGpuEventStatus::kInvalid,
                "a status starts out invalid");

  fake::install();

  {
    // Each check starts with an empty state. The semaphores of the device's submission queue have
    // to stay valid until the device is destroyed.
    fake::State          deviceState;
    const Rc<SwvkDevice> Device = createDevice();
    deviceState                 = dakt::exchange(fake::state(), {});

    checkAllocation(checker, Device);
    checkCreationFailure(checker, Device);
    checkThreads(checker, Device);
  }

  // With a context, which needs the fakes for command lists
  test::fake::driver().extraDeviceFunctions.clear();
  commands::install();

  checkStatus(checker);
  checkEventReferences(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
