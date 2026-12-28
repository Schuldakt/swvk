/// @file descriptor_pool_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the descriptor pool on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <log/log.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/stats.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

// Shared between the context and command lists, and holds handles that it destroys
static_assert(dakt::derived_from<SwvkDescriptorPool, RcObject>);
static_assert(!dakt::is_copy_constructible_v<SwvkDescriptorPool>);
static_assert(!dakt::is_move_constructible_v<SwvkDescriptorPool>);
static_assert(!dakt::is_convertible_v<SwvkDevice*, SwvkDescriptorPool>);

// A set layout object and a plain handle select different overloads
using ObjectResult = decltype(dakt::declval<SwvkDescriptorPool&>().alloc(
  0U, dakt::declval<const SwvkDescriptorSetLayout*>()));
using HandleResult =
  decltype(dakt::declval<SwvkDescriptorPool&>().alloc(0U, dakt::declval<VkDescriptorSetLayout>()));
using MaskResult = decltype(dakt::declval<SwvkDescriptorPool&>().alloc(
  0U,
  dakt::declval<const SwvkPipelineLayout*>(),
  0U,
  dakt::declval<dakt::span<VkDescriptorSet>>()));

static_assert(dakt::same_as<ObjectResult, VkDescriptorSet>);
static_assert(dakt::same_as<HandleResult, VkDescriptorSet>);
static_assert(dakt::same_as<MaskResult, void>);

namespace fake = test::fake::descriptor;

using test::fake::driver;

/// @brief A device on the fake driver, and a set layout to allocate with
struct Setup {
    Setup() {
      test::fake::Device physical;
      fake::useModel(physical, fake::Model::kLegacy, false);
      driver().devices                = {physical};

      const Rc<SwvkInstance> Instance = makeRc<SwvkInstance>(
        SwvkInstanceFlag::kClientApiIsD3D9, &test::fake::descriptor_info::getInstanceProcAddr);
      device = Instance->enumAdapters(0U)->createDevice();

      fake::state().pools.clear();
      fake::state().sets.clear();
      fake::state().failures    = {};
      fake::state().setsPerPool = ~0U;
    }

    /// @returns The number of pools according to the device
    [[nodiscard]] auto poolCount() const -> uint64t {
      return device->getStatCounters().getCtr(SwvkStatCounter::kDescriptorPoolCount);
    }

    Rc<SwvkDevice> device;
};

auto makeSetKey(VkDescriptorType type) -> SwvkDescriptorSetLayoutKey {
  SwvkDescriptorSetLayoutKey key;
  key.add(SwvkDescriptorSetLayoutBinding(type, 1U, VK_SHADER_STAGE_FRAGMENT_BIT));
  return key;
}

/// @returns The fake pool that a set was allocated from
auto poolOf(VkDescriptorSet set) -> const fake::Pool* {
  return fake::detail::objectOf<fake::Set>(set).pool;
}

/// @returns The fake pool with the given index, in the order of creation
auto poolAt(usize index) -> const fake::Pool* {
  return fake::state().pools.at(index).get();
}

/// @returns The message of the error that allocating a set gives, or an empty string
auto allocError(SwvkDescriptorPool& pool, uint64t trackingId, const SwvkDescriptorSetLayout& layout)
  -> dakt::string {
  try {
    static_cast<void>(pool.alloc(trackingId, &layout));
  } catch (const SwvkError& error) {
    return error.msg();
  }

  return {};
}

