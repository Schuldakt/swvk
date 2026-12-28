/// @file descriptor_heap_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the resource descriptor heap on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <vector>

#include <log/log.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_sampler.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/stats.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

static_assert(dakt::derived_from<SwvkResourceDescriptorHeap, RcObject>);
static_assert(!dakt::is_copy_constructible_v<SwvkResourceDescriptorHeap>);
static_assert(!dakt::is_convertible_v<SwvkDevice*, SwvkResourceDescriptorHeap>);
static_assert(!dakt::is_copy_constructible_v<SwvkResourceDescriptorRange>);
static_assert(!dakt::is_move_constructible_v<SwvkResourceDescriptorRange>);

namespace fake                   = test::fake::sampler;
namespace fake_memory            = test::fake::memory;

using RangeRef                   = Rc<SwvkResourceDescriptorRange>;

/// Ranges per buffer
constexpr usize kRangeCount      = 8U;
/// Largest size of a buffer without the reserved range
constexpr VkDeviceSize kHeapSize = 8U * fake_memory::kMib;

/// @returns The numeric value of an address
auto addressOf(const void* pointer) -> uintptrt {
  return dakt::bit_cast<uintptrt>(pointer);
}

/// @returns The usage flags of the fake buffer that a range is a part of
auto usageOf(const RangeRef& range) -> VkBufferUsageFlags {
  return fake_memory::fromHandle<fake_memory::Buffer>(range->getHeapInfo().buffer).usage;
}

/// @returns The size of each range that upstream chooses
auto expectedRangeSize(fake::Model model, VkDeviceSize alignment) -> VkDeviceSize {
  const fake::Limits& limits = fake::state().limits;
  const VkDeviceSize  Limit  = model == fake::Model::kHeap
                                 ? limits.maxResourceHeapSize - limits.resourceHeapReservedRange
                                 : limits.maxDescriptorBufferRange;

  // Division instead of upstream's bit mask
  return (dakt::min(kHeapSize, Limit) / kRangeCount) / alignment * alignment;
}

/// @brief Checks the first buffer for the limits in the fake driver's state
void checkSizes(test::Checker& checker, fake::Model model) {
  const bool           bHeap      = model == fake::Model::kHeap;
  const Rc<SwvkDevice> Device     = fake::createDevice(model);

  const VkDeviceSize   Reserved   = bHeap ? fake::state().limits.resourceHeapReservedRange : 0U;
  const VkDeviceSize   Alignment  = Device->getDescriptorProperties().getDescriptorSetAlignment();
  const VkDeviceSize   Size       = expectedRangeSize(model, Alignment);
  const VkDeviceSize   BufferSize = (Size * kRangeCount) + Reserved;

  const auto           Heap       = makeRc<SwvkResourceDescriptorHeap>(Device.ptr());
  checker.check(Device->getStatCounters().getCtr(SwvkStatCounter::kDescriptorHeapCount) == 0U,
                "no memory is allocated before it is needed");

  const RangeRef                      Range    = Heap->getRange();
  const SwvkDescriptorHeapBindingInfo HeapInfo = Range->getHeapInfo();
  const SwvkResourceBufferInfo        Info     = Range->getRangeInfo();

  checker.check(HeapInfo.reservedSize == Reserved && HeapInfo.bufferSize == BufferSize,
                "size of the heap and of its reserved range");
  checker.check(Info.size == Size && Info.size % Alignment == 0U, "size of a range");
  checker.check(HeapInfo.buffer
                  == Info.buffer
                  && Info.offset
                  == Reserved
                  && Info.gpuAddress
                  == HeapInfo.gpuAddress
                  + Reserved
                  && Info.mapPtr
                  != nullptr,
                "the first range follows the reserved range");

  const VkBufferUsageFlags ModelUsage = bHeap ? VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT
                                              : VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;
  checker.check(usageOf(Range) == (VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | ModelUsage),
                "usage flags of the buffer");

  const SwvkStatCounters Counters = Device->getStatCounters();
  checker.check(Counters.getCtr(SwvkStatCounter::kDescriptorHeapCount)
                  == 1U
                  && Counters.getCtr(SwvkStatCounter::kDescriptorHeapSize)
                  == BufferSize,
                "statistics count the buffer");
}

