/// @file descriptor_worker_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the descriptor copy worker on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_sampler.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/descriptor_worker.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/stats.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::sampler;

using Bytes    = dakt::span<dakt::byte>;
using Types    = dakt::vector<VkDescriptorType>;

static_assert(!dakt::is_copy_constructible_v<SwvkDescriptorCopyWorker>);
static_assert(!dakt::is_move_constructible_v<SwvkDescriptorCopyWorker>);
static_assert(!dakt::convertible_to<Rc<SwvkDevice>, SwvkDescriptorCopyWorker>);

// Upstream's sizes: the limits decide when a block is handed over
constexpr usize kUpstreamDescriptors = 4'096U;
constexpr usize kUpstreamRanges      = 256U;
constexpr usize kUpstreamBlocks      = 4U;
static_assert(SwvkDescriptorCopyWorker::kDescriptorCount == kUpstreamDescriptors);
static_assert(SwvkDescriptorCopyWorker::kRangeCount == kUpstreamRanges);
static_assert(SwvkDescriptorCopyWorker::kBlockCount == kUpstreamBlocks);

/// What descriptor memory contains before anything is written
constexpr dakt::byte kUntouched{0xEE};

/// @brief Steps through values without any visible pattern
class Sequence {

  public:
    /// @returns A number below @p count
    [[nodiscard]] auto next(uint32t count) noexcept -> uint32t {
      constexpr uint64t kStep    = 0x9E3779B97F4A7C15ULL;
      constexpr uint64t kFactor  = 0xBF58476D1CE4E5B9ULL;
      constexpr uint32t kShift   = 32U;

      m_value                   += kStep;
      return static_cast<uint32t>(((m_value ^ (m_value >> kShift)) * kFactor) >> kShift) % count;
    }

  private:
    uint64t m_value = 0U;
};

/// @brief A device, and descriptor memory from its heap
class Setup {

  public:
    explicit Setup(fake::Model model)
        : m_device(fake::createDevice(model))
        , m_heap(makeRc<SwvkResourceDescriptorHeap>(m_device.ptr())) {}

    [[nodiscard]] auto device() const noexcept -> const Rc<SwvkDevice>& { return m_device; }

    /// @returns Descriptor memory that stays valid as long as this object
    [[nodiscard]] auto alloc(VkDeviceSize size) -> Bytes {
      if (m_ranges.empty() || !m_ranges.back()->testAllocation(size)) {
        m_ranges.push_back(m_heap->allocRange());
      }

      const SwvkResourceBufferInfo Info = m_ranges.back()->alloc(size);
      const Bytes                  Result(static_cast<dakt::byte*>(Info.mapPtr), Info.size);
      dakt::ranges::fill(Result, kUntouched);
      return Result;
    }

    [[nodiscard]] auto makeLayout(const Types& types) const
      -> dakt::unique_ptr<SwvkDescriptorSetLayout> {
      SwvkDescriptorSetLayoutKey key;

      for (const VkDescriptorType Type : types) {
        key.add(SwvkDescriptorSetLayoutBinding(Type, 1U, VK_SHADER_STAGE_FRAGMENT_BIT));
      }

      return dakt::make_unique<SwvkDescriptorSetLayout>(m_device.ptr(), key);
    }

  private:
    Rc<SwvkDevice>                                m_device;
    Rc<SwvkResourceDescriptorHeap>                m_heap;
    dakt::vector<Rc<SwvkResourceDescriptorRange>> m_ranges;
};

/// @brief A descriptor set to write: where it goes, and what the worker is given
struct Update {
    const SwvkDescriptorSetLayout* layout = nullptr;
    /// Uniform buffers are null in here
    dakt::vector<const SwvkDescriptor*>    descriptors;
    dakt::vector<SwvkDescriptorCopyBuffer> buffers;

    Bytes                                  queued;
    Bytes                                  expected;
};

/// @returns Descriptors that all differ, to stand in for those of views
auto makeSources() -> dakt::vector<SwvkDescriptor> {
  constexpr usize              kCount = 64U;
  dakt::vector<SwvkDescriptor> result(kCount);

  for (usize i = 0U; i < result.size(); i++) {
    result[i].descriptor.fill(static_cast<char>(i + 1U));
  }

  return result;
}

/// @brief Creates an update of a set with the given descriptor types
auto makeUpdate(Setup&                           setup,
                Sequence&                        sequence,
                const SwvkDescriptorSetLayout&   layout,
                const Types&                     types,
                dakt::span<const SwvkDescriptor> sources) -> Update {
  constexpr VkDeviceAddress kAddress    = 0x1234'0000'0000ULL;
  constexpr uint32t         kAddresses  = 1'000'000U;
  constexpr VkDeviceSize    kAlignment  = 256U;
  constexpr uint32t         kMaxSize    = 65'536U;
  constexpr uint32t         kNullChance = 5U;

  Update                    result;
  result.layout = &layout;

  for (usize i = 0U; i < types.size(); i++) {
    if (types[i] != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
      result.descriptors.push_back(&sources[sequence.next(static_cast<uint32t>(sources.size()))]);
      continue;
    }

    const bool bNull = sequence.next(kNullChance) == 0U;

    result.descriptors.push_back(nullptr);
    result.buffers.push_back({
     .gpuAddress     = kAddress + (kAlignment * sequence.next(kAddresses)),
     .size           = bNull ? 0U : 1U + sequence.next(kMaxSize),
     .indexInSet     = static_cast<uint16t>(i),
     .descriptorType = static_cast<uint16t>(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER),
    });
  }

  // The order of the buffers is up to the caller
  dakt::ranges::reverse(result.buffers);

  result.queued   = setup.alloc(layout.getMemorySize());
  result.expected = setup.alloc(layout.getMemorySize());
  return result;
}