void checkPoolCreation(test::Checker& checker) {
  constexpr uint32t kMaxSets           = 1'024U;

  using Size                           = dakt::pair<VkDescriptorType, uint32t>;
  constexpr auto                kSizes = dakt::to_array<Size>({
   {       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,   512U},
   {       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,   256U},
   {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,   512U},
   {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,   256U},
   {      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2'048U},
   {      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,   512U},
   {    VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,    16U},
  });

  const Setup                   Fake;
  const SwvkDescriptorSetLayout Layout(Fake.device.ptr(),
                                       makeSetKey(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE));

  {
    const Rc<SwvkDescriptorPool> Pool = makeRc<SwvkDescriptorPool>(Fake.device.ptr());
    checker.check(fake::state().pools.empty() && Fake.poolCount() == 0U,
                  "pools are created on demand");

    const VkDescriptorSet First  = Pool->alloc(1U, &Layout);
    const VkDescriptorSet Second = Pool->alloc(1U, Layout.getSetLayout());
    checker.check(First
                    != Second
                    && poolOf(First)
                    == poolAt(0U)
                    && poolOf(Second)
                    == poolAt(0U)
                    && fake::detail::objectOf<fake::Set>(First).layout
                    == Layout.getSetLayout()
                    && fake::detail::objectOf<fake::Set>(Second).layout
                    == Layout.getSetLayout(),
                  "sets come from the same pool and have the requested layout");

    const fake::Pool& created = *poolAt(0U);
    checker.check(
      created.flags
        == 0U
        && created.maxSets
        == kMaxSets
        && dakt::ranges::equal(
          created.sizes,
          kSizes,
          [](const VkDescriptorPoolSize& size, const Size& expected) -> bool {
            return size.type == expected.first && size.descriptorCount == expected.second;
          }),
      "size of a pool");
    checker.check(Fake.poolCount() == 1U && created.destroyCalls == 0, "one pool is alive");
  }

  checker.check(poolAt(0U)->destroyCalls == 1 && Fake.poolCount() == 0U,
                "the pool is destroyed and no longer counted");
}

void checkMaskedAllocation(test::Checker& checker) {
  const Setup                   Fake;
  const SwvkDescriptorSetLayout Views(Fake.device.ptr(),
                                      makeSetKey(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE));
  const SwvkDescriptorSetLayout Buffers(Fake.device.ptr(),
                                        makeSetKey(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER));

  SwvkPipelineLayoutKey         key(SwvkPipelineLayoutType::kMerged, {});
  key.setDescriptorSetLayouts(dakt::array<const SwvkDescriptorSetLayout*, 2U>{&Views, &Buffers});

  const SwvkPipelineLayout         Layout(Fake.device.ptr(), key, {});
  SwvkDescriptorPool               pool(Fake.device.ptr());
  dakt::array<VkDescriptorSet, 2U> sets = {};

  pool.alloc(1U, &Layout, 2U, sets);
  checker.check(sets[0U]
                  == VK_NULL_HANDLE
                  && fake::detail::objectOf<fake::Set>(sets[1U]).layout
                  == Buffers.getSetLayout(),
                "only the sets in the mask are allocated");

  const VkDescriptorSet Previous = sets[1U];
  pool.alloc(1U, &Layout, 3U, sets);
  checker.check(fake::detail::objectOf<fake::Set>(sets[0U]).layout
                  == Views.getSetLayout()
                  && fake::detail::objectOf<fake::Set>(sets[1U]).layout
                  == Buffers.getSetLayout()
                  && sets[1U]
                  != Previous,
                "every set in the mask is allocated");

  pool.alloc(1U, &Layout, 0U, sets);

  SwvkStatCounters counters;
  pool.updateStats(counters);
  checker.check(counters.getCtr(SwvkStatCounter::kDescriptorSetCount) == 3U,
                "allocated sets are counted");
  pool.updateStats(counters);
  checker.check(counters.getCtr(SwvkStatCounter::kDescriptorSetCount) == 3U,
                "the count starts over after it was read");
}

void checkRecycling(test::Checker& checker) {
  constexpr uint64t             kLastId = 7U;

  const Setup                   Fake;
  const SwvkDescriptorSetLayout Layout(Fake.device.ptr(),
                                       makeSetKey(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE));
  fake::state().setsPerPool = 2U;

  {
    SwvkDescriptorPool pool(Fake.device.ptr());
    const auto         AllocFrom = [&](uint64t trackingId) -> const fake::Pool* {
      return poolOf(pool.alloc(trackingId, &Layout));
    };

    // Two sets per pool; the last use of the first pool is in submission 2
    checker.check(AllocFrom(1U)
                    == poolAt(0U)
                    && AllocFrom(2U)
                    == poolAt(0U)
                    && AllocFrom(3U)
                    == poolAt(1U)
                    && AllocFrom(3U)
                    == poolAt(1U)
                    && AllocFrom(4U)
                    == poolAt(2U)
                    && Fake.poolCount()
                    == 3U,
                  "a full pool is followed by a new one");

    pool.notifyCompletion(1U);
    checker.check(poolAt(0U)->resetCalls == 0, "a pool in use by the GPU is not reset");

    // The third pool is current and not in flight, whatever has completed
    pool.notifyCompletion(kLastId);
    checker.check(
      poolAt(0U)->resetCalls == 1 && poolAt(1U)->resetCalls == 1 && poolAt(2U)->resetCalls == 0,
      "completed pools are reset, except the current one");
    pool.notifyCompletion(kLastId);
    checker.check(poolAt(0U)->resetCalls == 1 && poolAt(1U)->resetCalls == 1,
                  "pools are reset once");

    checker.check(AllocFrom(kLastId)
                    == poolAt(2U)
                    && AllocFrom(kLastId + 1U)
                    == poolAt(0U)
                    && AllocFrom(kLastId + 1U)
                    == poolAt(0U)
                    && AllocFrom(kLastId + 1U)
                    == poolAt(1U)
                    && fake::state().pools.size()
                    == 3U
                    && Fake.poolCount()
                    == 3U,
                  "reset pools are used before new ones are created");

    // The first pool was used again, by a later submission
    pool.notifyCompletion(kLastId);
    checker.check(poolAt(0U)->resetCalls == 1 && poolAt(2U)->resetCalls == 1,
                  "the tracking ID of a reused pool is updated");
  }

  checker.check(
    dakt::ranges::all_of(fake::state().pools,
                         [](const auto& pool) -> bool { return pool->destroyCalls == 1; })
      && Fake.poolCount()
      == 0U,
    "all pools are destroyed once");
}

void checkFailures(test::Checker& checker) {
  const Setup                   Fake;
  const SwvkDescriptorSetLayout Layout(Fake.device.ptr(),
                                       makeSetKey(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE));

  {
    SwvkDescriptorPool pool(Fake.device.ptr());

    fake::state().failures.createPool = 1;
    checker.check(allocError(pool, 1U, Layout)
                    == "Failed create descriptor pool: VK_ERROR_OUT_OF_DEVICE_MEMORY"
                    && Fake.poolCount()
                    == 0U,
                  "a pool that cannot be created");
    checker.check(poolOf(pool.alloc(1U, &Layout)) == poolAt(0U) && Fake.poolCount() == 1U,
                  "a pool that could not be created is not used later");

    fake::state().failures.allocateSets = 1;
    checker.check(poolOf(pool.alloc(2U, &Layout)) == poolAt(1U),
                  "any allocation error moves on to the next pool");

    fake::state().failures.allocateSets = 2;
    checker.check(allocError(pool, 2U, Layout)
                    == "Failed to allocate descriptor set: VK_ERROR_FRAGMENTED_POOL",
                  "an allocation that fails in a new pool as well");

    SwvkStatCounters counters;
    pool.updateStats(counters);
    checker.check(counters.getCtr(SwvkStatCounter::kDescriptorSetCount) == 2U,
                  "failed allocations are not counted");
  }

  checker.check(Fake.poolCount() == 0U, "the pool count returns to zero");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkPoolCreation(checker);
  checkMaskedAllocation(checker);
  checkRecycling(checker);
  checkFailures(checker);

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
