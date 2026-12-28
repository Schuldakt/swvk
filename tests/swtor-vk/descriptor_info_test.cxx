/// @file descriptor_info_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks descriptor properties and descriptor set updates on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                = test::fake::descriptor_info;

// Upstream's layouts: the ranges are copied around in bulk
constexpr usize kTypeInfoSize = 4U;
constexpr usize kRangeSize    = 8U;

static_assert(sizeof(SwvkDescriptorTypeInfo) == kTypeInfoSize);
static_assert(sizeof(SwvkDescriptorUpdateRange) == kRangeSize);
static_assert(dakt::is_nothrow_move_constructible_v<SwvkDescriptorUpdateList>);
static_assert(dakt::is_nothrow_default_constructible_v<SwvkDescriptorUpdateList>);

constexpr dakt::byte kUntouched{0x5AU};

/// Every descriptor type that the properties cover
constexpr auto kTypes     = dakt::to_array<VkDescriptorType>({
 VK_DESCRIPTOR_TYPE_SAMPLER,
 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
 VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
 VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
 VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
 VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,
});

/// The ones among them that have a null descriptor
constexpr auto kNullTypes = dakt::to_array<VkDescriptorType>({
 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
 VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
 VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
 VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
});

/// Sizes by position in @ref kTypes
using TypeSizes           = dakt::array<uint32t, kTypes.size()>;

/// @brief Makes the fake driver report the given sizes, and forget earlier calls
void reportSizes(const TypeSizes& sizes) {
  fake::state() = {};

  for (usize i = 0U; i < kTypes.size(); i++) {
    fake::state().sizes[static_cast<usize>(kTypes[i])] = sizes[i];
  }
}