void enqueue(SwvkDescriptorCopyWorker& worker, const Update& update) {
  const SwvkDescriptorCopy Copy = worker.allocEntry(update.layout,
                                                    update.queued,
                                                    static_cast<uint32t>(update.descriptors.size()),
                                                    static_cast<uint32t>(update.buffers.size()));
  dakt::ranges::copy(update.descriptors, Copy.descriptors.begin());
  dakt::ranges::copy(update.buffers, Copy.buffers.begin());
}

/// @returns A buffer descriptor, created with one call to the driver
auto createDescriptor(const SwvkDevice& device, const SwvkDescriptorCopyBuffer& buffer)
  -> SwvkDescriptor {
  const auto&    vkd  = device.vkd();
  const auto     Type = static_cast<VkDescriptorType>(buffer.descriptorType);
  SwvkDescriptor result;

  if (device.canUseDescriptorHeap()) {
    const VkDeviceAddressRangeEXT Range = {.address = buffer.gpuAddress, .size = buffer.size};

    auto                          info =
      vk::makeStruct<VkResourceDescriptorInfoEXT>(VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT);
    info.type = Type;

    if (buffer.size != 0U) {
      info.data = dakt::bit_cast<VkResourceDescriptorDataEXT>(&Range);
    }

    const VkHostAddressRangeEXT Target = result.getHostAddressRange();
    vkd->vkWriteResourceDescriptorsEXT(vkd->device(), 1U, &info, &Target);
  } else {
    auto address =
      vk::makeStruct<VkDescriptorAddressInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT);
    address.address = buffer.gpuAddress;
    address.range   = buffer.size;

    auto info = vk::makeStruct<VkDescriptorGetInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
    info.type = Type;

    if (buffer.size != 0U) {
      info.data = dakt::bit_cast<VkDescriptorDataEXT>(&address);
    }

    vkd->vkGetDescriptorEXT(vkd->device(),
                            &info,
                            device.getDescriptorProperties().getDescriptorTypeInfo(Type).size,
                            result.descriptor.data());
  }

  return result;
}

/// @brief Writes a set without the worker. The worker must not be busy.
void writeInline(const SwvkDevice& device, const Update& update) {
  dakt::vector<SwvkDescriptor> created;
  created.reserve(update.buffers.size());

  auto descriptors = update.descriptors;

  for (const SwvkDescriptorCopyBuffer& buffer : update.buffers) {
    descriptors[buffer.indexInSet] = &created.emplace_back(createDescriptor(device, buffer));
  }

  update.layout->update(update.expected, descriptors);
}

