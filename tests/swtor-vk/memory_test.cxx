/// @file memory_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the memory allocator, on a fake driver where it needs a device
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <span>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/allocator.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/memory.hxx>
#include <util/error.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::memory;

using fake::kMib;
using test::fake::kGib;

constexpr VkDeviceSize kViewOffset = 512U;
constexpr VkDeviceSize kViewSize   = 4'096U;

void                   checkBufferViewKey(test::Checker& checker) {
  const SwvkBufferViewKey Key = {
   .format = VK_FORMAT_R32_UINT,
   .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
   .offset = kViewOffset,
   .size   = kViewSize,
  };

  // The hash upstream computes: the members in declaration order
  SwvkHashState expected;
  expected.add(static_cast<uint32t>(VK_FORMAT_R32_UINT));
  expected.add(static_cast<uint32t>(VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT));
  expected.add(kViewOffset);
  expected.add(kViewSize);

  checker.check(Key.hash() == expected.value(), "buffer view key hash matches upstream");

  SwvkBufferViewKey other = Key;
  checker.check(Key.eq(other), "equal buffer view keys");

  other.size += 1U;
  checker.check(!Key.eq(other) && Key.hash() != other.hash(), "the size is part of the key");

  other       = Key;
  other.usage = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
  checker.check(!Key.eq(other), "the usage is part of the key");

  dakt::unordered_set<SwvkBufferViewKey, SwvkHash, SwvkEq> set;
  set.insert(Key);
  set.insert(Key);
  set.insert(other);
  checker.check(set.size() == 2U, "works as an unordered container key");
}

