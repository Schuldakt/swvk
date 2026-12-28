/// @file memory_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the memory allocator on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::Model;
using test::real::RealDevice;

using Allocation                        = Rc<SwvkResourceAllocation>;

constexpr VkDeviceSize          kKib    = 1'024U;
constexpr VkDeviceSize          kMib    = 1'024U * kKib;

constexpr VkMemoryPropertyFlags kVidmem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kSysmem =
  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr VkMemoryPropertyFlags kCached       = kSysmem | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
constexpr VkMemoryPropertyFlags kMappedVidmem = kSysmem | kVidmem;

constexpr VkBufferUsageFlags    kBufferUsage  = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                                                | VK_BUFFER_USAGE_INDEX_BUFFER_BIT
                                                | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                                                | VK_BUFFER_USAGE_TRANSFER_DST_BIT
                                                | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

auto                            allocatorOf(const RealDevice& real) -> SwvkMemoryAllocator& {
  return real.device()->objects().memoryManager();
}

auto hasFlag(const Allocation& allocation, SwvkAllocationFlag flag) -> bool {
  return allocation->flags().test(flag);
}

auto createBuffer(const RealDevice&         real,
                  VkDeviceSize              size,
                  VkMemoryPropertyFlags     properties,
                  VkBufferUsageFlags        usage = kBufferUsage,
                  SwvkLocalAllocationCache* cache = nullptr) -> Allocation {
  const SwvkSharingModeInfo Sharing = real.device()->getSharingMode();

  auto info  = vk::makeStruct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
  info.size  = size;
  info.usage = usage;
  Sharing.fill(info);

  return allocatorOf(real).createBufferResource(
    info, {.properties = properties, .mode = {}}, cache);
}

auto makeImageInfo(VkExtent3D extent, VkImageUsageFlags usage) -> VkImageCreateInfo {
  auto info        = vk::makeStruct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
  info.imageType   = VK_IMAGE_TYPE_2D;
  info.format      = VK_FORMAT_B8G8R8A8_UNORM;
  info.extent      = extent;
  info.mipLevels   = 1U;
  info.arrayLayers = 1U;
  info.samples     = VK_SAMPLE_COUNT_1_BIT;
  info.tiling      = VK_IMAGE_TILING_OPTIMAL;
  info.usage       = usage;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  return info;
}

/// @returns The mapped memory of an allocation as 32-bit words
auto words(const Allocation& allocation) -> dakt::span<uint32t> {
  const SwvkResourceBufferInfo Info = allocation->getBufferInfo();
  return {static_cast<uint32t*>(Info.mapPtr), static_cast<usize>(Info.size / sizeof(uint32t))};
}

/// @brief Fills memory with words that depend on the position and on @p seed
void fill(const Allocation& allocation, uint32t seed) {
  constexpr uint32t kStep = 0x9E3779B1U;
  uint32t           value = seed * kStep;

  for (uint32t& word : words(allocation)) {
    word   = value;
    value += kStep;
  }
}

/// @returns Whether memory still has what @ref fill wrote
auto holds(const Allocation& allocation, uint32t seed) -> bool {
  constexpr uint32t kStep = 0x9E3779B1U;
  uint32t           value = seed * kStep;

  return dakt::ranges::all_of(words(allocation), [&value](uint32t word) -> bool {
    const bool bEqual  = word == value;
    value             += kStep;
    return bEqual;
  });
}

/// @brief Copies @p size bytes between two buffers on the GPU
void copyBuffer(const RealDevice& real, const Allocation& src, const Allocation& dst) {
  const SwvkResourceBufferInfo Src    = src->getBufferInfo();
  const SwvkResourceBufferInfo Dst    = dst->getBufferInfo();
  const VkBufferCopy           Region = {
   .srcOffset = Src.offset, .dstOffset = Dst.offset, .size = dakt::min(Src.size, Dst.size)};

  test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
    vkd.vkCmdCopyBuffer(cmd, Src.buffer, Dst.buffer, 1U, &Region);
    test::real::fullBarrier(vkd, cmd);
  });
}

/// @brief Adds up the memory of all heaps
auto totalStats(const RealDevice& real) -> SwvkMemoryStats {
  SwvkMemoryStats result;

  for (uint32t i = 0U; i < real.adapter()->memoryProperties().memoryHeapCount; i++) {
    const SwvkMemoryStats Heap  = real.device()->getMemoryStats(i);
    result.memoryAllocated     += Heap.memoryAllocated;
    result.memoryUsed          += Heap.memoryUsed;
  }

  return result;
}