void checkAllSizes(test::Checker& checker) {
  using Limits           = dakt::array<VkDeviceSize, 3>;

  // Largest size, reserved range, descriptor alignment
  constexpr auto kLimits = dakt::to_array<Limits>({
   {VkDeviceSize{1U} << 30U,  4'096U,    32U},
   {VkDeviceSize{1U} << 30U,      0U,   256U},
   {            (8U << 20U), 65'536U,    64U},
   {       (8U << 20U) + 1U,      1U,    64U},
   {             1'000'000U,     64U,    32U},
   {             1'000'000U,     64U, 1'024U},
   {                65'536U, 32'768U,   512U},
  });

  for (const auto& [MaxSize, Reserved, Alignment] : kLimits) {
    for (const fake::Model Model : {fake::Model::kHeap, fake::Model::kBuffer}) {
      fake::reset();
      fake::state().limits.maxResourceHeapSize                   = MaxSize;
      fake::state().limits.maxDescriptorBufferRange              = MaxSize;
      fake::state().limits.resourceHeapReservedRange             = Reserved;
      test::fake::descriptor_info::state().bufferAlignment       = Alignment;
      test::fake::descriptor_info::state().bufferOffsetAlignment = Alignment;

      checkSizes(checker, Model);
      checker.check(fake::isClean(), "nothing is left behind");
    }
  }
}

void checkAllocation(test::Checker& checker, fake::Model model) {
  constexpr VkDeviceSize kFirst  = 256U;
  constexpr VkDeviceSize kSecond = 1'024U;
  constexpr uint8t       kByte   = 0xABU;

  fake::reset();
  const Rc<SwvkDevice> Device = fake::createDevice(model);
  const auto           Heap   = makeRc<SwvkResourceDescriptorHeap>(Device.ptr());

  // The second range, whose offset is not zero in any model
  const RangeRef First        = Heap->getRange();
  const RangeRef Range        = Heap->allocRange();
  checker.check(Range != First && Heap->getRange() == Range, "a new range becomes the current one");

  const SwvkResourceBufferInfo Whole = Range->getRangeInfo();
  checker.check(Range->getAllocationOffset() == 0U && Range->testAllocation(Whole.size),
                "a new range is empty");
  checker.check(!Range->testAllocation(Whole.size + 1U), "a range has a limited size");

  const SwvkResourceBufferInfo A = Range->alloc(kFirst);
  const SwvkResourceBufferInfo B = Range->alloc(kSecond);

  checker.check(A.buffer
                  == Whole.buffer
                  && A.offset
                  == Whole.offset
                  && A.size
                  == kFirst
                  && A.mapPtr
                  == Whole.mapPtr
                  && A.gpuAddress
                  == Whole.gpuAddress,
                "the first allocation is at the start of the range");
  checker.check(B.buffer
                  == Whole.buffer
                  && B.offset
                  == Whole.offset
                  + kFirst
                  && B.size
                  == kSecond
                  && addressOf(B.mapPtr)
                  == addressOf(Whole.mapPtr)
                  + kFirst
                  && B.gpuAddress
                  == Whole.gpuAddress
                  + kFirst,
                "the second allocation follows the first");
  checker.check(Range->getAllocationOffset() == kFirst + kSecond, "the offset advances");

  const VkDeviceSize Rest = Whole.size - kFirst - kSecond;
  checker.check(Range->testAllocation(Rest) && !Range->testAllocation(Rest + 1U),
                "what is left of the range");

  const SwvkResourceBufferInfo Last = Range->alloc(Rest);
  dakt::memset(Last.mapPtr, kByte, Last.size);
  checker.check(!Range->testAllocation(1U) && Range->testAllocation(0U), "the range is full");
}

/// @brief Checks that ranges of the same buffer do not overlap and are reused before new ones
void checkRecycling(test::Checker& checker, fake::Model model) {
  constexpr VkDeviceSize kSize = 512U;

  fake::reset();
  const Rc<SwvkDevice>   Device = fake::createDevice(model);
  const auto             Heap   = makeRc<SwvkResourceDescriptorHeap>(Device.ptr());

  dakt::vector<RangeRef> ranges;
  ranges.push_back(Heap->getRange());

  while (ranges.size() < 2U * kRangeCount) {
    ranges.push_back(Heap->allocRange());
  }

  const auto BaseOf = [&ranges](usize index) -> VkDeviceAddress {
    return ranges[index]->getHeapInfo().gpuAddress;
  };

  bool contiguous = true;

  for (usize i = 0U; i < ranges.size(); i++) {
    const SwvkResourceBufferInfo Info  = ranges[i]->getRangeInfo();
    const VkDeviceSize           Start = ranges[i]->getHeapInfo().reservedSize;

    contiguous                         = contiguous
                                         && BaseOf(i)
                                         == BaseOf(i / kRangeCount * kRangeCount)
                                         && Info.gpuAddress
                                         == BaseOf(i)
                                         + Start
                                         + (Info.size * (i % kRangeCount));
  }

  checker.check(contiguous, "ranges of a buffer follow each other and share its base address");
  checker.check(BaseOf(0U) != BaseOf(kRangeCount), "a second buffer is created when all are used");
  checker.check(Device->getStatCounters().getCtr(SwvkStatCounter::kDescriptorHeapCount) == 2U,
                "both buffers are counted");

  // One range of each buffer is free. The current one is in the second buffer.
  static_cast<void>(ranges[1U]->alloc(kSize));
  static_cast<void>(ranges[kRangeCount + 1U]->alloc(kSize));

  const SwvkResourceDescriptorRange* pFreeA = ranges[1U].ptr();
  const SwvkResourceDescriptorRange* pFreeB = ranges[kRangeCount + 1U].ptr();
  checker.check(pFreeA->isInUse() && pFreeB->isInUse(), "referenced ranges are in use");

  ranges[1U]               = nullptr;
  ranges[kRangeCount + 1U] = nullptr;
  checker.check(!pFreeA->isInUse() && !pFreeB->isInUse(), "other ranges are not in use");
  checker.check(pFreeB->getAllocationOffset() == kSize, "a range is only reset when it is reused");

  const RangeRef Same = Heap->allocRange();
  checker.check(Same.ptr() == pFreeB && Same->getAllocationOffset() == 0U,
                "a range of the current buffer is preferred, and starts out empty");

  const RangeRef Other = Heap->allocRange();
  checker.check(Other.ptr() == pFreeA && Other->getAllocationOffset() == 0U,
                "otherwise any free range is used");
  checker.check(Device->getStatCounters().getCtr(SwvkStatCounter::kDescriptorHeapCount) == 2U,
                "no buffer is created while a range is free");
}

/// @brief Checks that a range keeps the heap and its buffer alive
void checkLifetime(test::Checker& checker) {
  constexpr uint8t kByte = 0x77U;

  fake::reset();

  {
    const Rc<SwvkDevice> Device       = fake::createDevice(fake::Model::kHeap);
    const usize          Before       = fake_memory::state().buffers.size();

    auto                 heap         = makeRc<SwvkResourceDescriptorHeap>(Device.ptr());
    RangeRef             range        = heap->getRange();
    RangeRef             other        = heap->allocRange();

    heap                              = nullptr;
    range                             = nullptr;

    const SwvkResourceBufferInfo Info = other->getRangeInfo();
    dakt::memset(Info.mapPtr, kByte, Info.size);
    checker.check(fake_memory::state().buffers.size() == Before + 1U,
                  "the last range keeps the heap alive");

    other = nullptr;
    checker.check(fake_memory::state().buffers.size() == Before,
                  "the heap goes away with its last range");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

void checkFailure(test::Checker& checker) {
  fake::reset();

  {
    const Rc<SwvkDevice> Device     = fake::createDevice(fake::Model::kHeap);
    const auto           Heap       = makeRc<SwvkResourceDescriptorHeap>(Device.ptr());

    fake_memory::state().heapLimits = {0U, 0U};
    bool failed                     = false;

    try {
      static_cast<void>(Heap->getRange());
    } catch (const SwvkError&) {
      failed = true;
    }

    checker.check(failed, "running out of memory is an error");

    fake_memory::state().heapLimits.clear();
    checker.check(Heap->getRange()->getAllocationOffset() == 0U, "the heap can be used afterwards");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkAllSizes(checker);

  for (const fake::Model Model : {fake::Model::kHeap, fake::Model::kBuffer}) {
    checkAllocation(checker, Model);
    checker.check(fake::isClean(), "nothing is left behind");
    checkRecycling(checker, Model);
    checker.check(fake::isClean(), "nothing is left behind");
  }

  checkLifetime(checker);
  checkFailure(checker);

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
