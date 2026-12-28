/// @file fence_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the fence types that command lists store
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_sync.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/instance.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::sync;

static_assert(dakt::is_base_of_v<RcObject, SwvkFence>);
static_assert(dakt::is_constructible_v<SwvkFence, SwvkDevice*, const SwvkFenceCreateInfo&>);
static_assert(!dakt::is_copy_constructible_v<SwvkFence>
              && !dakt::is_move_constructible_v<SwvkFence>);
static_assert(dakt::is_same_v<decltype(dakt::declval<const SwvkFence&>().handle()), VkSemaphore>);
static_assert(dakt::is_same_v<decltype(dakt::declval<const SwvkFence&>().getValue()), uint64t>);

// Command lists keep the pairs in a small vector: they are created from a fence and a value, and
// moving one must not throw.
static_assert(dakt::is_constructible_v<SwvkFenceValuePair, Rc<SwvkFence>, uint64t>);
static_assert(dakt::is_constructible_v<SwvkFenceValuePair, const Rc<SwvkFence>&, uint64t>);
static_assert(dakt::is_default_constructible_v<SwvkFenceValuePair>);
static_assert(dakt::is_copy_constructible_v<SwvkFenceValuePair>);
static_assert(dakt::is_nothrow_move_constructible_v<SwvkFenceValuePair>);
static_assert(dakt::is_nothrow_move_assignable_v<SwvkFenceValuePair>);

/// @returns A device on the fake driver
auto createDevice() -> Rc<SwvkDevice> {
  const test::fake::Device Physical;
  test::fake::driver().devices = {Physical};

  const Rc<SwvkInstance> Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &test::fake::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @returns The fake semaphore with the given index, in the order of creation
auto semaphoreAt(usize index) -> fake::Semaphore& {
  return *fake::state().semaphores.at(index);
}

void checkCreation(test::Checker& checker, const Rc<SwvkDevice>& device) {
  constexpr uint64t kInitialValue = (uint64t{1U} << 40U) + 3U;

  fake::state()                   = {};

  {
    const SwvkFence Default(device.ptr(), {});
    const SwvkFence Fence(device.ptr(), {.initialValue = kInitialValue});

    checker.check(fake::state().semaphores.size() == 2U, "one semaphore per fence");
    checker.check(&fake::fromHandle(Default.handle())
                    == &semaphoreAt(0U)
                    && &fake::fromHandle(Fence.handle())
                    == &semaphoreAt(1U),
                  "a fence returns the handle of its semaphore");

    const fake::Semaphore& created = semaphoreAt(1U);
    checker.check(created.type == VK_SEMAPHORE_TYPE_TIMELINE, "the semaphore is a timeline");
    checker.check(created.initialValue == kInitialValue, "all 64 bits of the initial value");
    checker.check(created.device == device->handle() && created.flags == 0U,
                  "device and flags of the semaphore");
    checker.check(created.chain
                    == dakt::vector<VkStructureType>{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO},
                  "nothing but the type is requested");
    checker.check(
      semaphoreAt(0U).type == VK_SEMAPHORE_TYPE_TIMELINE && semaphoreAt(0U).initialValue == 0U,
      "semaphore of a default fence");
    checker.check(fake::liveSemaphores() == 2U, "both semaphores are alive");
  }

  checker.check(semaphoreAt(0U).destroyCalls == 1 && semaphoreAt(1U).destroyCalls == 1,
                "each semaphore is destroyed once");
  checker.check(fake::state().invalidCalls == 0, "no invalid calls");
}

void checkCreationFailure(test::Checker& checker, const Rc<SwvkDevice>& device) {
  fake::state()                          = {};
  fake::state().failures.createSemaphore = 1;

  dakt::string message;

  try {
    const SwvkFence Fence(device.ptr(), {});
  } catch (const SwvkError& error) {
    message = error.msg();
  }

  checker.check(message == "Failed to create timeline semaphore", "creation failure is reported");
  checker.check(fake::state().semaphores.empty() && fake::state().invalidCalls == 0,
                "nothing is left of a fence that was not created");
}

void checkValue(test::Checker& checker, const Rc<SwvkDevice>& device) {
  constexpr uint64t kInitialValue = 5U;
  constexpr uint64t kMaxValue     = dakt::numeric_limits<uint64t>::max();

  fake::state()                   = {};

  const SwvkFence Fence(device.ptr(), {.initialValue = kInitialValue});
  checker.check(Fence.getValue() == kInitialValue, "a new fence has its initial value");

  semaphoreAt(0U).value = kInitialValue + 1U;
  checker.check(Fence.getValue() == kInitialValue + 1U, "the value is queried every time");

  semaphoreAt(0U).value = kMaxValue;
  checker.check(Fence.getValue() == kMaxValue, "all 64 bits of the value");

  fake::state().failures.getCounterValue = 1;
  checker.check(Fence.getValue() == 0U, "a failed query gives 0");
  checker.check(Fence.getValue() == kMaxValue, "a query after a failed one works");
  checker.check(fake::state().invalidCalls == 0, "no invalid calls");
}

void checkReferences(test::Checker& checker, const Rc<SwvkDevice>& device) {
  fake::state()       = {};

  Rc<SwvkFence> fence = makeRc<SwvkFence>(device.ptr(), SwvkFenceCreateInfo{});

  {
    const SwvkFenceValuePair Pair = {.fence = fence, .value = 1U};
    fence                         = nullptr;
    checker.check(fake::liveSemaphores() == 1U && Pair.fence->getValue() == 0U,
                  "a fence-value pair keeps the fence alive");
  }

  checker.check(fake::liveSemaphores() == 0U, "the last reference destroys the semaphore");
  checker.check(fake::state().invalidCalls == 0, "no invalid calls");
}

auto run() -> int {
  test::Checker             checker;

  const SwvkFenceCreateInfo Info;
  checker.check(Info.initialValue == 0U, "a fence starts at 0 by default");

  fake::install();

  // Each check starts with an empty state. The semaphores of the device's submission queue have to
  // stay valid until the device is destroyed.
  fake::State          deviceState;
  const Rc<SwvkDevice> Device = createDevice();
  deviceState                 = dakt::exchange(fake::state(), {});

  checkCreation(checker, Device);
  checkCreationFailure(checker, Device);
  checkValue(checker, Device);
  checkReferences(checker, Device);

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