auto createDevice(const test::fake::Device& device) -> Rc<SwvkDevice> {
  test::fake::driver().devices = {device};

  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &fake::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @returns Whether the null descriptor of @p type has @p size bytes from the fake driver,
///          followed by zeroes
auto isNullDescriptor(const SwvkDescriptorProperties& properties, VkDescriptorType type, usize size)
  -> bool {
  const dakt::span Data(properties.getNullDescriptor(type)->descriptor);

  return dakt::ranges::all_of(Data.first(size),
                              [type](char value) -> bool {
                                return static_cast<uint8t>(value) == fake::descriptorByte(type);
                              })
         && dakt::ranges::all_of(Data.subspan(size),
                                 [](char value) -> bool { return value == '\0'; });
}

/// @returns Whether the calls asked for one null descriptor of every type that has one
auto isEveryNullType(dakt::span<const fake::NullDescriptor> calls, VkStructureType sType) -> bool {
  return dakt::ranges::equal(
    calls, kNullTypes, [sType](const fake::NullDescriptor& call, VkDescriptorType type) -> bool {
      return call.type == type && call.sType == sType && !call.hasResource;
    });
}

void checkStructures(test::Checker& checker) {
  const SwvkDescriptorUpdateInfo Info;
  checker.check(Info.descriptorType == VK_DESCRIPTOR_TYPE_MAX_ENUM && Info.offset == 0U,
                "update info starts out without a type");

  const SwvkDescriptorUpdateEntry Entry;
  checker.check(Entry.fn == nullptr && Entry.range.descriptorCount == 0U,
                "update entry starts out empty");

  // A default-constructed list has nothing to write
  dakt::array<dakt::byte, kRangeSize> memory = {};
  memory.fill(kUntouched);

  const SwvkDescriptor                         Source;
  const dakt::array<const SwvkDescriptor*, 1U> Sources = {&Source};

  const SwvkDescriptorUpdateList               List;
  List.update(memory, Sources);

  checker.check(dakt::ranges::count(memory, kUntouched) == dakt::ranges::ssize(memory),
                "an empty update list writes nothing");
}

void checkLegacy(test::Checker& checker) {
  fake::state()                              = {};

  const Rc<SwvkDevice>            Device     = createDevice({});
  const SwvkDescriptorProperties& properties = Device->getDescriptorProperties();

  checker.check(&properties == &Device->objects().descriptors(),
                "the device returns the properties of its subsystem");
  checker.check(properties.getDescriptorSetAlignment()
                  == 0U
                  && properties.getMaxDescriptorSize()
                  == 0U
                  && dakt::ranges::all_of(kTypes,
                                          [&properties](VkDescriptorType type) -> bool {
                                            return properties.getDescriptorTypeInfo(type).alignment
                                                   == 0U
                                                   && isNullDescriptor(properties, type, 0U);
                                          }),
                "the legacy model has no descriptor properties");
  checker.check(fake::state().written.empty() && fake::state().queried.empty(),
                "the legacy model asks for no null descriptors");
}

void checkHeap(test::Checker& checker) {
  constexpr TypeSizes    kReported         = {20U, 16U, 9U, 32U, 33U, 64U, 40U, 0U};
  constexpr TypeSizes    kExpected         = {32U, 16U, 16U, 64U, 64U, 64U, 64U, 0U};
  constexpr TypeSizes    kAlignments       = {32U, 8U, 8U, 64U, 64U, 64U, 64U, 64U};
  constexpr VkDeviceSize kSamplerAlignment = 32U;
  constexpr VkDeviceSize kBufferAlignment  = 8U;
  constexpr VkDeviceSize kImageAlignment   = 64U;
  constexpr VkDeviceSize kLargeAlignment   = 128U;

  reportSizes(kReported);
  fake::state().samplerAlignment = kSamplerAlignment;
  fake::state().bufferAlignment  = kBufferAlignment;
  fake::state().imageAlignment   = kImageAlignment;

  test::fake::Device device;
  fake::enableBuffer(device);
  fake::enableHeap(device);

  {
    const Rc<SwvkDevice>            Device     = createDevice(device);
    const SwvkDescriptorProperties& properties = Device->getDescriptorProperties();

    checker.check(Device->canUseDescriptorHeap(), "descriptor heaps are used");

    for (usize i = 0U; i < kTypes.size(); i++) {
      const SwvkDescriptorTypeInfo Info = properties.getDescriptorTypeInfo(kTypes[i]);
      checker.check(Info.size == kExpected[i] && Info.alignment == kAlignments[i],
                    "heap descriptor sizes are rounded up to the alignment");
    }

    checker.check(
      isEveryNullType(fake::state().written, VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT)
        && fake::state().queried.empty(),
      "null descriptors are written with the heap function");
    checker.check(dakt::ranges::all_of(fake::state().written,
                                       [](const fake::NullDescriptor& call) -> bool {
                                         return call.size == SwvkDescriptor::kDataSize;
                                       }),
                  "the whole descriptor is offered to the driver");

    for (const VkDescriptorType Type : kNullTypes) {
      checker.check(
        isNullDescriptor(properties, Type, fake::state().sizes[static_cast<usize>(Type)]),
        "null descriptors of a heap");
    }

    checker.check(isNullDescriptor(properties, VK_DESCRIPTOR_TYPE_SAMPLER, 0U)
                    && isNullDescriptor(properties, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 0U),
                  "samplers and input attachments have no null descriptor");
    checker.check(properties.getDescriptorSetAlignment()
                    == kCacheLineSize
                    && properties.getMaxDescriptorSize()
                    == kImageAlignment,
                  "set alignment and largest descriptor of a heap");
  }

  // The set alignment is at least a cache line, and at least the largest descriptor alignment
  fake::state().imageAlignment = kBufferAlignment;
  checker.check(createDevice(device)->getDescriptorProperties().getDescriptorSetAlignment()
                  == kCacheLineSize,
                "sets of a heap are aligned to cache lines");

  fake::state().samplerAlignment = kLargeAlignment;
  checker.check(createDevice(device)->getDescriptorProperties().getDescriptorSetAlignment()
                  == kLargeAlignment,
                "sets of a heap are aligned to the largest descriptor alignment");
}

void checkBuffer(test::Checker& checker) {
  constexpr TypeSizes    kSizes          = {16U, 20U, 24U, 28U, 32U, 96U, 48U, 80U};
  constexpr VkDeviceSize kMaxSize        = 96U;
  constexpr VkDeviceSize kLargeAlignment = 256U;

  reportSizes(kSizes);

  test::fake::Device device;
  fake::enableBuffer(device);

  {
    const Rc<SwvkDevice>            Device     = createDevice(device);
    const SwvkDescriptorProperties& properties = Device->getDescriptorProperties();

    checker.check(Device->canUseDescriptorBuffer(), "descriptor buffers are used");

    for (usize i = 0U; i < kTypes.size(); i++) {
      const SwvkDescriptorTypeInfo Info = properties.getDescriptorTypeInfo(kTypes[i]);
      checker.check(Info.size == kSizes[i] && Info.alignment == 1U,
                    "descriptor buffers use the robust sizes, without an alignment");
    }

    // The default sampler of the sampler pool, which is created next, is queried as well
    const dakt::span Queried(fake::state().queried);
    checker.check(Queried.size() == kNullTypes.size() + 1U, "one descriptor is not a null one");

    const auto Nulls = Queried.first(kNullTypes.size());
    checker.check(isEveryNullType(Nulls, VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT)
                    && fake::state().written.empty(),
                  "null descriptors are queried with the buffer function");
    checker.check(Queried.back().type
                    == VK_DESCRIPTOR_TYPE_SAMPLER
                    && Queried.back().hasResource
                    && Queried.back().size
                    == kSizes.front(),
                  "the last one is the default sampler");

    for (const fake::NullDescriptor& call : Nulls) {
      const VkDeviceSize Size = fake::state().sizes[static_cast<usize>(call.type)];
      checker.check(call.size == Size && isNullDescriptor(properties, call.type, Size),
                    "null descriptors of a buffer");
    }

    checker.check(properties.getDescriptorSetAlignment()
                    == kCacheLineSize
                    && properties.getMaxDescriptorSize()
                    == kMaxSize,
                  "set alignment and largest descriptor of a buffer");
  }

  fake::state().bufferOffsetAlignment = kLargeAlignment;
  checker.check(createDevice(device)->getDescriptorProperties().getDescriptorSetAlignment()
                  == kLargeAlignment,
                "sets of a buffer are aligned to the offset alignment");
}

/// @brief Steps through well-mixed values, the same ones in every run
class Sequence {

  public:
    /// @returns A value below @p bound
    [[nodiscard]] auto next(uint32t bound) noexcept -> uint32t {
      constexpr uint64t kIncrement   = 0x9E3779B97F4A7C15ULL;
      constexpr uint64t kMultiplier  = 0xBF58476D1CE4E5B9ULL;
      constexpr uint32t kShift       = 32U;

      m_state                       += kIncrement;
      uint64t value                  = (m_state ^ (m_state >> kShift)) * kMultiplier;
      value                         ^= value >> kShift;
      return static_cast<uint32t>(value % bound);
    }

  private:
    uint64t m_state = 0U;
};

constexpr uint32t kMaxDescriptors = 12U;
/// Largest set, and room for a widened last descriptor to write past the end of the set
constexpr usize kMemorySize       = 8'192U;

/// @brief A descriptor set layout
struct Layout {
    /// In the order of the source descriptors, which need not be the order in memory
    dakt::vector<SwvkDescriptorUpdateInfo> infos;
    uint32t                                setSize = 0U;
};

/// @brief What the layouts that were generated contain
struct Coverage {
    /// Descriptors that follow one of the same type without and with a gap
    uint32t merged  = 0U;
    uint32t widened = 0U;
    /// Gaps that had to be cleared
    uint32t padded  = 0U;
};

using Memory = dakt::array<dakt::byte, kMemorySize>;

/// @brief Generates a layout without overlapping descriptors
auto makeLayout(Sequence& sequence, const SwvkDescriptorProperties& properties) -> Layout {
  constexpr uint32t kOffsetUnit   = 4U;
  constexpr uint32t kMaxGapUnits  = 20U;
  // Upstream picks a function with vector stores for this distance between descriptors if the
  // first one is aligned to 16 bytes, but then the second one is not.
  constexpr uint32t kBrokenStride = 24U;

  const uint32t     Count         = 1U + sequence.next(kMaxDescriptors);
  const bool        bGaps         = sequence.next(2U) == 0U;
  const bool        bShuffled     = sequence.next(4U) == 0U;

  Layout            layout;
  VkDescriptorType  type   = VK_DESCRIPTOR_TYPE_MAX_ENUM;
  uint32t           offset = 0U;
  uint32t           stride = 0U;

  for (uint32t i = 0U; i < Count; i++) {
    const uint32t          Previous     = offset;
    const VkDescriptorType PreviousType = type;

    // Keep the type most of the time, so that there are ranges to merge
    if (i == 0U || sequence.next(3U) == 0U) {
      type = kTypes[sequence.next(static_cast<uint32t>(kTypes.size()))];
    }

    const bool bSame  = type == PreviousType;

    offset           += stride;

    if (bGaps && sequence.next(2U) == 0U) {
      offset += kOffsetUnit * sequence.next(kMaxGapUnits);
    }

    // More than this cannot be read from a source descriptor
    if (bSame) {
      offset = dakt::min(offset, Previous + static_cast<uint32t>(SwvkDescriptor::kDataSize));
    }

    if (bSame && offset - Previous == kBrokenStride) {
      offset += 2U * kOffsetUnit;
    }

    layout.infos.push_back({.descriptorType = type, .offset = offset});
    stride = properties.getDescriptorTypeInfo(type).size;
  }

  layout.setSize = align(offset + stride, static_cast<uint32t>(kCacheLineSize));

  if (bShuffled) {
    for (uint32t i = Count - 1U; i > 0U; i--) {
      dakt::swap(layout.infos[i], layout.infos[sequence.next(i + 1U)]);
    }
  }

  return layout;
}

/// @brief Writes a descriptor set with plain copies
///
/// Consecutive source descriptors of one type at a constant distance are one range. If there are
/// gaps in it, they are filled with whatever follows the descriptor in its source. All other gaps
/// are cleared.
void writeReference(Memory&                                 memory,
                    const Layout&                           layout,
                    const SwvkDescriptorProperties&         properties,
                    dakt::span<const SwvkDescriptor* const> sources,
                    Coverage&                               coverage) {
  const dakt::span      Target(memory);
  dakt::vector<uint32t> order(layout.infos.size());

  for (uint32t i = 0U; i < order.size(); i++) {
    order[i] = i;
  }

  dakt::ranges::sort(
    order, {}, [&layout](uint32t index) -> uint32t { return layout.infos[index].offset; });

  uint32t end   = 0U;
  usize   first = 0U;

  while (first < order.size()) {
    const SwvkDescriptorUpdateInfo& info = layout.infos[order[first]];
    const uint32t Size   = properties.getDescriptorTypeInfo(info.descriptorType).size;
    uint32t       stride = Size;
    usize         count  = 1U;

    while (first + count < order.size()) {
      const uint32t                   Next = order[first + count];
      const SwvkDescriptorUpdateInfo& next = layout.infos[Next];

      if (next.descriptorType != info.descriptorType || Next != order[first] + count) {
        break;
      }

      if (count == 1U) {
        stride = next.offset - info.offset;
      } else if (next.offset != info.offset + (count * stride)) {
        break;
      }

      count += 1U;
    }

    if (end < info.offset) {
      dakt::memset(Target.subspan(end).data(), 0, usize{info.offset} - end);
      coverage.padded += 1U;
    }

    for (usize i = 0U; i < count; i++) {
      dakt::memcpy(Target.subspan(info.offset + (i * stride)).data(),
                   sources[order[first + i]]->descriptor.data(),
                   stride);
    }

    if (count > 1U) {
      (stride == Size ? coverage.merged : coverage.widened) += 1U;
    }

    end    = info.offset + static_cast<uint32t>(count * stride);
    first += count;
  }

  if (end < layout.setSize) {
    dakt::memset(Target.subspan(end).data(), 0, usize{layout.setSize} - end);
    coverage.padded += 1U;
  }
}

void checkUpdates(test::Checker& checker, const TypeSizes& sizes, Sequence& sequence) {
  constexpr uint32t kLayouts      = 5'000U;
  constexpr uint32t kMinCoverage  = 100U;
  constexpr uint32t kNonZeroBytes = 255U;

  reportSizes(sizes);

  test::fake::Device device;
  fake::enableBuffer(device);

  const Rc<SwvkDevice>                         Device     = createDevice(device);
  const SwvkDescriptorProperties&              properties = Device->getDescriptorProperties();

  dakt::array<SwvkDescriptor, kMaxDescriptors> descriptors;
  dakt::array<const SwvkDescriptor*, kMaxDescriptors> sources = {};

  for (usize i = 0U; i < descriptors.size(); i++) {
    sources[i] = &descriptors[i];

    for (char& value : descriptors[i].descriptor) {
      value = static_cast<char>(1U + sequence.next(kNonZeroBytes));
    }
  }

  alignas(kCacheLineSize) Memory actual   = {};
  Memory                         expected = {};
  Coverage                       coverage;

  for (uint32t i = 0U; i < kLayouts; i++) {
    const Layout                   Set = makeLayout(sequence, properties);
    const SwvkDescriptorUpdateList List(Device.ptr(), Set.setSize, Set.infos);

    actual.fill(kUntouched);
    expected.fill(kUntouched);

    List.update(actual, sources);
    writeReference(expected, Set, properties, sources, coverage);

    checker.check(actual == expected, "an update writes the bytes of the plain copies");
  }

  checker.check(coverage.merged
                  > kMinCoverage
                  && coverage.widened
                  > kMinCoverage
                  && coverage.padded
                  > kMinCoverage,
                "the layouts have merged ranges, ranges with gaps, and padding");
}

void checkEmptyLayout(test::Checker& checker) {
  constexpr uint32t              kSetSize = 128U;

  const Rc<SwvkDevice>           Device   = createDevice({});
  const SwvkDescriptorUpdateList List(Device.ptr(), kSetSize, {});

  alignas(kCacheLineSize) Memory memory = {};
  memory.fill(kUntouched);
  List.update(memory, {});

  const dakt::span Bytes(memory);
  checker.check(dakt::ranges::count(Bytes.first(kSetSize), dakt::byte{0U})
                  == kSetSize
                  && dakt::ranges::count(Bytes.subspan(kSetSize), kUntouched)
                  == dakt::ranges::ssize(Bytes.subspan(kSetSize)),
                "a set without descriptors is cleared, and nothing after it");
}

auto run() -> int {
  // Between them, these have every size with a function of its own, except 24 (see makeLayout),
  // and some without one
  constexpr auto kProfiles = dakt::to_array<TypeSizes>({
   {  4U,   8U,  16U, 32U,  4U,   8U,  16U, 12U},
   { 16U,  16U,  16U, 32U, 32U,  32U,  64U, 64U},
   { 16U,  48U,  64U, 64U, 96U, 128U, 160U, 20U},
   {192U, 224U, 256U, 40U, 80U,  96U,   4U, 36U},
  });

  test::Checker  checker;

  fake::install();

  checkStructures(checker);
  checkLegacy(checker);
  checkHeap(checker);
  checkBuffer(checker);
  checkEmptyLayout(checker);

  Sequence sequence;

  for (const TypeSizes& sizes : kProfiles) {
    checkUpdates(checker, sizes, sequence);
  }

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
