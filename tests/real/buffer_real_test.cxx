/// @file buffer_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks buffers and buffer views on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <string_view>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::Model;
using test::real::RealDevice;

constexpr VkDeviceSize          kBufferSize = 65'536U;

constexpr VkMemoryPropertyFlags kVidmem     = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kSysmem =
  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr VkMemoryPropertyFlags kCached = kSysmem | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

constexpr VkBufferUsageFlags    kTransfer =
  VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

/// @brief What a kind of D3D9 buffer is created with
struct Kind {
    VkBufferUsageFlags    usage  = 0U;
    VkPipelineStageFlags  stages = 0U;
    VkAccessFlags         access = 0U;
    VkMemoryPropertyFlags memory = 0U;
};

constexpr auto kKinds = dakt::to_array<Kind>({
 // Vertex and index buffers in the default pool
 {                                      .usage  = kTransfer | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
  .stages = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
  .access = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
  .memory = kVidmem          },
 {                                       .usage  = kTransfer | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
  .stages = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
  .access = VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
  .memory = kVidmem          },
 // Dynamic vertex buffers and shader constants, written by the host
 {                                      .usage  = kTransfer | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
  .stages = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_HOST_BIT,
  .access = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_HOST_WRITE_BIT,
  .memory = kVidmem | kSysmem},
 {.usage  = kTransfer | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
  .stages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
  .access = VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT,
  .memory = kVidmem | kSysmem},
 // Staging buffers, for uploads and for reading back
 {                                                                          .usage  = kTransfer,
  .stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
  .access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_WRITE_BIT,
  .memory = kSysmem          },
 {                                                                          .usage  = kTransfer,
  .stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
  .access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT,
  .memory = kCached          },
});

auto createBuffer(const RealDevice& real, const Kind& kind, VkDeviceSize size = kBufferSize)
  -> Rc<SwvkBuffer> {
  return real.device()->createBuffer(
    {
     .size      = size,
     .usage     = kind.usage,
     .stages    = kind.stages,
     .access    = kind.access,
     .debugName = "Real buffer",
    },
    kind.memory);
}

auto stagingBuffer(const RealDevice& real, VkMemoryPropertyFlags memory = kSysmem)
  -> Rc<SwvkBuffer> {
  return createBuffer(real,
                      {
                       .usage  = kTransfer,
                       .stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                       .access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                       .memory = memory,
                      });
}

/// @returns The mapped memory of a buffer as 32-bit words
auto words(const SwvkBuffer& buffer) -> dakt::span<uint32t> {
  return {static_cast<uint32t*>(buffer.mapPtr(0U)),
          static_cast<usize>(buffer.info().size / sizeof(uint32t))};
}

/// @brief Fills a buffer with words that depend on the position and on @p seed
void fill(const SwvkBuffer& buffer, uint32t seed) {
  for (uint32t value = seed; uint32t& word : words(buffer)) {
    word   = value;
    value += seed;
  }
}

/// @returns Whether a buffer has what @ref fill wrote
auto holds(const SwvkBuffer& buffer, uint32t seed) -> bool {
  uint32t value = seed;

  return dakt::ranges::all_of(words(buffer), [&value, seed](uint32t word) -> bool {
    return word == dakt::exchange(value, value + seed);
  });
}

/// @brief Copies the whole of a buffer on the GPU
void copyBuffer(const RealDevice&             real,
                const SwvkResourceBufferInfo& src,
                const SwvkResourceBufferInfo& dst) {
  const VkBufferCopy Region = {.srcOffset = src.offset, .dstOffset = dst.offset, .size = src.size};

  test::real::execute(*real.device(), [&](const vk::DeviceFn& vkd, VkCommandBuffer cmd) -> void {
    vkd.vkCmdCopyBuffer(cmd, src.buffer, dst.buffer, 1U, &Region);
    test::real::fullBarrier(vkd, cmd);
  });
}

