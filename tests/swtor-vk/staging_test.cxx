/// @file staging_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the staging buffer allocator on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <bit>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string_view>
#include <type_traits>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/staging.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake                             = test::fake::memory;

constexpr VkDeviceSize          kAlignment = 256U;
constexpr VkDeviceSize          kSize      = 4'096U;

constexpr VkMemoryPropertyFlags kMemoryFlags =
  VkMemoryPropertyFlags{VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT} | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

static_assert(!dakt::is_copy_constructible_v<SwvkStagingBuffer>);
static_assert(sizeof(SwvkStagingBufferStats) == 2U * sizeof(VkDeviceSize));

/// @returns A device whose heaps are small enough to be mapped by a test
auto createDevice() -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kLocalHeap = 256U * fake::kMib;
  constexpr VkDeviceSize kHostHeap  = 128U * fake::kMib;

  fake::state()                     = {};

  test::fake::Device device;
  device.heaps = {
   {.size = kLocalHeap, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT},
   { .size = kHostHeap,                              .flags = 0U},
  };
  return fake::createDevice(device);
}

/// @brief Checks that a device that is gone left nothing behind
void checkCleanedUp(test::Checker& checker) {
  checker.check(fake::state().empty(), "every fake object is destroyed");
  checker.check(fake::state().errors == 0U, "Vulkan is used correctly");
}

auto addressOf(const SwvkBufferSlice& slice) -> uintptrt {
  return dakt::bit_cast<uintptrt>(slice.mapPtr(0U));
}

void checkBufferInfo(test::Checker& checker, const SwvkBufferSlice& slice, VkDeviceSize size) {
  const SwvkBufferCreateInfo& Info = slice.bufferInfo();

  // The buffer itself adds the device address usage
  checker.check(Info.usage
                  == (VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                      | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT
                      | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                      | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT),
                "buffer usage");
  checker.check(Info.stages
                  == (VK_PIPELINE_STAGE_TRANSFER_BIT
                      | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                      | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT),
                "pipeline stages");
  checker.check(Info.access == (VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT),
                "access flags");
  checker.check(Info.flags == 0U && Info.size == size, "create flags and buffer size");
  checker.check(slice.buffer()->memFlags() == kMemoryFlags, "memory flags");
}

void checkRules(test::Checker& checker) {
  constexpr VkDeviceSize kSmall = 100U;
  constexpr VkDeviceSize kHalf  = kSize / 2U;

  {
    SwvkStagingBuffer staging(createDevice(), kSize);
    checker.check(fake::state().buffers.empty(), "nothing is allocated up front");
    checker.check(staging.getStatistics().allocatedTotal == 0U, "statistics start at zero");

    const SwvkBufferSlice First = staging.alloc(kSmall);
    checkBufferInfo(checker, First, kSize);
    checker.check(First.offset() == 0U && First.length() == kSmall, "the first slice");

    const SwvkBufferSlice Second = staging.alloc(kSmall);
    checker.check(Second.matchesBuffer(First) && Second.offset() == kAlignment,
                  "slices are aligned to 256 bytes");

    // One byte more than half of the buffer rounds up to more than half
    const SwvkBufferSlice Large = staging.alloc(kHalf + 1U);
    checkBufferInfo(checker, Large, kHalf + 1U);
    checker.check(!Large.matchesBuffer(First) && Large.offset() == 0U,
                  "a large slice has a buffer of its own");

    const SwvkBufferSlice Third = staging.alloc(kHalf);
    checker.check(Third.matchesBuffer(First) && Third.offset() == 2U * kAlignment,
                  "exactly half fits, and large slices leave the shared buffer alone");

    const SwvkBufferSlice Fourth = staging.alloc(kHalf);
    checker.check(!Fourth.matchesBuffer(First) && Fourth.offset() == 0U,
                  "a full buffer is replaced");

    const SwvkBufferSlice Fifth = staging.alloc(kHalf);
    checker.check(Fifth.matchesBuffer(Fourth) && Fifth.offset() == kHalf,
                  "a buffer can be filled to the last byte");

    // Two small slices, one large one that rounds up, and three halves
    constexpr VkDeviceSize kTotal = (2U * kAlignment) + (kHalf + kAlignment) + (3U * kHalf);
    checker.check(staging.getStatistics().allocatedTotal
                    == kTotal
                    && staging.getStatistics().allocatedSinceLastReset
                    == kTotal,
                  "statistics count aligned sizes");

    staging.reset();
    checker.check(staging.getStatistics().allocatedTotal
                    == kTotal
                    && staging.getStatistics().allocatedSinceLastReset
                    == 0U,
                  "a reset only clears the second counter");

    const SwvkBufferSlice Sixth = staging.alloc(1U);
    checker.check(!Sixth.matchesBuffer(Fifth) && Sixth.offset() == 0U, "a reset drops the buffer");
    checker.check(staging.getStatistics().allocatedTotal
                    == kTotal
                    + kAlignment
                    && staging.getStatistics().allocatedSinceLastReset
                    == kAlignment,
                  "counting goes on after a reset");

    // The slices are still valid
    dakt::memset(First.mapPtr(0U), 1, kSmall);
    dakt::memset(Fourth.mapPtr(0U), 2, kHalf);
    checker.check(*static_cast<const uint8t*>(First.mapPtr(0U)) == 1U,
                  "a slice keeps its buffer alive");
  }

  checkCleanedUp(checker);
}