/// @brief Compares queued copies of many sets with inline ones, over many laps of the ring buffer
void checkCopies(test::Checker& checker, fake::Model model) {
  constexpr uint32t kLayouts    = 24U;
  constexpr uint32t kUpdates    = 6'000U;
  constexpr uint32t kSyncChance = 700U;
  constexpr uint32t kMaxTypes   = 60U;

  constexpr auto    kTypes      = dakt::to_array<VkDescriptorType>({
   VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
   VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
   VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
   VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
  });

  fake::reset();

  {
    Setup                                                   setup(model);
    Sequence                                                sequence;
    const auto                                              Sources = makeSources();

    dakt::vector<Types>                                     types(kLayouts);
    dakt::vector<dakt::unique_ptr<SwvkDescriptorSetLayout>> layouts;
    layouts.reserve(kLayouts);

    for (Types& list : types) {
      list.resize(1U + sequence.next(kMaxTypes));

      for (VkDescriptorType& type : list) {
        type = kTypes[sequence.next(static_cast<uint32t>(kTypes.size()))];
      }

      layouts.push_back(setup.makeLayout(list));
    }

    dakt::vector<Update> updates;
    updates.reserve(kUpdates);

    {
      SwvkDescriptorCopyWorker worker(setup.device());

      for (uint32t i = 0U; i < kUpdates; i++) {
        const uint32t Index = sequence.next(kLayouts);
        updates.push_back(makeUpdate(setup, sequence, *layouts[Index], types[Index], Sources));
        enqueue(worker, updates.back());

        // Blocks of any size, not only full ones
        if (sequence.next(kSyncChance) == 0U) {
          worker.getSyncHandle().synchronize();
        }
      }

      worker.getSyncHandle().synchronize();
    }

    for (const Update& update : updates) {
      writeInline(*setup.device(), update);
      checker.check(dakt::ranges::equal(update.queued, update.expected),
                    "a queued copy gives the same bytes as an inline one");
      checker.check(!dakt::ranges::contains(update.queued.first(1U), kUntouched),
                    "the set was written");
    }

    checker.check(
      setup.device()->getStatCounters().getCtr(SwvkStatCounter::kDescriptorCopyBusyTicks) != 0U,
      "the time spent on copies is counted");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @brief Checks updates with many small sets and with as many uniform buffers as possible
void checkLimits(test::Checker& checker, fake::Model model) {
  constexpr usize kUpdates = 3U * kUpstreamBlocks * kUpstreamRanges;

  fake::reset();

  {
    Setup                setup(model);
    Sequence             sequence;
    const auto           Sources = makeSources();

    const Types          Single  = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    const Types          Full(kMaxNumUniformBufferSlots, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    const auto           SingleLayout = setup.makeLayout(Single);
    const auto           FullLayout   = setup.makeLayout(Full);

    dakt::vector<Update> updates;
    updates.reserve(2U * kUpdates);

    SwvkDescriptorCopyWorker worker(setup.device());

    // The number of sets limits these blocks
    for (usize i = 0U; i < kUpdates; i++) {
      updates.push_back(makeUpdate(setup, sequence, *SingleLayout, Single, Sources));
      enqueue(worker, updates.back());
    }

    worker.getSyncHandle().synchronize();
    fake::state().resourceBatches.clear();

    // One set with the most uniform buffers
    updates.push_back(makeUpdate(setup, sequence, *FullLayout, Full, Sources));
    enqueue(worker, updates.back());
    worker.getSyncHandle().synchronize();

    constexpr uint32t           kBatchSize = 32U;
    const dakt::vector<uint32t> Batches(kMaxNumUniformBufferSlots / kBatchSize, kBatchSize);
    checker.check(fake::state().resourceBatches
                    == (model == fake::Model::kHeap ? Batches : dakt::vector<uint32t>{}),
                  "descriptors of a heap are written in batches");

    // The number of descriptors limits these blocks. A block is filled exactly.
    static_assert(kUpstreamDescriptors % kMaxNumUniformBufferSlots == 0U);

    for (usize i = 0U; i < 2U * kUpstreamDescriptors / kMaxNumUniformBufferSlots; i++) {
      updates.push_back(makeUpdate(setup, sequence, *FullLayout, Full, Sources));
      enqueue(worker, updates.back());
    }

    worker.getSyncHandle().synchronize();

    for (const Update& update : updates) {
      writeInline(*setup.device(), update);
      checker.check(dakt::ranges::equal(update.queued, update.expected), "bytes of a set");
    }
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @brief Checks that the worker completes what was flushed before it stops
void checkShutdown(test::Checker& checker, fake::Model model) {
  constexpr usize kUpdates = 50U;
  constexpr usize kRounds  = 100U;

  fake::reset();

  {
    Setup       setup(model);
    Sequence    sequence;
    const auto  Sources = makeSources();
    const Types List    = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    const auto  Layout  = setup.makeLayout(List);

    for (usize round = 0U; round < kRounds; round++) {
      // Without any work
      const SwvkDescriptorCopyWorker Idle(setup.device());

      dakt::vector<Update>           updates;
      updates.reserve(kUpdates);

      {
        SwvkDescriptorCopyWorker worker(setup.device());

        for (usize i = 0U; i < kUpdates; i++) {
          updates.push_back(makeUpdate(setup, sequence, *Layout, List, Sources));
          enqueue(worker, updates.back());
        }

        // Not waited for
        static_cast<void>(worker.getSyncHandle());

        updates.push_back(makeUpdate(setup, sequence, *Layout, List, Sources));
        enqueue(worker, updates.back());
      }

      const Update Dropped = updates.back();
      updates.pop_back();

      bool same = true;

      for (const Update& update : updates) {
        writeInline(*setup.device(), update);
        same = same && dakt::ranges::equal(update.queued, update.expected);
      }

      checker.check(same, "flushed updates are completed before the worker stops");
      checker.check(dakt::ranges::count(Dropped.queued, kUntouched)
                      == dakt::ranges::ssize(Dropped.queued),
                    "updates that were not flushed are dropped");
    }
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

void checkLegacy(test::Checker& checker) {
  fake::reset();

  {
    const Rc<SwvkDevice>     Device = fake::createDevice(fake::Model::kLegacy);
    SwvkDescriptorCopyWorker worker(Device);

    // Would never return if this waited for a thread
    worker.getSyncHandle().synchronize();
    checker.check(fake::state().resourceBatches.empty(),
                  "the legacy model does not use the worker");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  for (const fake::Model Model : {fake::Model::kHeap, fake::Model::kBuffer}) {
    checkCopies(checker, Model);
    checkLimits(checker, Model);
    checkShutdown(checker, Model);
  }

  checkLegacy(checker);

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