void checkKinds(test::Checker& checker, const RealDevice& real) {
  uint32t              seed     = 1U;
  const Rc<SwvkBuffer> Upload   = stagingBuffer(real);
  const Rc<SwvkBuffer> Readback = stagingBuffer(real, kCached);

  for (const Kind& kind : kKinds) {
    const Rc<SwvkBuffer>         Buffer = createBuffer(real, kind);
    const SwvkResourceBufferInfo Slice  = Buffer->getSliceInfo();
    const bool bMapped                  = (kind.memory & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0U;

    checker.check(Slice.buffer != VK_NULL_HANDLE && Slice.size == kBufferSize, "a buffer");
    checker.check(Slice.gpuAddress != 0U, "every buffer has an address");
    checker.check((Slice.mapPtr != nullptr) == bMapped && Buffer->canRelocate() == !bMapped,
                  "mapped buffers stay where they are");
    checker.check((Buffer->storage()->getMemoryProperties() & kind.memory) == kind.memory,
                  "memory properties");

    seed += 2U;
    fill(*Upload, seed);
    copyBuffer(real, Upload->getSliceInfo(), Slice);
    copyBuffer(real, Slice, Readback->getSliceInfo());
    checker.check(holds(*Readback, seed), "contents survive");

    if (bMapped) {
      checker.check(holds(*Buffer, seed), "contents are visible to the host");
    }
  }
}

/// @returns Whether any byte of the descriptor data was written
auto hasData(const SwvkDescriptor& descriptor) -> bool {
  return dakt::ranges::any_of(descriptor.descriptor, [](char value) -> bool { return value != 0; });
}

/// @brief Checks a descriptor against what the descriptor model needs
void checkDescriptor(test::Checker&        checker,
                     Model                 model,
                     const SwvkDescriptor* descriptor,
                     bool                  raw) {
  checker.check(descriptor != nullptr, "the view has a descriptor");

  if (descriptor == nullptr) {
    return;
  }

  checker.check(hasData(*descriptor) == (model != Model::kLegacy),
                "descriptor data is written unless the model is legacy");

  if (raw) {
    checker.check(descriptor->legacy.buffer().buffer != VK_NULL_HANDLE, "raw buffer info");
  } else {
    checker.check((descriptor->legacy.bufferView() != VK_NULL_HANDLE) == (model == Model::kLegacy),
                  "only the legacy model needs a buffer view");
  }
}

void checkViews(test::Checker& checker, const RealDevice& real) {
  constexpr VkDeviceSize kOffset  = 4'096U;
  constexpr VkDeviceSize kSize    = 8'192U;
  constexpr VkDeviceSize kTexel   = 4U;

  constexpr auto         kFormats = dakt::to_array<VkFormat>({
   VK_FORMAT_R8G8B8A8_UNORM,
   VK_FORMAT_R32_UINT,
   VK_FORMAT_R32_SFLOAT,
  });

  const Rc<SwvkBuffer>   Buffer   = createBuffer(
    real,
    {
     .usage  = kTransfer
               | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
               | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT
               | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
     .stages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
     .access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
     .memory = kVidmem,
    });

  const Model Active = test::real::modelOf(*real.device());

  for (const VkFormat Format : kFormats) {
    for (const VkBufferUsageFlagBits Usage :
         {VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT}) {
      const Rc<SwvkBufferView> View =
        Buffer->createView({.format = Format,
                            .usage  = static_cast<VkBufferUsageFlags>(Usage),
                            .offset = kOffset,
                            .size   = kSize});

      checker.check(View->elementCount() == kSize / kTexel, "number of texels");
      checkDescriptor(checker, Active, View->getDescriptor(false), false);
      checkDescriptor(checker, Active, View->getDescriptor(true), true);
    }
  }

  const Rc<SwvkBufferView> Raw = Buffer->createView({.format = VK_FORMAT_UNDEFINED,
                                                     .usage  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                     .offset = 0U,
                                                     .size   = kSize});
  checkDescriptor(checker, Active, Raw->getDescriptor(true), true);
  checker.check(Raw->getDescriptor(false) == nullptr, "a raw view has no formatted descriptor");
}

/// @brief Moves a buffer the way the context does it for defragmentation
void checkRelocation(test::Checker& checker, const RealDevice& real) {
  constexpr uint32t    kSeed    = 99U;

  const Rc<SwvkBuffer> Upload   = stagingBuffer(real);
  const Rc<SwvkBuffer> Readback = stagingBuffer(real, kCached);
  const Rc<SwvkBuffer> Buffer =
    createBuffer(real,
                 {
                  .usage  = kTransfer | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
                  .stages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                  .access = VK_ACCESS_SHADER_READ_BIT,
                  .memory = kVidmem,
                 });
  const Rc<SwvkBufferView> View = Buffer->createView({
   .format = VK_FORMAT_R32_UINT,
   .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
   .offset = 0U,
   .size   = kBufferSize,
  });

  fill(*Upload, kSeed);
  copyBuffer(real, Upload->getSliceInfo(), Buffer->getSliceInfo());

  // To other video memory, to system memory and back
  for (const SwvkAllocationModes Mode : {SwvkAllocationModes(),
                                         SwvkAllocationModes(SwvkAllocationMode::kNoDeviceMemory),
                                         SwvkAllocationModes(SwvkAllocationMode::kNoFallback)}) {
    const SwvkDescriptor*      pBefore = View->getDescriptor(false);
    Rc<SwvkResourceAllocation> storage = Buffer->relocateStorage(Mode);

    checker.check(storage != nullptr, "new storage");

    if (storage == nullptr) {
      continue;
    }

    const bool bVidmem = (storage->getMemoryProperties() & kVidmem) != 0U;
    checker.check(bVidmem != Mode.test(SwvkAllocationMode::kNoDeviceMemory),
                  "the storage is where it was asked for");

    copyBuffer(real, Buffer->getSliceInfo(), storage->getBufferInfo());

    // The old storage has to stay alive until the GPU is done, which it is
    const Rc<SwvkResourceAllocation> Old = Buffer->assignStorage(dakt::move(storage));
    checker.check(Old != Buffer->storage() && View->getDescriptor(false) != pBefore,
                  "views follow the new storage");
  }

  copyBuffer(real, Buffer->getSliceInfo(), Readback->getSliceInfo());
  checker.check(holds(*Readback, kSeed), "contents survive the moves");
  checker.check(Upload->relocateStorage({}) == nullptr, "a mapped buffer is not moved");
}

/// @brief New storage for every use, as for a buffer that is locked with D3DLOCK_DISCARD
void checkDiscard(test::Checker& checker, const RealDevice& real) {
  constexpr VkDeviceSize   kSize   = 1'024U;
  constexpr uint32t        kRounds = 500U;

  SwvkLocalAllocationCache cache   = real.device()->createAllocationCache(
    kTransfer | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, kVidmem | kSysmem);
  const Rc<SwvkBuffer> Buffer = createBuffer(real, kKinds[2U], kSize);

  bool                 intact = true;

  for (uint32t round = 1U; round <= kRounds; round++) {
    const Rc<SwvkResourceAllocation> Old = Buffer->assignStorage(Buffer->allocateStorage(&cache));
    fill(*Buffer, round);
    intact = intact && Old != Buffer->storage() && holds(*Buffer, round);
  }

  checker.check(intact, "discarded buffers are writable right away");
}

void checkDebugNames(test::Checker& checker) {
  constexpr VkDeviceSize kLarge = VkDeviceSize{80U} << 20U;

  RealDevice             real(checker, {.debug = "capture"});

  {
    // The first is a range of a global buffer, the second has a Vulkan buffer that is named
    for (const VkDeviceSize Size : {kBufferSize, kLarge}) {
      const Rc<SwvkBuffer> Buffer = createBuffer(real, kKinds[0U], Size);
      checker.check(dakt::string_view(Buffer->getDebugName()).starts_with("Real buffer ("),
                    "name from the create info");

      Buffer->setDebugName("Other");
      checker.check(dakt::string_view(Buffer->getDebugName()).starts_with("Other ("), "new name");
    }
  }

  real.finish();
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    checkKinds(checker, real);
    checkViews(checker, real);
    checkRelocation(checker, real);
    checkDiscard(checker, real);
  });

  checkDebugNames(checker);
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