/// @brief Upstream's allocation rules, without the buffers
struct Model {
    VkDeviceSize size        = 0U;
    VkDeviceSize offset      = 0U;
    bool         hasBuffer   = false;
    VkDeviceSize total       = 0U;
    VkDeviceSize resetTotal  = 0U;

    /// Outcome of the last allocation
    bool         ownBuffer   = false;
    bool         newBuffer   = false;
    VkDeviceSize sliceOffset = 0U;

    void         alloc(VkDeviceSize request) {
      const VkDeviceSize Aligned  = (request + kAlignment - 1U) / kAlignment * kAlignment;
      total                      += Aligned;
      ownBuffer                   = 2U * Aligned > size;
      newBuffer                   = !ownBuffer && (!hasBuffer || offset + Aligned > size);

      if (ownBuffer) {
        sliceOffset = 0U;
        return;
      }

      sliceOffset = newBuffer ? 0U : offset;
      offset      = sliceOffset + Aligned;
      hasBuffer   = true;
    }

    void reset() {
      hasBuffer  = false;
      offset     = 0U;
      resetTotal = total;
    }
};

/// @brief Compares many requests with the model
/// @param size Size of the staging buffer
/// @param step Odd number that the request sizes are derived from
void checkSequence(test::Checker& checker, VkDeviceSize size, VkDeviceSize step) {
  constexpr uint32t kRequests    = 5'000U;
  constexpr uint32t kResetPeriod = 97U;
  constexpr usize   kKept        = 32U;

  {
    SwvkStagingBuffer            staging(createDevice(), size);
    Model                        model{.size = size};

    dakt::deque<SwvkBufferSlice> kept;
    SwvkBufferSlice              shared;
    VkDeviceSize                 value = 0U;

    for (uint32t i = 0U; i < kRequests; i++) {
      if (i % kResetPeriod == kResetPeriod - 1U) {
        staging.reset();
        model.reset();
      }

      // Mostly small requests, up to a bit more than half of the buffer. Includes size 0.
      value                         += step;
      const VkDeviceSize    Limit    = (size / (1U + (i % 4U))) + 1U;
      const VkDeviceSize    Request  = value % Limit;

      const SwvkBufferSlice Slice    = staging.alloc(Request);
      model.alloc(Request);

      checker.check(Slice.length() == Request && Slice.offset() == model.sliceOffset,
                    "range of the slice");
      checker.check(Slice.bufferInfo().size == (model.ownBuffer ? Request : size),
                    "size of the buffer");

      if (!model.ownBuffer) {
        checker.check(Slice.matchesBuffer(shared) != model.newBuffer,
                      "a new buffer is only used if the old one is full");
        shared = Slice;
      }

      // Not the mapped address: Vulkan only aligns that to 64 bytes
      checker.check(Slice.getSliceInfo().offset % kAlignment == 0U,
                    "alignment in the Vulkan buffer");

      bool overlaps = false;
      for (const SwvkBufferSlice& other : kept) {
        overlaps |= addressOf(Slice)
                    < addressOf(other)
                    + other.length()
                    && addressOf(other)
                    < addressOf(Slice)
                    + Request;
      }
      checker.check(!overlaps, "slices do not overlap");

      kept.push_back(Slice);
      if (kept.size() > kKept) {
        kept.pop_front();
      }

      const SwvkStagingBufferStats Stats = staging.getStatistics();
      checker.check(Stats.allocatedTotal
                      == model.total
                      && Stats.allocatedSinceLastReset
                      == model.total
                      - model.resetTotal,
                    "statistics");
    }
  }

  checkCleanedUp(checker);
}

auto run() -> int {
  test::Checker          checker;

  constexpr VkDeviceSize kUnalignedSize = 1'000U;
  constexpr VkDeviceSize kLargeSize     = 65'536U;
  constexpr VkDeviceSize kStep          = 7'919U;
  constexpr VkDeviceSize kLargeStep     = 104'729U;

  fake::install();

  checkRules(checker);
  checkSequence(checker, kSize, kStep);
  checkSequence(checker, kUnalignedSize, kStep);
  checkSequence(checker, kLargeSize, kLargeStep);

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