void checkImageViewKey(test::Checker& checker) {
  constexpr uint8t             kMipIndex   = 2U;
  constexpr uint8t             kMipCount   = 5U;
  constexpr uint16t            kLayerIndex = 3U;
  constexpr uint16t            kLayerCount = 6U;
  constexpr uint32t            kCountShift = 16U;

  constexpr VkComponentMapping kMapping    = {
   .r = VK_COMPONENT_SWIZZLE_B,
   .g = VK_COMPONENT_SWIZZLE_ONE,
   .b = VK_COMPONENT_SWIZZLE_R,
   .a = VK_COMPONENT_SWIZZLE_ZERO,
  };

  // Four bits per component, red in the lowest, as upstream packs it
  constexpr uint32t kSwizzleBits = 4U;
  constexpr uint32t kPacked =
    static_cast<uint32t>(VK_COMPONENT_SWIZZLE_B)
    | (static_cast<uint32t>(VK_COMPONENT_SWIZZLE_ONE) << kSwizzleBits)
    | (static_cast<uint32t>(VK_COMPONENT_SWIZZLE_R) << (2U * kSwizzleBits))
    | (static_cast<uint32t>(VK_COMPONENT_SWIZZLE_ZERO) << (3U * kSwizzleBits));

  static_assert(SwvkImageViewKey::packSwizzle(kMapping) == kPacked);

  const SwvkImageViewKey Key = {
   .viewType          = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
   .usage             = VK_IMAGE_USAGE_SAMPLED_BIT,
   .format            = VK_FORMAT_R8G8B8A8_UNORM,
   .layout            = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
   .aspects           = VK_IMAGE_ASPECT_COLOR_BIT,
   .allowTypeMismatch = VK_FALSE,
   .mipIndex          = kMipIndex,
   .mipCount          = kMipCount,
   .layerIndex        = kLayerIndex,
   .layerCount        = kLayerCount,
   .packedSwizzle     = SwvkImageViewKey::packSwizzle(kMapping),
  };

  const VkComponentMapping Unpacked = Key.unpackSwizzle();
  checker.check(Unpacked.r
                  == kMapping.r
                  && Unpacked.g
                  == kMapping.g
                  && Unpacked.b
                  == kMapping.b
                  && Unpacked.a
                  == kMapping.a,
                "swizzle round trip");

  SwvkHashState expected;
  expected.add(static_cast<uint32t>(VK_IMAGE_VIEW_TYPE_2D_ARRAY));
  expected.add(static_cast<uint32t>(VK_IMAGE_USAGE_SAMPLED_BIT));
  expected.add(static_cast<uint32t>(VK_FORMAT_R8G8B8A8_UNORM));
  expected.add(static_cast<uint32t>(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  expected.add(static_cast<uint32t>(VK_IMAGE_ASPECT_COLOR_BIT));
  expected.add(VK_FALSE);
  expected.add(uint32t{kMipIndex} | (uint32t{kMipCount} << kCountShift));
  expected.add(uint32t{kLayerIndex} | (uint32t{kLayerCount} << kCountShift));
  expected.add(kPacked);

  checker.check(Key.hash() == expected.value(), "image view key hash matches upstream");

  SwvkImageViewKey other = Key;
  checker.check(Key.eq(other), "equal image view keys");

  other.layerCount += 1U;
  checker.check(!Key.eq(other) && Key.hash() != other.hash(), "the layers are part of the key");

  other                   = Key;
  other.allowTypeMismatch = VK_TRUE;
  checker.check(!Key.eq(other), "the type mismatch flag is part of the key");

  const SwvkImageViewKey Default;
  checker.check(Default.viewType
                  == VK_IMAGE_VIEW_TYPE_MAX_ENUM
                  && Default.allowTypeMismatch
                  == VK_TRUE
                  && Default.packedSwizzle
                  == 0U,
                "defaults are upstream's");
}

void checkSharingMode(test::Checker& checker) {
  constexpr uint32t         kGraphicsFamily = 0U;
  constexpr uint32t         kTransferFamily = 2U;

  const SwvkSharingModeInfo Exclusive       = {
   .queueFamilies = {kGraphicsFamily, kGraphicsFamily}
  };
  const SwvkSharingModeInfo Concurrent = {
   .queueFamilies = {kGraphicsFamily, kTransferFamily}
  };

  auto bufferInfo = vk::makeStruct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
  Exclusive.fill(bufferInfo);
  checker.check(bufferInfo.sharingMode
                  == VK_SHARING_MODE_EXCLUSIVE
                  && bufferInfo.queueFamilyIndexCount
                  == 0U
                  && bufferInfo.pQueueFamilyIndices
                  == nullptr,
                "one queue family is exclusive and lists no families");

  auto imageInfo = vk::makeStruct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
  Concurrent.fill(imageInfo);
  checker.check(imageInfo.sharingMode
                  == VK_SHARING_MODE_CONCURRENT
                  && imageInfo.queueFamilyIndexCount
                  == 2U
                  && imageInfo.pQueueFamilyIndices
                  == Concurrent.queueFamilies.data(),
                "two queue families are concurrent and listed");
}

void checkCacheSizes(test::Checker& checker) {
  using Cache                 = SwvkLocalAllocationCache;

  constexpr uint32t kWordBits = 64U;

  static_assert(Cache::kMinSize == SwvkPoolAllocator::kMinSize);
  static_assert(Cache::kMaxSize == Cache::kMinSize << (Cache::kPoolCount - 1U));
  static_assert(Cache::computePoolIndex(0U) == 0U);
  static_assert(Cache::computePoolIndex(Cache::kMaxSize) == Cache::kPoolCount - 1U);

  bool indexMatches            = true;
  bool countMatches            = true;
  bool sizeFits                = true;

  // Every size up to past the largest cached one, in steps that hit and straddle the powers of
  // two
  constexpr VkDeviceSize kStep = 37U;

  for (VkDeviceSize size = 0U; size <= 2U * Cache::kMaxSize; size += kStep) {
    // Upstream: 64 - lzcnt((max(size, MinSize) - 1) / MinSize)
    const VkDeviceSize Units    = (dakt::max(size, Cache::kMinSize) - 1U) / Cache::kMinSize;
    const uint32t      Expected = kWordBits - static_cast<uint32t>(dakt::countl_zero(Units));
    const uint32t      Index    = Cache::computePoolIndex(size);

    indexMatches                = indexMatches && Index == Expected;

    // Upstream: max((PoolCapacityInBytes / MinSize) >> poolIndex, 1)
    const auto Count =
      static_cast<uint32t>((Cache::kPoolCapacityInBytes / Cache::kMinSize) >> Expected);
    countMatches =
      countMatches && Cache::computePreferredAllocationCount(size) == dakt::max(Count, 1U);

    // The size class holds the size, and the one below it does not
    const VkDeviceSize ClassSize = Cache::computeAllocationSize(Index);
    sizeFits = sizeFits && ClassSize >= size && (Index == 0U || ClassSize / 2U < size);
  }

  checker.check(indexMatches, "pool index matches upstream for every size");
  checker.check(countMatches, "preferred allocation count matches upstream for every size");
  checker.check(sizeFits, "a size class is the smallest that holds the size");
}

/// @brief Counts its live instances
class Counted {

  public:
    Counted(int& alive, int value) noexcept
        : m_alive(&alive)
        , m_value(value) {
      ++*m_alive;
    }

    ~Counted() { --*m_alive; }

    Counted(const Counted&)                                  = delete;
    Counted(Counted&&)                                       = delete;
    auto               operator=(const Counted&) -> Counted& = delete;
    auto               operator=(Counted&&) -> Counted&      = delete;

    [[nodiscard]] auto value() const noexcept -> int { return m_value; }

  private:
    int* m_alive;
    int  m_value;
};

void checkObjectPool(test::Checker& checker) {
  using Pool = SwvkObjectPool<Counted>;

  int alive  = 0;

  {
    Pool     pool;

    Counted* pFirst  = pool.create(alive, 1);
    Counted* pSecond = pool.create(alive, 2);

    checker.check(alive == 2 && pFirst->value() == 1 && pSecond->value() == 2 && pFirst != pSecond,
                  "create constructs distinct objects");

    pool.free(pFirst);
    checker.check(alive == 1, "free destroys the object");

    Counted* pReused = pool.create(alive, 3);
    checker.check(pReused == pFirst && pReused->value() == 3, "freed storage is used again");

    // More objects than one block holds
    dakt::vector<Counted*> objects;
    objects.reserve(2U * Pool::kBlockCapacity);

    for (usize i = 0U; i < 2U * Pool::kBlockCapacity; i++) {
      objects.push_back(pool.create(alive, static_cast<int>(i)));
    }

    bool                                distinct = true;
    bool                                intact   = pSecond->value() == 2 && pReused->value() == 3;

    const dakt::unordered_set<Counted*> Unique(objects.begin(), objects.end());
    distinct =
      Unique.size() == objects.size() && !Unique.contains(pSecond) && !Unique.contains(pReused);

    for (usize i = 0U; i < objects.size(); i++) {
      intact = intact && objects[i]->value() == static_cast<int>(i);
    }

    checker.check(distinct, "objects from several blocks are distinct");
    checker.check(intact, "objects keep their values while the pool grows");

    for (Counted* pObject : objects) {
      pool.free(pObject);
    }

    pool.free(pSecond);
    pool.free(pReused);
  }

  checker.check(alive == 0, "every object is destroyed once");
}

void checkFlags(test::Checker& checker) {
  // The bit positions are upstream's enumerator values
  constexpr uint32t kImportedBit        = 5U;
  constexpr uint32t kNoSuballocationBit = 4U;

  checker.check(SwvkAllocationFlags(SwvkAllocationFlag::kImported).raw()
                  == 1U
                  << kImportedBit
                  && SwvkAllocationFlags(SwvkAllocationFlag::kOwnsMemory).raw()
                  == 1U,
                "allocation flag bits are upstream's");
  checker.check(SwvkAllocationModes(SwvkAllocationMode::kNoSuballocation).raw()
                  == 1U
                  << kNoSuballocationBit
                  && SwvkAllocationModes(SwvkAllocationMode::kNoFallback).raw()
                  == 1U,
                "allocation mode bits are upstream's");

  const SwvkAllocationInfo Info;
  checker.check(Info.mode.isClear() && Info.properties == 0U && Info.resourceCookie == 0U,
                "allocation info starts out empty");

  static_assert(alignof(SwvkResourceAllocation) == kCacheLineSize);
  // A pool starts with chunks of 4 MiB, as upstream, but the largest have 64 and not 256 MiB
  constexpr VkDeviceSize kChunkSizeRatio = 16U;
  static_assert(
    SwvkMemoryPool::kMinChunkSize * kChunkSizeRatio == SwvkPageAllocator::kMaxChunkSize);
}

constexpr VkMemoryPropertyFlags kVidmem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kSysmem =
  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr VkMemoryPropertyFlags kCachedSysmem = kSysmem | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
constexpr VkMemoryPropertyFlags kMappedVidmem = kSysmem | kVidmem;

constexpr VkBufferUsageFlags    kVertexUsage  = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                                                | VK_BUFFER_USAGE_TRANSFER_DST_BIT
                                                | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

/// Memory types of the default fake device
constexpr uint32t      kVidmemType            = 0U;
constexpr uint32t      kSysmemType            = 1U;

constexpr VkDeviceSize kKib                   = 1'024U;
constexpr VkDeviceSize kGlobalAlignment       = 256U;
constexpr VkDeviceSize kMinChunk              = SwvkMemoryPool::kMinChunkSize;
constexpr VkDeviceSize kMaxChunk              = SwvkMemoryPool::kMaxChunkSize;
/// Largest chunk of the mapped pools on a large heap
constexpr VkDeviceSize kMaxMappedChunk        = kMaxChunk / 4U;

/// @brief A device on the fake driver, and an allocator on that device
struct Fixture {
    explicit Fixture(const test::fake::Device& fakeDevice = {}, const char* config = "")
        : device(fake::createDevice(fakeDevice, config))
        , allocator(device.ptr()) {}

    Rc<SwvkDevice>      device;
    SwvkMemoryAllocator allocator;

    /// @brief Creates a buffer without a cache
    [[nodiscard]] auto buffer(VkDeviceSize          size,
                              VkMemoryPropertyFlags properties,
                              SwvkAllocationModes   mode  = {},
                              VkBufferUsageFlags    usage = kVertexUsage,
                              VkBufferCreateFlags   flags = 0U) -> Rc<SwvkResourceAllocation> {
      return allocator.createBufferResource(makeBufferInfo(size, usage, flags),
                                            {
                                             .resourceCookie = 1U,
                                             .properties     = properties,
                                             .mode           = mode,
                                            },
                                            nullptr);
    }

    /// @brief Creates a square image with four bytes per texel
    [[nodiscard]] auto image(uint32t               size,
                             VkMemoryPropertyFlags properties,
                             SwvkAllocationModes   mode  = {},
                             VkImageCreateFlags    flags = 0U) -> Rc<SwvkResourceAllocation> {
      return allocator.createImageResource(makeImageInfo(size, flags),
                                           {
                                            .resourceCookie = 1U,
                                            .properties     = properties,
                                            .mode           = mode,
                                           },
                                           nullptr);
    }

    [[nodiscard]] static auto makeBufferInfo(VkDeviceSize        size,
                                             VkBufferUsageFlags  usage,
                                             VkBufferCreateFlags flags) -> VkBufferCreateInfo {
      auto info  = vk::makeStruct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
      info.flags = flags;
      info.size  = size;
      info.usage = usage;
      return info;
    }

    [[nodiscard]] static auto makeImageInfo(uint32t size, VkImageCreateFlags flags)
      -> VkImageCreateInfo {
      auto info        = vk::makeStruct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
      info.flags       = flags;
      info.imageType   = VK_IMAGE_TYPE_2D;
      info.format      = VK_FORMAT_R8G8B8A8_UNORM;
      info.extent      = {.width = size, .height = size, .depth = 1U};
      info.mipLevels   = 1U;
      info.arrayLayers = 1U;
      info.samples     = VK_SAMPLE_COUNT_1_BIT;
      info.tiling      = VK_IMAGE_TILING_OPTIMAL;
      info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT;
      return info;
    }
};

/// @brief Forgets everything that the last test did to the fake driver
void resetDriver() {
  fake::state()                        = {};
  test::fake::descriptor_info::state() = {};
}

/// @brief Checks that the last test left nothing behind and did not misuse Vulkan
void checkLeaks(test::Checker& checker) {
  checker.check(fake::state().empty(), "every Vulkan object is destroyed");
  checker.check(fake::state().errors == 0U, "Vulkan is used correctly");
  resetDriver();
}

/// @returns The fake memory object that an allocation is in
auto memoryOf(const Rc<SwvkResourceAllocation>& allocation) -> const fake::Memory& {
  return fake::fromHandle<fake::Memory>(allocation->getMemoryInfo().memory);
}

/// @returns The fake buffer that an allocation uses
auto bufferOf(const Rc<SwvkResourceAllocation>& allocation) -> const fake::Buffer& {
  return fake::fromHandle<fake::Buffer>(allocation->getBufferInfo().buffer);
}

auto hasFlag(const Rc<SwvkResourceAllocation>& allocation, SwvkAllocationFlag flag) -> bool {
  return allocation->flags().test(flag);
}

/// @returns Whether @p fn throws @ref SwvkError
template <typename Fn> auto throwsError(const Fn& fn) -> bool {
  try {
    fn();
  } catch (const SwvkError&) {
    return true;
  }

  return false;
}

/// @brief Runs the periodic tasks after waiting long enough for them to be due again
void runTimedTasks(SwvkMemoryAllocator& allocator) {
  constexpr dakt::chrono::milliseconds kWait(510);

  dakt::this_thread::sleep_for(kWait);
  allocator.performTimedTasks();
}

void checkSuballocation(test::Checker& checker) {
  constexpr VkDeviceSize kSize = 1'000U;

  {
    Fixture    fixture;
    auto       first  = fixture.buffer(kSize, kVidmem);
    const auto Second = fixture.buffer(kSize, kVidmem);

    checker.check(fake::state().memories.size()
                    == 1U
                    && memoryOf(first).size
                    == kMinChunk
                    && memoryOf(first).typeIndex
                    == kVidmemType
                    && memoryOf(first).deviceAddress,
                  "small buffers share one chunk of the smallest size");

    const SwvkResourceBufferInfo A = first->getBufferInfo();
    const SwvkResourceBufferInfo B = Second->getBufferInfo();

    checker.check(A.buffer
                    == B.buffer
                    && fake::state().buffers.size()
                    == 1U
                    && bufferOf(first).size
                    == kMinChunk,
                  "they share the global buffer of the chunk");
    checker.check(A.size == align(kSize, kGlobalAlignment) && B.size == A.size,
                  "sizes are aligned");
    checker.check(A.offset
                    % kGlobalAlignment
                    == 0U
                    && B.offset
                    % kGlobalAlignment
                    == 0U
                    && (A.offset + A.size <= B.offset || B.offset + B.size <= A.offset),
                  "ranges are aligned and do not overlap");
    checker.check(A.gpuAddress
                    == memoryOf(first).address
                    + A.offset
                    && B.gpuAddress
                    == memoryOf(first).address
                    + B.offset,
                  "addresses are those of the ranges");
    checker.check(fixture.allocator.describeAddress(B.gpuAddress + 1U)
                    == dakt::format("In a chunk of memory type {}, 0x{:x} of 0x{:x} bytes, in a "
                                    "buffer with 0x{:x} bytes at 0x{:x}",
                                    kVidmemType,
                                    B.offset + 1U,
                                    kMinChunk,
                                    B.size,
                                    B.offset),
                  "an address leads to the buffer that is there");
    checker.check(fixture.allocator.describeAddress(memoryOf(first).address + kMinChunk - 1U)
                    == dakt::format("In a chunk of memory type {}, 0x{:x} of 0x{:x} bytes",
                                    kVidmemType,
                                    kMinChunk - 1U,
                                    kMinChunk),
                  "or to a part of the chunk without one");
    checker.check(fixture.allocator.describeAddress(memoryOf(first).address + kMinChunk)
                    == "Not in a chunk of memory",
                  "or to nothing");
    checker.check(
      first->getMemoryInfo().offset == A.offset && first->getMemoryProperties() == kVidmem,
      "memory info");
    checker.check(A.mapPtr == nullptr && first->mapPtr() == nullptr, "video memory is not mapped");
    checker.check(hasFlag(first, SwvkAllocationFlag::kCanMove)
                    && !hasFlag(first, SwvkAllocationFlag::kOwnsBuffer)
                    && !hasFlag(first, SwvkAllocationFlag::kOwnsMemory),
                  "a suballocated resource can move and owns nothing");

    const SwvkMemoryStats Stats = fixture.allocator.getMemoryStats(0U);
    checker.check(Stats.memoryAllocated == kMinChunk && Stats.memoryUsed == A.size + B.size,
                  "allocated and used memory");

    first             = nullptr;
    const auto Reused = fixture.buffer(kSize, kVidmem);
    checker.check(Reused->getBufferInfo().offset == A.offset, "a freed range is used again");

    // Larger than the pool allocator handles, with an alignment of several pages
    constexpr VkDeviceSize     kLargeSize   = 100U * kKib;
    constexpr VkDeviceSize     kAlignment   = 256U * kKib;

    const VkMemoryRequirements Requirements = {
     .size           = kLargeSize,
     .alignment      = kAlignment,
     .memoryTypeBits = 1U << kVidmemType,
    };

    const auto Aligned =
      fixture.allocator.allocateMemory(Requirements, {.properties = kVidmem, .mode = {}});
    checker.check(Aligned->getMemoryInfo().offset
                    % kAlignment
                    == 0U
                    && Aligned->getMemoryInfo().size
                    == align(kLargeSize, kAlignment)
                    && !hasFlag(Aligned, SwvkAllocationFlag::kCanMove),
                  "large alignments are honored, and memory without a cookie cannot move");
  }

  checkLeaks(checker);
}

void checkChunkGrowth(test::Checker& checker) {
  constexpr usize        kChunks = 5U;
  constexpr VkDeviceSize kSize   = kMib;

  {
    Fixture                                  fixture;
    dakt::vector<Rc<SwvkResourceAllocation>> buffers;

    // Upstream: the next chunk is twice as large once the pool holds twice the chunk size
    dakt::vector<VkDeviceSize> expected;
    VkDeviceSize               allocated = 0U;
    VkDeviceSize               nextSize  = kMinChunk;

    for (usize i = 0U; i < kChunks; i++) {
      expected.push_back(nextSize);
      allocated += nextSize;
      nextSize  *= nextSize < kMaxChunk && nextSize <= allocated / 2U ? 2U : 1U;
    }

    for (VkDeviceSize used = 0U; used < allocated; used += kSize) {
      buffers.push_back(fixture.buffer(kSize, kVidmem));
    }

    SwvkMemoryAllocationStats stats;
    fixture.allocator.getAllocationStats(stats);

    checker.check(dakt::ranges::equal(stats.chunks, expected, {}, &SwvkMemoryChunkStats::capacity),
                  "chunk sizes grow as upstream's");

    const SwvkMemoryTypeStats& type = stats.memoryTypes[kVidmemType];
    checker.check(type.allocated
                    == allocated
                    && type.used
                    == allocated
                    && type.chunkIndex
                    == 0U
                    && type.chunkCount
                    == kChunks
                    && type.properties.propertyFlags
                    == kVidmem,
                  "statistics of a memory type");
    checker.check(stats.memoryTypes[kSysmemType].chunkCount
                    == 0U
                    && stats.memoryTypes[kSysmemType].chunkIndex
                    == kChunks,
                  "statistics of an unused memory type");

    // Free one buffer: its pages show up as free in the mask of the chunk
    buffers.front() = nullptr;
    fixture.allocator.getAllocationStats(stats);

    constexpr auto kPages    = static_cast<int>(kSize / SwvkPageAllocator::kPageSize);
    int            usedPages = 0;

    for (const uint32t Mask : stats.pageMasks) {
      usedPages += dakt::popcount(Mask);
    }

    checker.check(usedPages == kPages * static_cast<int>(buffers.size() - 1U),
                  "the page masks count every used page");
    checker.check(dakt::ranges::all_of(stats.chunks,
                                       [](const SwvkMemoryChunkStats& chunk) -> bool {
                                         return chunk.active
                                                && !chunk.mapped
                                                && chunk.pageCount
                                                == chunk.capacity
                                                / SwvkPageAllocator::kPageSize;
                                       })
                    && dakt::ranges::is_sorted(stats.chunks, {}, &SwvkMemoryChunkStats::cookie),
                  "statistics of the chunks");
  }

  checkLeaks(checker);
}

void checkLargeAllocations(test::Checker& checker) {
  // Upstream: a chunk in video memory has to have room for four resources of the size
  constexpr VkDeviceSize kLargestInChunk = kMaxChunk / 4U;

  {
    Fixture    fixture;
    const auto InChunk = fixture.buffer(kLargestInChunk, kVidmem);
    checker.check(
      memoryOf(InChunk).size == kMaxChunk && !hasFlag(InChunk, SwvkAllocationFlag::kOwnsMemory),
      "a quarter of the largest chunk is suballocated");

    // Does not fit into what is left of the chunk
    auto dedicated = fixture.buffer(kMaxChunk - kMib, kVidmem);
    checker.check(memoryOf(dedicated).size
                    == kMaxChunk
                    - kMib
                    && dedicated->getMemoryInfo().offset
                    == 0U
                    && hasFlag(dedicated, SwvkAllocationFlag::kOwnsMemory)
                    && hasFlag(dedicated, SwvkAllocationFlag::kOwnsBuffer)
                    && hasFlag(dedicated, SwvkAllocationFlag::kCanMove),
                  "a larger size gets memory of its own");
    checker.check(fixture.allocator.getMemoryStats(0U).memoryAllocated == (2U * kMaxChunk) - kMib,
                  "memory of its own is counted");

    dedicated = nullptr;
    checker.check(fake::state().memories.size()
                    == 1U
                    && fixture.allocator.getMemoryStats(0U).memoryAllocated
                    == kMaxChunk,
                  "and is freed right away");

    // Mapped: one resource may fill a chunk
    const auto Mapped = fixture.buffer(kMaxMappedChunk, kSysmem);
    const auto Larger = fixture.buffer(kMaxMappedChunk + kMib, kSysmem);
    checker.check(!hasFlag(Mapped, SwvkAllocationFlag::kOwnsMemory)
                    && hasFlag(Larger, SwvkAllocationFlag::kOwnsMemory)
                    && Larger->mapPtr()
                    == memoryOf(Larger).mapPtr
                    && !hasFlag(Larger, SwvkAllocationFlag::kCanMove),
                  "mapped memory of its own starts past the size of a chunk");
  }

  checkLeaks(checker);
}

/// @returns The bytes of a mapped allocation
auto mappedBytes(const Rc<SwvkResourceAllocation>& allocation) -> dakt::span<dakt::byte> {
  const SwvkResourceBufferInfo Info = allocation->getBufferInfo();
  return {static_cast<dakt::byte*>(Info.mapPtr), Info.size};
}

void checkMappedMemory(test::Checker& checker) {
  constexpr VkDeviceSize kSize = 4U * kKib;
  constexpr dakt::byte   kFirstValue{0x11U};
  constexpr dakt::byte   kSecondValue{0x22U};

  const auto             IsFilled = [](const auto& allocation, dakt::byte value) -> bool {
    return dakt::ranges::all_of(mappedBytes(allocation),
                                [value](dakt::byte item) -> bool { return item == value; });
  };

  {
    Fixture    fixture;
    const auto First  = fixture.buffer(kSize, kSysmem);
    const auto Second = fixture.buffer(kSize, kSysmem);

    checker.check(memoryOf(First).typeIndex
                    == kSysmemType
                    && memoryOf(First).size
                    == kMaxMappedChunk
                    && memoryOf(First).mapPtr
                    != nullptr,
                  "uncached system memory starts with a full-sized, mapped chunk");
    checker.check(!hasFlag(First, SwvkAllocationFlag::kCanMove), "mapped memory cannot move");

    dakt::ranges::fill(mappedBytes(First), kFirstValue);
    dakt::ranges::fill(mappedBytes(Second), kSecondValue);
    checker.check(IsFilled(First, kFirstValue) && IsFilled(Second, kSecondValue),
                  "mapped ranges are separate memory");

    // Not mapped, although the memory type could be
    const auto Unmapped = fixture.buffer(kSize, 0U);
    checker.check(memoryOf(Unmapped).typeIndex
                    == kSysmemType
                    && Unmapped->mapPtr()
                    == nullptr
                    && memoryOf(Unmapped).size
                    == kMinChunk,
                  "without the host-visible flag, system memory comes from the unmapped pool");

    SwvkMemoryAllocationStats stats;
    fixture.allocator.getAllocationStats(stats);
    checker.check(stats.chunks.size() == 2U && !stats.chunks[0].mapped && stats.chunks[1].mapped,
                  "statistics tell the two pools apart");
  }

  checkLeaks(checker);

  {
    Fixture    fixture({}, "swvk.zeroMappedMemory = True");
    auto       first  = fixture.buffer(kSize, kSysmem);
    void*      pFirst = first->mapPtr();

    const bool bZero  = IsFilled(first, dakt::byte{0U});
    dakt::ranges::fill(mappedBytes(first), kFirstValue);
    first             = nullptr;

    const auto Reused = fixture.buffer(kSize, kSysmem);
    checker.check(bZero && Reused->mapPtr() == pFirst && IsFilled(Reused, dakt::byte{0U}),
                  "mapped memory is cleared if the option is set");
  }

  checkLeaks(checker);

  {
    Fixture fixture;
    fake::state().mapFailures = 1U;
    checker.check(
      throwsError([&fixture]() -> void { static_cast<void>(fixture.buffer(kSize, kSysmem)); }),
      "failing to map memory throws");

    // As upstream, the memory that could not be mapped is lost
    checker.check(fake::state().memories.size() == 1U, "the unmapped memory is leaked");
  }

  resetDriver();
}

void checkModes(test::Checker& checker) {
  constexpr VkDeviceSize kSize = 64U * kKib;

  {
    Fixture fixture;
    checker.check(fixture.buffer(kSize, kVidmem, SwvkAllocationMode::kNoAllocation)
                    == nullptr
                    && fake::state().memories.empty(),
                  "kNoAllocation does not create a chunk");

    // The fallback of a request without kNoFallback looks for free system memory as well
    const auto System   = fixture.buffer(kSize, 0U);
    const auto Fallback = fixture.buffer(kSize, kVidmem, SwvkAllocationMode::kNoAllocation);
    checker.check(
      memoryOf(Fallback).typeIndex
        == kSysmemType
        && hasFlag(Fallback, SwvkAllocationFlag::kFallback)
        && fixture.buffer(
          kSize, kVidmem, {SwvkAllocationMode::kNoAllocation, SwvkAllocationMode::kNoFallback})
        == nullptr,
      "kNoAllocation falls back to existing chunks only, kNoFallback does not");

    const auto Local = fixture.buffer(kSize, kVidmem);
    const auto More  = fixture.buffer(kSize, kVidmem, SwvkAllocationMode::kNoAllocation);
    checker.check(&memoryOf(More) == &memoryOf(Local), "kNoAllocation uses existing chunks");

    const auto Evicted = fixture.buffer(kSize, kVidmem, SwvkAllocationMode::kNoDeviceMemory);
    checker.check(memoryOf(Evicted).typeIndex
                    == kSysmemType
                    && Evicted->mapPtr()
                    == nullptr
                    && hasFlag(Evicted, SwvkAllocationFlag::kCanMove),
                  "kNoDeviceMemory places a resource in system memory");
  }

  checkLeaks(checker);
}

void checkFailures(test::Checker& checker) {
  constexpr VkDeviceSize kSize = 8U * kMib;

  {
    // No room for a chunk that holds four resources, but for one that holds two
    fake::state().heapLimits = {(3U * kSize) - kMib};

    Fixture    fixture;
    const auto First = fixture.buffer(kSize, kVidmem);
    checker.check(memoryOf(First).size == 2U * kSize && memoryOf(First).typeIndex == kVidmemType,
                  "a smaller chunk is tried if memory runs out");

    const auto Second = fixture.buffer(kSize, kVidmem);
    checker.check(&memoryOf(Second) == &memoryOf(First), "the smaller chunk is used up");

    checker.check(fixture.buffer(kSize, kVidmem, SwvkAllocationMode::kNoFallback) == nullptr,
                  "kNoFallback fails if video memory runs out");

    const auto Fallback = fixture.buffer(kSize, kVidmem);
    checker.check(memoryOf(Fallback).typeIndex
                    == kSysmemType
                    && hasFlag(Fallback, SwvkAllocationFlag::kFallback)
                    && Fallback->getMemoryProperties()
                    == kSysmem,
                  "otherwise system memory is used");
  }

  checkLeaks(checker);

  {
    // Both the first attempt and the one after freeing unused chunks
    Fixture fixture;
    fake::state().allocateFailures = 1U;
    const auto Retried             = fixture.buffer(kSize, kVidmem);
    checker.check(fake::state().allocateCalls == 2U && memoryOf(Retried).size == 4U * kSize,
                  "an allocation is tried twice");

    fake::state().heapLimits = {0U, 0U};
    checker.check(fixture.buffer(kMaxChunk, kVidmem) == nullptr, "no memory left gives null");
    checker.check(fixture.image(4U * kKib, kVidmem) == nullptr && fake::state().images.empty(),
                  "no memory left gives no image");
  }

  checkLeaks(checker);
}

/// @returns Upstream's budget of a video memory heap: the reported budget without what the driver
///          uses, and without 1% of the heap, but at least 4 and at most 256 MiB
auto expectedBudget(VkDeviceSize heapSize, VkDeviceSize budget, VkDeviceSize usage)
  -> VkDeviceSize {
  constexpr VkDeviceSize kPercent = 100U;

  const VkDeviceSize     Free     = dakt::min(budget - dakt::min(budget, usage), heapSize);
  const VkDeviceSize     Reserved = dakt::clamp(heapSize / kPercent, 4U * kMib, 256U * kMib);
  return Free - dakt::min(Reserved, Free);
}

void checkBudget(test::Checker& checker) {
  constexpr VkDeviceSize kReported = 200U * kMib;
  constexpr VkDeviceSize kUsage    = 10U * kMib;

  test::fake::Device     device;
  device.heapUsage = kUsage;

  {
    fake::state().heapBudgets = {kReported};

    Fixture            fixture(device);
    const VkDeviceSize Budget = expectedBudget(device.heaps[0].size, kReported, kUsage);

    checker.check(fixture.allocator.getMemoryStats(0U).memoryBudget == Budget,
                  "the budget of video memory leaves some memory unused");
    checker.check(
      fixture.allocator.getMemoryStats(1U).memoryBudget == (device.heaps[1].size / 2U) - kUsage,
      "the budget of system memory does not");

    dakt::vector<Rc<SwvkResourceAllocation>> buffers;

    while (buffers.empty() || !hasFlag(buffers.back(), SwvkAllocationFlag::kFallback)) {
      buffers.push_back(fixture.buffer(kMib, kVidmem));
    }

    const VkDeviceSize Allocated = fixture.allocator.getMemoryStats(0U).memoryAllocated;
    checker.check(Allocated
                    <= Budget
                    && Allocated
                    + kMinChunk
                    > Budget
                    && memoryOf(buffers.back()).typeIndex
                    == kSysmemType,
                  "allocations stay within the budget and go to system memory after that");
  }

  checkLeaks(checker);

  {
    constexpr VkDeviceSize kOption = 128U * kMib;
    Fixture                fixture({}, "swvk.maxMemoryBudget = 128");
    checker.check(fixture.allocator.getMemoryStats(0U).memoryBudget
                    == kOption
                    && fixture.allocator.getMemoryStats(1U).memoryBudget
                    > kOption,
                  "the option limits the budget of video memory only");
  }

  checkLeaks(checker);

  {
    // Not enforced on an integrated GPU
    fake::state().heapBudgets = {kMib};

    test::fake::Device integrated;
    integrated.type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;

    Fixture    fixture(integrated);
    const auto Buffer = fixture.buffer(kMib, kVidmem);
    checker.check(memoryOf(Buffer).typeIndex == kVidmemType,
                  "the budget is only enforced on discrete GPUs");
  }

  checkLeaks(checker);
}

/// @returns A device with all four usual memory types: video memory, uncached and cached system
///          memory, and mapped video memory in a heap of @p mappedHeapSize bytes
auto deviceWithMappedVidmem(VkDeviceSize mappedHeapSize) -> test::fake::Device {
  test::fake::Device device;
  device.heaps.push_back({.size = mappedHeapSize, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT});

  fake::state().memoryTypes = {
   {      .propertyFlags = kVidmem, .heapIndex = 0U},
   {      .propertyFlags = kSysmem, .heapIndex = 1U},
   {.propertyFlags = kCachedSysmem, .heapIndex = 1U},
   {.propertyFlags = kMappedVidmem, .heapIndex = 2U},
  };

  return device;
}

void checkMemoryTypes(test::Checker& checker) {
  constexpr VkDeviceSize kBarSize = 256U * kMib;

  const auto             TypeOf   = [](Fixture& fixture, VkMemoryPropertyFlags flags) -> uint32t {
    return memoryOf(fixture.buffer(kKib, flags)).typeIndex;
  };

  {
    Fixture fixture(deviceWithMappedVidmem(kBarSize));
    checker.check(TypeOf(fixture, kVidmem)
                    == 0U
                    && TypeOf(fixture, kSysmem)
                    == 1U
                    && TypeOf(fixture, kCachedSysmem)
                    == 2U
                    && TypeOf(fixture, kMappedVidmem)
                    == 3U
                    && TypeOf(fixture, 0U)
                    == 1U,
                  "each combination of properties gets its memory type");

    // Upstream: a seventh of the heap if the resource is mapped video memory
    constexpr VkDeviceSize kLimit    = kBarSize / 7U;
    const auto             InChunk   = fixture.buffer(alignDown(kLimit, kMib), kMappedVidmem);
    const auto             Dedicated = fixture.buffer(align(kLimit, kMib), kMappedVidmem);
    checker.check(!hasFlag(InChunk, SwvkAllocationFlag::kOwnsMemory)
                    && hasFlag(Dedicated, SwvkAllocationFlag::kOwnsMemory),
                  "large resources in mapped video memory still go into chunks");
  }

  checkLeaks(checker);

  {
    Fixture fixture;
    checker.check(TypeOf(fixture, kCachedSysmem) == kSysmemType,
                  "uncached memory stands in for missing cached memory");
  }

  checkLeaks(checker);

  {
    Fixture fixture(deviceWithMappedVidmem(kBarSize), "swvk.tilerMode = True");
    checker.check(TypeOf(fixture, kSysmem) == 2U && TypeOf(fixture, kMappedVidmem) == 2U,
                  "tilers use cached memory for everything that is mapped");
  }

  checkLeaks(checker);

  {
    Fixture fixture(deviceWithMappedVidmem(kBarSize), "swvk.zeroMappedMemory = True");
    checker.check(TypeOf(fixture, kMappedVidmem) == 1U,
                  "video memory is not mapped if mapped memory has to be cleared");
  }

  checkLeaks(checker);
}

/// @brief Turns on the memory priority features
void enablePriorities(VkPhysicalDeviceFeatures2& features) {
  if (auto* pPriority = test::fake::findStruct<VkPhysicalDeviceMemoryPriorityFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT);
      pPriority != nullptr) {
    pPriority->memoryPriority = VK_TRUE;
  }

  if (auto* pPageable =
        test::fake::findStruct<VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT>(
          features.pNext,
          VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT);
      pPageable != nullptr) {
    pPageable->pageableDeviceLocalMemory = VK_TRUE;
  }
}

void checkPriorities(test::Checker& checker) {
  // The values are upstream's
  constexpr float    kDefault = 0.5F;
  constexpr float    kMapped  = 0.1F;

  test::fake::Device device   = deviceWithMappedVidmem(kGib);
  device.adjustFeatures       = &enablePriorities;
  device.extensions.emplace_back(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
  device.extensions.emplace_back(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);

  const auto HasPriority = [](const auto& allocation, float priority) -> bool {
    const fake::Memory& memory = memoryOf(allocation);
    return memory.priority == priority && memory.pageablePriority == priority;
  };

  {
    Fixture    fixture(device);
    const auto Local               = fixture.buffer(kKib, kVidmem);
    const auto Mapped              = fixture.buffer(kKib, kMappedVidmem);
    const auto System              = fixture.buffer(kKib, kSysmem);

    fake::state().prefersDedicated = true;
    const auto Image               = fixture.image(kKib, kVidmem);

    checker.check(
      HasPriority(Local, kDefault) && HasPriority(Mapped, kMapped) && HasPriority(Image, 1.0F),
      "priorities of video memory");
    checker.check(memoryOf(System).priority < 0.0F && memoryOf(System).pageablePriority == 0.0F,
                  "system memory has none");
  }

  checkLeaks(checker);
}

void checkDedicatedBuffers(test::Checker& checker) {
  constexpr VkBufferCreateFlags kOwnBuffer = VK_BUFFER_CREATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT;
  constexpr VkBufferUsageFlags  kAddressUsage =
    kVertexUsage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

  {
    Fixture    fixture;
    const auto Global = fixture.buffer(kKib, kVidmem);
    const auto Own    = fixture.buffer(kKib, kVidmem, {}, kAddressUsage, kOwnBuffer);

    checker.check(hasFlag(Own, SwvkAllocationFlag::kOwnsBuffer)
                    && Own->getBufferInfo().buffer
                    != Global->getBufferInfo().buffer
                    && Own->getBufferInfo().offset
                    == 0U
                    && bufferOf(Own).flags
                    == kOwnBuffer
                    && bufferOf(Own).size
                    == kKib,
                  "a buffer with creation flags is a Vulkan buffer of its own");
    checker.check(&memoryOf(Own)
                    == &memoryOf(Global)
                    && bufferOf(Own).offset
                    == Own->getMemoryInfo().offset
                    && Own->getBufferInfo().gpuAddress
                    == memoryOf(Own).address
                    + bufferOf(Own).offset,
                  "it is bound to a range of a chunk");

    // Memory of its own comes with a global buffer, which must not leak
    const usize BufferCount = fake::state().buffers.size();
    const auto  Large       = fixture.buffer(kMaxChunk, kVidmem, {}, kVertexUsage, kOwnBuffer);
    checker.check(hasFlag(Large, SwvkAllocationFlag::kOwnsMemory)
                    && fake::state().buffers.size()
                    == BufferCount
                    + 1U,
                  "it replaces the global buffer of memory of its own");

    checker.check(throwsError([&fixture]() -> void {
                    static_cast<void>(fixture.buffer(
                      kKib, kVidmem, {}, kVertexUsage, VK_BUFFER_CREATE_SPARSE_BINDING_BIT));
                  }),
                  "sparse buffers are refused");

    fake::state().createBufferFailures = 1U;
    checker.check(throwsError([&fixture]() -> void {
                    static_cast<void>(fixture.buffer(kKib, kVidmem, {}, kVertexUsage, kOwnBuffer));
                  }),
                  "failing to create a buffer throws");

    fake::state().bindFailures = 1U;
    checker.check(throwsError([&fixture]() -> void {
                    static_cast<void>(fixture.buffer(kKib, kVidmem, {}, kVertexUsage, kOwnBuffer));
                  }),
                  "failing to bind a buffer throws");
  }

  checkLeaks(checker);

  {
    // Descriptor heaps are not part of the usage of global buffers
    Fixture    fixture;
    const auto Heap = fixture.buffer(kKib,
                                     kSysmem,
                                     {},
                                     VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT
                                       | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
    checker.check(memoryOf(Heap).dedicatedBuffer
                    == Heap->getBufferInfo().buffer
                    && memoryOf(Heap).size
                    == kKib
                    && hasFlag(Heap, SwvkAllocationFlag::kOwnsMemory)
                    && !hasFlag(Heap, SwvkAllocationFlag::kCanMove)
                    && Heap->mapPtr()
                    != nullptr
                    && Heap->getBufferInfo().gpuAddress
                    == memoryOf(Heap).address,
                  "a descriptor heap gets dedicated, mapped memory and cannot move");
  }

  checkLeaks(checker);

  {
    // A chunk whose global buffer cannot be created still works as memory
    Fixture fixture;
    fake::state().createBufferFailures = 1U;
    const auto First                   = fixture.buffer(kKib, kVidmem);
    const auto Second                  = fixture.buffer(kKib, kVidmem);
    checker.check(&memoryOf(First)
                    == &memoryOf(Second)
                    && First->getBufferInfo().buffer
                    != Second->getBufferInfo().buffer
                    && hasFlag(First, SwvkAllocationFlag::kOwnsBuffer)
                    && hasFlag(Second, SwvkAllocationFlag::kOwnsBuffer),
                  "without a global buffer, buffers are created on the memory of the chunk");
  }

  checkLeaks(checker);

  {
    // The full usage of a global buffer is not supported, so only the minimal one is used
    constexpr VkBufferUsageFlags kMinimalUsage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
                                                 | VK_BUFFER_USAGE_TRANSFER_DST_BIT
                                                 | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    fake::state().bufferUsage                  = kMinimalUsage;

    Fixture    fixture;
    const auto Buffer = fixture.buffer(kKib, kVidmem, {}, kMinimalUsage);
    checker.check(
      bufferOf(Buffer).usage == kMinimalUsage && !hasFlag(Buffer, SwvkAllocationFlag::kOwnsBuffer),
      "global buffers only have usage flags that are supported");
  }

  checkLeaks(checker);
}

void checkImages(test::Checker& checker) {
  constexpr uint32t      kExtent     = 64U;
  constexpr VkDeviceSize kTexelSize  = 4U;
  constexpr VkDeviceSize kImageBytes = kTexelSize * kExtent * kExtent;

  const auto             IsDedicated = [](const Rc<SwvkResourceAllocation>& allocation) -> bool {
    return allocation
           != nullptr
           && memoryOf(allocation).dedicatedImage
           == allocation->getImageInfo().image
           && hasFlag(allocation, SwvkAllocationFlag::kOwnsMemory);
  };

  {
    Fixture     fixture;
    const auto  Image  = fixture.image(kExtent, kVidmem);
    const auto& object = fake::fromHandle<fake::Image>(Image->getImageInfo().image);

    checker.check(memoryOf(Image).size
                    == kMinChunk
                    && object.offset
                    == Image->getMemoryInfo().offset
                    && Image->getMemoryInfo().size
                    == kImageBytes
                    && hasFlag(Image, SwvkAllocationFlag::kOwnsImage)
                    && !hasFlag(Image, SwvkAllocationFlag::kFallback),
                  "an image without preference is suballocated");

    fake::state().prefersDedicated = true;
    const auto Dedicated           = fixture.image(kExtent, kVidmem);
    checker.check(IsDedicated(Dedicated)
                    && memoryOf(Dedicated).size
                    == kImageBytes
                    && Dedicated->getBufferInfo().buffer
                    == VK_NULL_HANDLE,
                  "an image that prefers it gets dedicated memory");
    checker.check(!IsDedicated(fixture.image(kExtent, kVidmem, SwvkAllocationMode::kNoDedicated)),
                  "unless the mode forbids it");
    checker.check(!IsDedicated(fixture.image(kExtent, kVidmem, SwvkAllocationMode::kNoAllocation)),
                  "or no memory may be allocated");

    // Two attempts for the dedicated allocation, then the existing chunk has room
    fake::state().allocateFailures = 2U;
    const auto Suballocated        = fixture.image(kExtent, kVidmem);
    checker.check(&memoryOf(Suballocated)
                    == &memoryOf(Image)
                    && hasFlag(Suballocated, SwvkAllocationFlag::kFallback),
                  "it is suballocated if dedicated memory cannot be allocated");

    fake::state().allocateFailures = 2U;
    checker.check(fixture.image(kExtent, kVidmem, SwvkAllocationMode::kNoSuballocation) == nullptr,
                  "unless the mode forbids that");

    fake::state().requiresDedicated = true;
    checker.check(IsDedicated(fixture.image(kExtent, kVidmem, SwvkAllocationMode::kNoDedicated)),
                  "an image that requires dedicated memory always gets it");
    checker.check(fixture.image(kExtent, kVidmem, SwvkAllocationMode::kNoAllocation) == nullptr,
                  "it cannot be placed in an existing chunk");

    fake::state().allocateFailures = 2U;
    const auto System              = fixture.image(kExtent, kVidmem);
    checker.check(IsDedicated(System) && memoryOf(System).typeIndex == kSysmemType,
                  "it falls back to dedicated system memory");

    const auto Evicted = fixture.image(kExtent, kVidmem, SwvkAllocationMode::kNoDeviceMemory);
    checker.check(IsDedicated(Evicted) && memoryOf(Evicted).typeIndex == kSysmemType,
                  "kNoDeviceMemory places an image in system memory");
  }

  checkLeaks(checker);

  {
    Fixture fixture;
    checker.check(throwsError([&fixture]() -> void {
                    static_cast<void>(
                      fixture.image(kExtent, kVidmem, {}, VK_IMAGE_CREATE_SPARSE_BINDING_BIT));
                  }),
                  "sparse images are refused");

    fake::state().createImageFailures = 1U;
    checker.check(
      throwsError([&fixture]() -> void { static_cast<void>(fixture.image(kExtent, kVidmem)); }),
      "failing to create an image throws");

    fake::state().bindFailures = 2U;
    checker.check(
      throwsError([&fixture]() -> void { static_cast<void>(fixture.image(kExtent, kVidmem)); }),
      "failing to bind an image throws");
  }

  checkLeaks(checker);
}

/// @brief While an image is presented, nothing is done that NVIDIA's driver would delay
void checkPresenting(test::Checker& checker) {
  constexpr uint32t          kExtent = 64U;

  constexpr SwvkImageViewKey kKey    = {
   .viewType   = VK_IMAGE_VIEW_TYPE_2D,
   .usage      = VK_IMAGE_USAGE_SAMPLED_BIT,
   .format     = VK_FORMAT_R8G8B8A8_UNORM,
   .layout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
   .aspects    = VK_IMAGE_ASPECT_COLOR_BIT,
   .mipCount   = 1U,
   .layerCount = 1U,
  };

  const auto IsBound = [](const Rc<SwvkResourceAllocation>& allocation) -> bool {
    return fake::fromHandle<fake::Image>(allocation->getImageInfo().image).memory
           == &memoryOf(allocation);
  };

  {
    Fixture    fixture;
    const auto Create = [&fixture](bool canDeferBind) -> Rc<SwvkResourceAllocation> {
      return fixture.allocator.createImageResource(Fixture::makeImageInfo(kExtent, 0U),
                                                   {
                                                    .resourceCookie = 1U,
                                                    .properties     = kVidmem,
                                                    .mode           = {},
                                                    .canDeferBind   = canDeferBind,
                                                   },
                                                   nullptr);
    };

    auto before = Create(true);
    checker.check(IsBound(before), "an image is bound at once without a present");

    fixture.allocator.setPresenting(true);
    checker.check(IsBound(Create(false)), "and during one, unless that can be put off");

    auto       unused = Create(true);
    auto       used   = Create(true);
    const auto Viewed = Create(true);
    checker.check(!IsBound(unused) && !IsBound(used) && !IsBound(Viewed),
                  "an image is not bound during a present");

    used->bindImage();
    used->bindImage();
    static_cast<void>(Viewed->createImageView(kKey));
    checker.check(!IsBound(unused) && IsBound(used) && IsBound(Viewed), "its first use binds it");

    // The one from above is parked already
    const usize Alive = fake::state().images.size();
    before            = nullptr;
    unused            = nullptr;
    checker.check(fake::state().images.size() == Alive, "no image is destroyed during a present");

    fixture.allocator.setPresenting(false);
    used = nullptr;
    checker.check(fake::state().images.size() == Alive - 1U, "one is without a present");

    fixture.allocator.performTimedTasks();
    checker.check(fake::state().images.size() == 1U, "the others are after it");

    // Never bound, and only destroyed with the allocator
    fixture.allocator.setPresenting(true);
    static_cast<void>(Create(true));
  }

  checkLeaks(checker);
}

void checkImport(test::Checker& checker) {
  constexpr uint32t kExtent = 64U;

  {
    Fixture    fixture;
    const auto Owner  = fixture.image(kExtent, kVidmem);
    VkImage    Handle = Owner->getImageInfo().image;

    {
      const auto Imported =
        fixture.allocator.importImageResource(Fixture::makeImageInfo(kExtent, 0U), {}, Handle);
      const auto* pView = Imported->createImageView({
       .viewType = VK_IMAGE_VIEW_TYPE_2D,
       .usage    = VK_IMAGE_USAGE_SAMPLED_BIT,
       .format   = VK_FORMAT_R8G8B8A8_UNORM,
      });

      checker.check(Imported->getImageInfo().image
                      == Handle
                      && hasFlag(Imported, SwvkAllocationFlag::kImported)
                      && Imported->getMemoryProperties()
                      == 0U
                      && pView->legacy.image().imageView
                      != VK_NULL_HANDLE,
                    "an imported image can have views");
    }

    checker.check(fake::state().imageViews.empty() && fake::state().images.size() == 1U,
                  "views of an imported image are destroyed, the image is not");
  }

  checkLeaks(checker);
}

void checkBufferViews(test::Checker& checker) {
  constexpr VkBufferUsageFlags kUsage =
    kVertexUsage | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

  constexpr SwvkBufferViewKey kTexelKey = {
   .format = VK_FORMAT_R32_UINT,
   .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
   .offset = kViewOffset,
   .size   = kViewSize,
  };

  constexpr SwvkBufferViewKey kRawKey = {
   .usage  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
   .offset = kViewOffset,
   .size   = kViewSize,
  };

  {
    Fixture                      fixture;
    const auto                   Padding = fixture.buffer(2U * kViewSize, kVidmem, {}, kUsage);
    auto                         buffer  = fixture.buffer(2U * kViewSize, kVidmem, {}, kUsage);
    const SwvkResourceBufferInfo Info    = buffer->getBufferInfo();

    fake::state().createViewFailures     = 1U;
    checker.check(throwsError([&buffer, &kTexelKey]() -> void {
                    static_cast<void>(buffer->createBufferView(kTexelKey));
                  }),
                  "failing to create a buffer view throws");

    const SwvkDescriptor* pTexel = buffer->createBufferView(kTexelKey);
    const SwvkDescriptor* pRaw   = buffer->createBufferView(kRawKey);

    checker.check(fake::state().bufferViews.size()
                    == 1U
                    && buffer->createBufferView(kTexelKey)
                    == pTexel
                    && buffer->createBufferView(kRawKey)
                    == pRaw
                    && pTexel
                    != pRaw,
                  "a view is created once per key, and again after a failure");

    const auto& view = fake::fromHandle<fake::BufferView>(pTexel->legacy.bufferView());
    checker.check(view.buffer
                    == Info.buffer
                    && view.format
                    == VK_FORMAT_R32_UINT
                    && view.offset
                    == Info.offset
                    + kViewOffset
                    && view.range
                    == kViewSize
                    && view.usage
                    == VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
                  "a formatted view is relative to the range of the buffer");

    const VkDescriptorBufferInfo Raw = pRaw->legacy.buffer();
    checker.check(Info.offset
                    != 0U
                    && Raw.buffer
                    == Info.buffer
                    && Raw.offset
                    == Info.offset
                    + kViewOffset
                    && Raw.range
                    == kViewSize,
                  "a raw view is the buffer range itself");

    buffer = nullptr;
    checker.check(fake::state().bufferViews.empty(), "views are destroyed with the allocation");
  }

  checkLeaks(checker);
}

void checkImageViews(test::Checker& checker) {
  constexpr uint32t          kExtent = 64U;

  constexpr SwvkImageViewKey kKey    = {
   .viewType   = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
   .usage      = VK_IMAGE_USAGE_SAMPLED_BIT,
   .format     = VK_FORMAT_R8G8B8A8_UNORM,
   .layout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
   .aspects    = VK_IMAGE_ASPECT_COLOR_BIT,
   .mipIndex   = 1U,
   .mipCount   = 2U,
   .layerIndex = 3U,
   .layerCount = 4U,
  };

  {
    Fixture fixture;
    auto    image                    = fixture.image(kExtent, kVidmem);

    fake::state().createViewFailures = 1U;
    checker.check(
      throwsError([&image, &kKey]() -> void { static_cast<void>(image->createImageView(kKey)); }),
      "failing to create an image view throws");

    const SwvkDescriptor* pView  = image->createImageView(kKey);

    SwvkImageViewKey      other  = kKey;
    other.mipIndex               = 0U;
    const SwvkDescriptor* pOther = image->createImageView(other);

    checker.check(fake::state().imageViews.size()
                    == 2U
                    && image->createImageView(kKey)
                    == pView
                    && pOther
                    != pView,
                  "a view is created once per key, and again after a failure");

    const VkDescriptorImageInfo Info = pView->legacy.image();
    const auto&                 view = fake::fromHandle<fake::ImageView>(Info.imageView);
    checker.check(Info.imageLayout
                    == kKey.layout
                    && view.image
                    == image->getImageInfo().image
                    && view.type
                    == kKey.viewType
                    && view.usage
                    == kKey.usage
                    && view.subresource
                    == VkImageSubresourceRange{
                     .aspectMask     = kKey.aspects,
                     .baseMipLevel   = kKey.mipIndex,
                     .levelCount     = kKey.mipCount,
                     .baseArrayLayer = kKey.layerIndex,
                     .layerCount     = kKey.layerCount,
                    },
                  "the view has the properties of the key");

    image = nullptr;
    checker.check(fake::state().imageViews.empty(), "views are destroyed with the allocation");
  }

  checkLeaks(checker);
}

/// @returns Whether a descriptor starts with the data the fake driver writes for @p type
auto isWritten(const SwvkDescriptor* descriptor, VkDescriptorType type) -> bool {
  return static_cast<uint8t>(descriptor->descriptor.front())
         == test::fake::descriptor_info::descriptorByte(type);
}

/// @brief Checks which descriptors and legacy views are created with descriptor heaps or buffers
/// @param heap Whether to use descriptor heaps rather than descriptor buffers
void checkDescriptorData(test::Checker& checker, bool heap) {
  constexpr uint32t            kExtent       = 64U;
  constexpr VkBufferUsageFlags kStorageUsage = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;

  test::fake::Device           device;

  if (heap) {
    test::fake::descriptor_info::enableHeap(device);
  } else {
    test::fake::descriptor_info::enableBuffer(device);
  }

  {
    Fixture    fixture(device);
    const auto Buffer = fixture.buffer(kViewSize, kVidmem, {}, kVertexUsage | kStorageUsage);
    const auto Image  = fixture.image(kExtent, kVidmem);

    const SwvkDescriptor* pTexel = Buffer->createBufferView(
      {.format = VK_FORMAT_R32_UINT, .usage = kStorageUsage, .size = kViewSize});
    const SwvkDescriptor* pRaw =
      Buffer->createBufferView({.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, .size = kViewSize});

    checker.check(isWritten(pTexel, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
                    && isWritten(pRaw, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                    && fake::state().bufferViews.empty(),
                  "buffer descriptors are written without a legacy view");
    checker.check(pRaw->legacy.buffer().buffer == Buffer->getBufferInfo().buffer,
                  "raw views still have legacy buffer info");

    const auto CreateView = [&Image](VkImageUsageFlags usage) -> const SwvkDescriptor* {
      return Image->createImageView({
       .viewType = VK_IMAGE_VIEW_TYPE_2D,
       .usage    = usage,
       .format   = VK_FORMAT_R8G8B8A8_UNORM,
      });
    };

    const SwvkDescriptor* pSampled = CreateView(VK_IMAGE_USAGE_SAMPLED_BIT);
    const SwvkDescriptor* pStorage =
      CreateView(VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    const SwvkDescriptor* pInput  = CreateView(VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT);
    const SwvkDescriptor* pTarget = CreateView(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);

    checker.check(isWritten(pSampled, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
                    && isWritten(pStorage, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
                    && isWritten(pInput, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)
                    && pTarget->descriptor.front()
                    == '\0',
                  "image descriptors have the type that fits the usage");
    checker.check((pSampled->legacy.image().imageView == VK_NULL_HANDLE)
                    == heap
                    && pTarget->legacy.image().imageView
                    != VK_NULL_HANDLE,
                  "with descriptor heaps, only render targets have a legacy view");
  }

  checkLeaks(checker);
}

void checkAllocationCache(test::Checker& checker) {
  using Cache                       = SwvkLocalAllocationCache;

  constexpr VkDeviceSize kSize      = 300U;
  // The next power of two
  constexpr VkDeviceSize kSizeClass = 512U;
  constexpr uint32t      kCount     = Cache::computePreferredAllocationCount(kSizeClass);

  {
    Fixture    fixture;
    auto       cache  = fixture.allocator.createAllocationCache(kVertexUsage, kSysmem);

    const auto Create = [&fixture, &cache](VkDeviceSize          size,
                                           VkMemoryPropertyFlags properties) -> auto {
      return fixture.allocator.createBufferResource(Fixture::makeBufferInfo(size, kVertexUsage, 0U),
                                                    {.properties = properties, .mode = {}},
                                                    &cache);
    };

    const auto Used = [&fixture]() -> VkDeviceSize {
      return fixture.allocator.getMemoryStats(1U).memoryUsed;
    };

    // There is no chunk to fill the cache from yet
    const auto Regular = Create(kSize, kSysmem);
    checker.check(!hasFlag(Regular, SwvkAllocationFlag::kCanCache),
                  "the first allocation creates a chunk and is not cached");

    const VkDeviceSize                       UsedBefore = Used();
    dakt::vector<Rc<SwvkResourceAllocation>> buffers;
    buffers.push_back(Create(kSize, kSysmem));

    checker.check(hasFlag(buffers.back(), SwvkAllocationFlag::kCanCache)
                    && buffers.back()->getBufferInfo().size
                    == kSizeClass
                    && Used()
                    == UsedBefore
                    + (kCount * kSizeClass),
                  "the cache is filled with the preferred number of allocations");

    while (buffers.size() < kCount) {
      buffers.push_back(Create(kSize, kSysmem));
    }

    dakt::unordered_set<void*> pointers;

    for (const auto& buffer : buffers) {
      pointers.insert(buffer->mapPtr());
    }

    checker.check(Used() == UsedBefore + (kCount * kSizeClass) && pointers.size() == kCount,
                  "they are handed out one by one");

    // Requests: the first one without a chunk, and the one that filled the cache
    const SwvkSharedAllocationCacheStats Stats = fixture.allocator.getAllocationCacheStats();
    checker.check(Stats.requestCount == 2U && Stats.missCount == 2U && Stats.size == 0U,
                  "both requests missed in the shared cache");

    buffers.clear();
    checker.check(Used() == UsedBefore + (kCount * kSizeClass),
                  "freed allocations stay in the shared cache");

    const auto                           Cached = Create(kSize, kSysmem);
    const SwvkSharedAllocationCacheStats Next   = fixture.allocator.getAllocationCacheStats();
    checker.check(pointers.contains(Cached->mapPtr())
                    && Next.requestCount
                    == 1U
                    && Next.missCount
                    == 0U
                    && Next.size
                    == Cache::kPoolCapacityInBytes,
                  "a full list is taken from the shared cache");
    checker.check(fixture.allocator.getAllocationCacheStats().requestCount == 0U,
                  "statistics start over when they are read");

    checker.check(!hasFlag(Create(Cache::kMaxSize + 1U, kSysmem), SwvkAllocationFlag::kCanCache)
                    && !hasFlag(Create(kSize, kVidmem), SwvkAllocationFlag::kCanCache),
                  "large allocations and video memory are not cached");

    // Handing the cache on keeps its contents, dropping it frees them
    const VkDeviceSize       UsedCached = Used();
    SwvkLocalAllocationCache moved      = dakt::move(cache);
    checker.check(Used() == UsedCached, "moving a cache frees nothing");

    moved = SwvkLocalAllocationCache();
    checker.check(Used() == UsedCached - ((kCount - 1U) * kSizeClass),
                  "dropping a cache frees what it holds");
  }

  checkLeaks(checker);
}

void checkSharedCache(test::Checker& checker) {
  using Cache                     = SwvkLocalAllocationCache;

  // Upstream: 12 lists per size class
  constexpr uint32t kLists        = 12U * Cache::kPoolCount;
  constexpr uint32t kLargePerList = Cache::computePreferredAllocationCount(Cache::kMaxSize);
  constexpr uint32t kSmallPerList = Cache::computePreferredAllocationCount(Cache::kMinSize);

  {
    Fixture    fixture;
    auto       cache   = fixture.allocator.createAllocationCache(kVertexUsage, kSysmem);
    const auto Regular = fixture.buffer(kKib, kSysmem);

    // A cache is only filled from chunks that exist. Empty ones stay for a while.
    {
      const auto First  = fixture.buffer(kMaxMappedChunk, kSysmem);
      const auto Second = fixture.buffer(kMaxMappedChunk, kSysmem);
    }

    const auto Fill = [&fixture, &cache](VkDeviceSize size, uint32t count) -> auto {
      dakt::vector<Rc<SwvkResourceAllocation>> buffers;
      buffers.reserve(count);

      for (uint32t i = 0U; i < count; i++) {
        buffers.push_back(
          fixture.allocator.createBufferResource(Fixture::makeBufferInfo(size, kVertexUsage, 0U),
                                                 {.properties = kSysmem, .mode = {}},
                                                 &cache));
      }

      return buffers;
    };

    const auto Used = [&fixture]() -> VkDeviceSize {
      return fixture.allocator.getMemoryStats(1U).memoryUsed;
    };

    auto               largest  = Fill(Cache::kMaxSize, (kLists + 1U) * kLargePerList);
    auto               smallest = Fill(Cache::kMinSize, kSmallPerList);
    const VkDeviceSize UsedFull = Used();

    // Fills every list with the same size class, then has one list too many
    largest.clear();
    checker.check(Used() == UsedFull - Cache::kPoolCapacityInBytes,
                  "the largest pool does not grow past the number of lists");

    // Another size class takes a list from the largest pool
    smallest.clear();
    checker.check(Used() == UsedFull - (2U * Cache::kPoolCapacityInBytes),
                  "a smaller pool takes a list from the largest one");

    checker.check(
      fixture.allocator.getAllocationCacheStats().size == kLists * Cache::kPoolCapacityInBytes,
      "the largest size of the cache is reported");

    // Neither pool was ever drained, so both give up one list
    fixture.allocator.performTimedTasks();
    checker.check(Used() == UsedFull - (4U * Cache::kPoolCapacityInBytes),
                  "the periodic tasks free one unused list per size class");
  }

  checkLeaks(checker);
}

void checkAllocationList(test::Checker& checker) {
  {
    Fixture                    fixture;
    SwvkResourceAllocation     first(&fixture.allocator, nullptr);
    SwvkResourceAllocation     second(&fixture.allocator, nullptr);
    SwvkResourceAllocation     third(&fixture.allocator, nullptr);

    SwvkResourceAllocationList list;
    checker.check(list.begin() == SwvkResourceAllocationList::end(), "a list starts out empty");

    list.add(&first);
    list.add(&second);
    list.add(&third);

    using Items        = dakt::vector<SwvkResourceAllocation*>;

    const auto Collect = [&list]() -> Items {
      Items items;

      for (SwvkResourceAllocation* pItem : list) {
        items.push_back(pItem);
      }

      return items;
    };

    checker.check(Collect() == Items{&third, &second, &first}, "the newest item comes first");

    auto       iter = list.begin();
    const auto Old  = iter++;
    checker.check(*Old == &third && *iter == &second, "post-increment returns the old position");

    list.remove(&second);
    checker.check(Collect() == Items{&third, &first}, "removing from the middle");

    // Not in the list anymore, which must not change anything
    list.remove(&second);
    checker.check(Collect() == Items{&third, &first}, "removing an item that is not in the list");

    list.remove(&third);
    checker.check(Collect() == Items{&first}, "removing the head");

    list.remove(&first);
    checker.check(Collect().empty(), "removing the last item");
  }

  checkLeaks(checker);
}

void checkUnusedChunks(test::Checker& checker) {
  constexpr usize kPerChunk = 4U;

  {
    Fixture                                  fixture;
    dakt::vector<Rc<SwvkResourceAllocation>> buffers;

    buffers.reserve(3U * kPerChunk);

    for (usize i = 0U; i < 3U * kPerChunk; i++) {
      buffers.push_back(fixture.buffer(kMaxChunk / kPerChunk, kVidmem));
    }

    checker.check(fake::state().memories.size() == 3U, "three full chunks");

    buffers.clear();
    checker.check(fake::state().memories.size() == 1U,
                  "one unused chunk of the largest size stays");

    fixture.allocator.performTimedTasks();
    checker.check(fake::state().memories.size() == 1U, "it stays for a while");

    // Memory that other programs need is given back at once
    fake::state().heapBudgets = {kMaxChunk};
    runTimedTasks(fixture.allocator);
    checker.check(fake::state().memories.empty(), "unused chunks are freed if the budget shrinks");
    checker.check(fixture.allocator.getMemoryStats(0U).memoryAllocated
                    == 0U
                    && fixture.device->adapter()->getMemoryHeapInfo().heaps[0].memoryAllocated
                    == 0U,
                  "statistics are up to date");
  }

  checkLeaks(checker);

  {
    // Two of the smallest chunks, after which the pool creates larger ones
    constexpr usize                          kCount = 2U * kMinChunk / kMib;

    Fixture                                  fixture;
    dakt::vector<Rc<SwvkResourceAllocation>> buffers;

    buffers.reserve(kCount);

    for (usize i = 0U; i < kCount; i++) {
      buffers.push_back(fixture.buffer(kMib, kVidmem));
    }

    buffers.clear();
    checker.check(fake::state().memories.size() == 2U, "small chunks are kept while unused");

    const auto System = fixture.buffer(kKib, kSysmem);
    checker.check(fake::state().memories.size() == 3U,
                  "allocations from another heap do not free them");

    const auto Large = fixture.buffer(kMinChunk + kMib, kVidmem);
    checker.check(fake::state().memories.size() == 2U && memoryOf(Large).size > kMinChunk,
                  "a new chunk replaces unused smaller ones");
  }

  checkLeaks(checker);
}

void checkRequirements(test::Checker& checker) {
  constexpr uint32t      kExtent    = 64U;
  constexpr VkDeviceSize kTexelSize = 4U;

  {
    const Fixture Fake;
    auto          requirements =
      vk::makeStruct<VkMemoryRequirements2>(VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2);

    checker.check(Fake.allocator.getBufferMemoryRequirements(
                    Fixture::makeBufferInfo(kKib, kVertexUsage, 0U), requirements)
                    && requirements.memoryRequirements.size
                    == kKib,
                  "memory requirements of a buffer");
    checker.check(
      Fake.allocator.getImageMemoryRequirements(Fixture::makeImageInfo(kExtent, 0U), requirements)
        && requirements.memoryRequirements.size
        == kTexelSize
        * kExtent
        * kExtent,
      "memory requirements of an image");
    checker.check(Fake.allocator.device() == Fake.device.ptr(), "the allocator knows its device");
  }

  checkLeaks(checker);
}

void checkDebugNames(test::Checker& checker) {
  {
    Fixture    fixture({}, "swvk.enableDebugUtils = True");
    const auto Local  = fixture.buffer(kKib, kVidmem);
    const auto Mapped = fixture.buffer(kKib, kSysmem);

    checker.check(memoryOf(Local).name
                    == "Video memory (1)"
                    && bufferOf(Local).name
                    == "Global buffer (1)"
                    && memoryOf(Mapped).name
                    == "Write-combined system memory (2)",
                  "memory and global buffers are named for capture tools");
  }

  checkLeaks(checker);
}

auto run() -> int {
  test::Checker checker;

  fake::install();

  checkBufferViewKey(checker);
  checkImageViewKey(checker);
  checkSharingMode(checker);
  checkCacheSizes(checker);
  checkObjectPool(checker);
  checkFlags(checker);

  checkSuballocation(checker);
  checkChunkGrowth(checker);
  checkLargeAllocations(checker);
  checkMappedMemory(checker);
  checkModes(checker);
  checkFailures(checker);
  checkBudget(checker);
  checkMemoryTypes(checker);
  checkPriorities(checker);
  checkDedicatedBuffers(checker);
  checkImages(checker);
  checkPresenting(checker);
  checkImport(checker);
  checkBufferViews(checker);
  checkImageViews(checker);
  checkDescriptorData(checker, true);
  checkDescriptorData(checker, false);
  checkAllocationCache(checker);
  checkSharedCache(checker);
  checkAllocationList(checker);
  checkUnusedChunks(checker);
  checkRequirements(checker);
  checkDebugNames(checker);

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