/// @brief Checks that the statistics by heap, by memory type and by chunk agree
/// @param dedicated Memory in dedicated allocations, which are not part of a chunk. Includes what
///        the device allocated for itself.
void checkStats(test::Checker& checker, const RealDevice& real, VkDeviceSize dedicated) {
  SwvkMemoryAllocationStats stats;
  real.device()->getMemoryAllocationStats(stats);

  VkDeviceSize allocated = 0U;
  VkDeviceSize used      = 0U;
  usize        chunks    = 0U;

  for (const SwvkMemoryTypeStats& type : stats.memoryTypes) {
    allocated += type.allocated;
    used      += type.used;
    chunks    += type.chunkCount;
  }

  VkDeviceSize capacity = 0U;
  bool         sane     = true;

  for (const SwvkMemoryChunkStats& chunk : stats.chunks) {
    capacity += chunk.capacity;
    sane      = sane && chunk.used <= chunk.capacity && chunk.cookie != 0U;
  }

  const SwvkMemoryStats Heaps = totalStats(real);

  checker.check(Heaps.memoryAllocated == allocated && Heaps.memoryUsed == used,
                "heaps and memory types agree");
  checker.check(capacity + dedicated == allocated, "chunks and dedicated memory add up");
  checker.check(sane && chunks == stats.chunks.size() && used <= allocated, "chunk statistics");
}

/// @param own Memory that the device allocated for itself
void checkSuballocation(test::Checker& checker, const RealDevice& real, VkDeviceSize own) {
  constexpr VkDeviceSize kSize       = 4U * kKib;
  constexpr usize        kCount      = 64U;
  constexpr dakt::array  kProperties = {kVidmem, kSysmem, kCached, kMappedVidmem};

  for (const VkMemoryPropertyFlags Properties : kProperties) {
    dakt::vector<Allocation> buffers;
    buffers.reserve(kCount);

    for (usize i = 0U; i < kCount; i++) {
      buffers.push_back(createBuffer(real, kSize, Properties));
    }

    const bool bMapped = (Properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0U;

    for (const Allocation& buffer : buffers) {
      const SwvkResourceBufferInfo Info = buffer->getBufferInfo();
      const SwvkResourceMemoryInfo Mem  = buffer->getMemoryInfo();

      checker.check(!hasFlag(buffer, SwvkAllocationFlag::kOwnsBuffer)
                      && !hasFlag(buffer, SwvkAllocationFlag::kOwnsMemory)
                      && !hasFlag(buffer, SwvkAllocationFlag::kFallback),
                    "small buffers are part of a global buffer");
      checker.check((buffer->getMemoryProperties() & Properties) == Properties,
                    "the memory has the requested properties");
      checker.check(Info.size == kSize && Info.offset == Mem.offset && Info.gpuAddress != 0U,
                    "range and address of a buffer");
      checker.check((Info.mapPtr != nullptr) == bMapped, "only host-visible memory is mapped");
    }

    // All in one chunk, in different places
    dakt::ranges::sort(buffers, {}, [](const Allocation& buffer) -> VkDeviceSize {
      return buffer->getBufferInfo().gpuAddress;
    });

    bool separate = true;

    for (usize i = 1U; i < kCount; i++) {
      separate = separate
                 && buffers[i]->getBufferInfo().gpuAddress
                 >= buffers[i - 1U]->getBufferInfo().gpuAddress
                 + kSize;
    }

    checker.check(separate, "buffers do not overlap");

    if (bMapped) {
      for (usize i = 0U; i < kCount; i++) {
        fill(buffers[i], static_cast<uint32t>(i));
      }

      bool intact = true;

      for (usize i = 0U; i < kCount; i++) {
        intact = intact && holds(buffers[i], static_cast<uint32t>(i));
      }

      checker.check(intact, "mapped memory keeps what is written to it");
    }

    checkStats(checker, real, own);
  }
}

/// @brief Sends data to video memory and back
void checkRoundTrip(test::Checker& checker, const RealDevice& real) {
  constexpr VkDeviceSize kSize = 256U * kKib;
  constexpr uint32t      kSeed = 1'234U;

  // Something in front, so that offsets are not zero
  const Allocation Before      = createBuffer(real, kKib, kVidmem);
  const Allocation Upload      = createBuffer(real, kSize, kSysmem);
  const Allocation Local       = createBuffer(real, kSize, kVidmem);
  const Allocation Mapped      = createBuffer(real, kSize, kMappedVidmem);
  const Allocation Readback    = createBuffer(real, kSize, kCached);

  fill(Upload, kSeed);
  fill(Readback, 0U);

  copyBuffer(real, Upload, Local);
  copyBuffer(real, Local, Mapped);
  copyBuffer(real, Mapped, Readback);

  checker.check(holds(Mapped, kSeed), "the host sees what the GPU wrote to video memory");
  checker.check(holds(Readback, kSeed), "data survives the way through video memory");
}

/// @param own Memory that the device allocated for itself
void checkLargeAllocations(test::Checker& checker, const RealDevice& real, VkDeviceSize own) {
  // Four of them do not fit into a chunk, so each gets memory of its own
  constexpr VkDeviceSize kSize          = 80U * kMib;
  constexpr VkDeviceSize kDedicatedSize = kMib;
  constexpr uint32t      kSeed          = 77U;

  {
    const Allocation Large = createBuffer(real, kSize, kVidmem);
    checker.check(hasFlag(Large, SwvkAllocationFlag::kOwnsMemory)
                    && hasFlag(Large, SwvkAllocationFlag::kOwnsBuffer)
                    && Large->getBufferInfo().gpuAddress
                    != 0U,
                  "a large buffer has memory and a buffer of its own");
    checkStats(checker, real, own + kSize);
  }

  checkStats(checker, real, own);

  auto info  = vk::makeStruct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
  info.size  = kDedicatedSize;
  info.usage = kBufferUsage;

  auto requirements =
    vk::makeStruct<VkMemoryRequirements2>(VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2);
  checker.check(allocatorOf(real).getBufferMemoryRequirements(info, requirements)
                  && requirements.memoryRequirements.size
                  >= kDedicatedSize
                  && requirements.memoryRequirements.memoryTypeBits
                  != 0U,
                "requirements of a buffer");

  for (const VkMemoryPropertyFlags Properties : {kVidmem, kSysmem}) {
    const Allocation Dedicated = allocatorOf(real).allocateDedicatedMemory(
      requirements.memoryRequirements, {.properties = Properties, .mode = {}}, nullptr);

    checker.check(hasFlag(Dedicated, SwvkAllocationFlag::kOwnsMemory)
                    && Dedicated->getMemoryInfo().offset
                    == 0U
                    && (Dedicated->mapPtr() != nullptr)
                    == (Properties == kSysmem),
                  "dedicated memory");

    if (Dedicated->mapPtr() != nullptr) {
      fill(Dedicated, kSeed);
      checker.check(holds(Dedicated, kSeed), "dedicated memory is mapped");
    }

    checkStats(checker, real, own + Dedicated->getMemoryInfo().size);
  }
}

/// @brief Buffers for descriptors, the only ones that need a Vulkan buffer of their own
void checkDescriptorMemory(test::Checker& checker, const RealDevice& real) {
  constexpr VkDeviceSize kSize  = kMib;
  constexpr uint32t      kSeed  = 5U;

  const Model            Active = test::real::modelOf(*real.device());

  if (Active == Model::kLegacy) {
    return;
  }

  const VkBufferUsageFlags DescriptorUsage = Active == Model::kHeap
                                               ? VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT
                                               : VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;
  const VkBufferUsageFlags Usage  = DescriptorUsage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

  const Allocation         Buffer = createBuffer(real, kSize, kMappedVidmem, Usage);

  checker.check(hasFlag(Buffer, SwvkAllocationFlag::kOwnsBuffer)
                  && hasFlag(Buffer, SwvkAllocationFlag::kOwnsMemory)
                  && !hasFlag(Buffer, SwvkAllocationFlag::kCanMove)
                  && Buffer->getBufferInfo().gpuAddress
                  != 0U
                  && Buffer->mapPtr()
                  != nullptr,
                "descriptor memory is dedicated, mapped and cannot move");

  fill(Buffer, kSeed);
  checker.check(holds(Buffer, kSeed), "descriptor memory can be written");
}

void checkImages(test::Checker& checker, const RealDevice& real) {
  constexpr VkExtent3D    kTexture = {.width = 64U, .height = 64U, .depth = 1U};
  constexpr VkExtent3D    kTarget  = {.width = 1'920U, .height = 1'080U, .depth = 1U};

  const VkImageCreateInfo Texture =
    makeImageInfo(kTexture, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
  const VkImageCreateInfo Target =
    makeImageInfo(kTarget, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);

  for (const VkImageCreateInfo& info : {Texture, Target}) {
    auto requirements =
      vk::makeStruct<VkMemoryRequirements2>(VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2);
    checker.check(allocatorOf(real).getImageMemoryRequirements(info, requirements),
                  "requirements of an image");

    const Allocation Image =
      allocatorOf(real).createImageResource(info, {.properties = kVidmem, .mode = {}}, nullptr);
    const SwvkResourceMemoryInfo Memory = Image->getMemoryInfo();

    checker.check(hasFlag(Image, SwvkAllocationFlag::kOwnsImage)
                    && Image->getImageInfo().image
                    != VK_NULL_HANDLE
                    && Image->mapPtr()
                    == nullptr
                    && !hasFlag(Image, SwvkAllocationFlag::kFallback),
                  "an image in video memory");
    checker.check(Memory.size
                    >= requirements.memoryRequirements.size
                    && Memory.offset
                    % requirements.memoryRequirements.alignment
                    == 0U,
                  "size and alignment of image memory");

    // The same image, but never with memory of its own
    const Allocation Shared = allocatorOf(real).createImageResource(
      info,
      {.properties = kVidmem, .mode = SwvkAllocationModes(SwvkAllocationMode::kNoDedicated)},
      nullptr);
    checker.check(!hasFlag(Shared, SwvkAllocationFlag::kOwnsMemory), "a suballocated image");

    // Evicted resources live in system memory
    const Allocation Evicted = allocatorOf(real).createImageResource(
      info,
      {.properties = kVidmem, .mode = SwvkAllocationModes(SwvkAllocationMode::kNoDeviceMemory)},
      nullptr);
    checker.check(Evicted
                    != nullptr
                    && (Evicted->getMemoryProperties() & kVidmem)
                    == 0U
                    && hasFlag(Evicted, SwvkAllocationFlag::kFallback),
                  "an image in system memory");
  }
}

/// @brief Allocations that are handed out in lists and recycled
void checkAllocationCache(test::Checker& checker, const RealDevice& real) {
  constexpr VkDeviceSize   kSize  = 512U;
  constexpr usize          kCount = 2'000U;

  SwvkLocalAllocationCache cache  = real.device()->createAllocationCache(kBufferUsage, kSysmem);

  for (uint32t round = 0U; round < 3U; round++) {
    dakt::vector<Allocation> buffers;
    buffers.reserve(kCount);

    for (usize i = 0U; i < kCount; i++) {
      buffers.push_back(createBuffer(real, kSize, kSysmem, kBufferUsage, &cache));
      fill(buffers.back(), static_cast<uint32t>(i) + round);
    }

    bool intact = true;

    for (usize i = 0U; i < kCount; i++) {
      intact = intact && holds(buffers[i], static_cast<uint32t>(i) + round);
    }

    checker.check(intact, "cached allocations do not overlap");
    checker.check(dakt::ranges::any_of(buffers,
                                       [](const Allocation& buffer) -> bool {
                                         return hasFlag(buffer, SwvkAllocationFlag::kCanCache);
                                       }),
                  "the cache is used");
  }

  SwvkMemoryAllocationStats            stats;
  const SwvkSharedAllocationCacheStats Cache = real.device()->getMemoryAllocationStats(stats);
  checker.check(Cache.requestCount > Cache.missCount && Cache.size != 0U,
                "later rounds are served from the shared cache");
}

/// @brief Runs out of the video memory that the backend may use
void checkBudget(test::Checker& checker) {
  constexpr VkDeviceSize kSize = 40U * kMib;
  constexpr uint32t      kSeed = 11U;

  // Room for one buffer of this size, which gets memory of its own, and for the sampler heap of the
  // device, but not for two
  RealDevice real(checker, {.config = "swvk.maxMemoryBudget = 64"});

  {
    const Allocation First  = createBuffer(real, kSize, kVidmem);
    const Allocation Second = createBuffer(real, kSize, kVidmem);
    checker.check(!hasFlag(First, SwvkAllocationFlag::kFallback)
                    && (First->getMemoryProperties() & kVidmem)
                    != 0U,
                  "the first buffer fits");
    checker.check(hasFlag(Second, SwvkAllocationFlag::kFallback)
                    && (Second->getMemoryProperties() & kVidmem)
                    == 0U
                    && Second->mapPtr()
                    == nullptr,
                  "the second one goes to system memory");

    // It has to work like any other buffer
    const Allocation Upload   = createBuffer(real, kSize, kSysmem);
    const Allocation Readback = createBuffer(real, kSize, kCached);
    fill(Upload, kSeed);
    copyBuffer(real, Upload, Second);
    copyBuffer(real, Second, First);
    copyBuffer(real, First, Readback);
    checker.check(holds(Readback, kSeed), "both keep their contents");
  }

  real.finish();
}

/// @brief Allocates and frees from several threads, as the game and the backend do
void checkThreads(test::Checker& checker, const RealDevice& real) {
  constexpr usize                kThreads  = 4U;
  constexpr uint32t              kRounds   = 400U;
  constexpr usize                kLive     = 16U;
  constexpr VkDeviceSize         kSizeStep = 768U;
  constexpr uint32t              kSizes    = 40U;

  dakt::array<uint32t, kThreads> corrupted = {};

  {
    dakt::vector<dakt::jthread> threads;
    threads.reserve(kThreads);

    for (uint32t& errors : corrupted) {
      const auto Seed = static_cast<uint32t>(threads.size() + 1U);

      threads.emplace_back([&real, &errors, Seed]() -> void {
        dakt::array<Allocation, kLive> buffers;
        dakt::array<uint32t, kLive>    seeds = {};

        for (uint32t round = 0U; round < kRounds; round++) {
          const usize Slot = (usize{round} * Seed) % kLive;

          if (buffers[Slot] != nullptr && !holds(buffers[Slot], seeds[Slot])) {
            errors += 1U;
          }

          buffers[Slot] =
            createBuffer(real, kSizeStep * (1U + ((round * (Seed + 2U)) % kSizes)), kSysmem);
          seeds[Slot] = (round << 3U) + Seed;
          fill(buffers[Slot], seeds[Slot]);
        }
      });
    }
  }

  checker.check(dakt::ranges::all_of(corrupted, [](uint32t count) -> bool { return count == 0U; }),
                "threads do not get the same memory");
}

/// @brief Checks that a new device has allocated its sampler heap and nothing else
void checkNewDevice(test::Checker& checker, const RealDevice& real, const SwvkMemoryStats& stats) {
  // Up to the alignment that the driver asks for
  constexpr VkDeviceSize kMaxPadding = 64U * kKib;
  const VkDeviceSize     HeapSize    = real.device()->getSamplerDescriptorHeap().bufferSize;

  checker.check((HeapSize == 0U) == (test::real::modelOf(*real.device()) == Model::kLegacy),
                "only the legacy model has no sampler heap");
  checker.check(stats.memoryAllocated
                  == stats.memoryUsed
                  && stats.memoryUsed
                  >= HeapSize
                  && stats.memoryUsed
                  <= (HeapSize == 0U ? 0U : HeapSize + kMaxPadding),
                "a new device has allocated nothing but its sampler heap");
  checkStats(checker, real, stats.memoryAllocated);
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    const SwvkMemoryStats Before = totalStats(real);
    checkNewDevice(checker, real, Before);

    checkSuballocation(checker, real, Before.memoryAllocated);
    checkRoundTrip(checker, real);
    checkLargeAllocations(checker, real, Before.memoryAllocated);
    checkDescriptorMemory(checker, real);
    checkImages(checker, real);
    checkThreads(checker, real);

    checker.check(totalStats(real).memoryUsed == Before.memoryUsed, "everything was freed");
    checkStats(checker, real, Before.memoryAllocated);

    allocatorOf(real).performTimedTasks();
    checker.check(totalStats(real).memoryUsed == Before.memoryUsed, "cleaning up changes nothing");
  });

  checkBudget(checker);

  // On its own, since the shared cache keeps memory until the device is destroyed
  RealDevice real(checker);
  checkAllocationCache(checker, real);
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
