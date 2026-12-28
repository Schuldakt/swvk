/// @file constant_buffer_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Allocates constants on the fake driver, with and without a copy to the GPU's memory
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <d3d9/constant_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <util/error.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

using test::DeviceSetup;
using test::d3d9::Access;
using Index = D3D9ConstantBufferIndex;

/// @brief Creates a device of the backend with frontend options
auto createDevice(const char* config) -> Rc<SwvkDevice> {
  // Describes the physical device, which the second instance finds as well
  const Rc<SwvkDevice> First = fake::createDevice({});
  ::SetEnvironmentVariableA("SWVK_CONFIG", config);

  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &fake::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @returns Number of bytes in a buffer
auto sizeOf(Index index) -> VkDeviceSize {
  constexpr VkDeviceSize kConstants = VkDeviceSize{1'024U} << 10U;
  constexpr VkDeviceSize kOthers    = VkDeviceSize{64U} << 10U;

  switch (index) {
    case Index::kVsStaticConstants:
    case Index::kVsDynamicConstants:
    case Index::kPsStaticConstants : return kConstants;
    default                        : return kOthers;
  }
}

/// @returns Number of buffer copies in all command buffers, whose number only grows as long as none
///          is used again
auto countCopies() -> usize {
  usize count = 0U;

  for (const auto& pool : fake::state().pools) {
    for (const auto& buffer : pool->buffers) {
      count += static_cast<usize>(
        dakt::ranges::count_if(buffer->commands, [](const dakt::string& command) -> bool {
          return command.starts_with("CopyBuffer2");
        }));
    }
  }

  return count;
}

auto isAligned(const void* pointer, VkDeviceSize alignment) -> bool {
  return dakt::bit_cast<uintptrt>(pointer) % alignment == 0U;
}

/// @brief Fills a buffer completely, and starts again
void checkWrap(test::Checker& checker, const DeviceSetup& setup, Index index) {
  constexpr VkDeviceSize kRequest  = 100U;

  D3D9ConstantBuffer&    buffer    = Access(setup.device()).constantBuffer(index);
  const VkDeviceSize     Alignment = buffer.getAlignment();
  const VkDeviceSize     PieceSize = align(kRequest, Alignment);
  const auto             Count     = static_cast<uint32t>(sizeOf(index) / PieceSize);

  checker.check(Alignment >= kCacheLineSize && Alignment % kCacheLineSize == 0U, "cache lines");

  const dakt::span<dakt::byte> First    = buffer.alloc(kRequest);
  const dakt::byte*            pNext    = First.data();
  bool                         adjacent = isAligned(First.data(), kCacheLineSize);

  for (uint32t i = 1U; i < Count; i++) {
    const dakt::span<dakt::byte> Piece = buffer.alloc(kRequest);
    pNext                              = dakt::next(pNext, static_cast<ptrdifft>(PieceSize));
    adjacent = adjacent && Piece.data() == pNext && Piece.size() == PieceSize;
    dakt::ranges::fill(Piece, dakt::byte{1U});
  }

  checker.check(First.size() == PieceSize && adjacent, "one piece behind the other");

  // The GPU has not read the old memory yet, so this has to be another one
  const dakt::span<dakt::byte> Second = buffer.alloc(kRequest);
  const auto                   Offset =
    dakt::bit_cast<uintptrt>(Second.data()) - dakt::bit_cast<uintptrt>(First.data());
  checker.check(Offset >= sizeOf(index), "new memory");

  const dakt::span<dakt::byte> Whole = buffer.alloc(sizeOf(index));
  checker.check(Whole.size() == sizeOf(index), "all of it at once");
}

void checkTyped(test::Checker& checker, const DeviceSetup& setup) {
  struct Item {
      dakt::array<float, 3> values = {};
  };

  constexpr usize        kCount = 5U;
  D3D9ConstantBuffer&    buffer = Access(setup.device()).constantBuffer(Index::kPsShared);
  const dakt::span<Item> Items  = buffer.allocTyped<Item>(kCount);
  dakt::ranges::fill(Items, Item());
  checker.check(Items.size() == kCount, "without the padding");
}

/// @brief Counts the copies to the memory of the GPU
/// @param setup A device without any commands so far
/// @param chunks Number of chunks of the command stream to use
/// @param expected Number of copies that the backend records
void checkUploads(test::Checker&     checker,
                  const DeviceSetup& setup,
                  uint32t            chunks,
                  usize              expected) {
  constexpr VkDeviceSize kSize   = 256U;
  constexpr uint32t      kPieces = 10U;

  D3D9ConstantBuffer&    buffer  = Access(setup.device()).constantBuffer(Index::kPsStaticConstants);

  const usize            Before  = countCopies();

  for (uint32t chunk = 0U; chunk < chunks; chunk++) {
    for (uint32t i = 0U; i < kPieces; i++) {
      dakt::ranges::fill(buffer.alloc(kSize), dakt::byte{0U});
    }

    setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  }

  setup->flush();
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  setup->getSwvkDevice()->waitForIdle();
  checker.check(countCopies() == Before + expected, "one copy for all pieces of a submission");
}

/// @brief Two buffers in turn, one of which starts again at the beginning
void checkMixedUploads(test::Checker& checker, const DeviceSetup& setup) {
  constexpr VkDeviceSize kSize   = 256U;
  constexpr uint32t      kPieces = 12U;
  /// One for the first buffer, and one for each part of the second one
  constexpr usize     kCopies    = 3U;

  Access              access(setup.device());
  D3D9ConstantBuffer& pixel    = access.constantBuffer(Index::kPsStaticConstants);
  D3D9ConstantBuffer& vertex   = access.constantBuffer(Index::kVsStaticConstants);

  const VkDeviceSize  WholeEnd = sizeOf(Index::kVsStaticConstants) - (kSize * kPieces / 2U);
  const usize         Before   = countCopies();

  (void)vertex.alloc(WholeEnd);

  for (uint32t i = 0U; i < kPieces; i++) {
    (void)pixel.alloc(kSize);
    (void)vertex.alloc(kSize);
    setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  }

  setup->flush();
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  setup->getSwvkDevice()->waitForIdle();
  checker.check(countCopies() == Before + kCopies, "pieces of two buffers in turn");
}

/// @brief Starts again at the beginning although there is no more memory
void checkOutOfMemory(test::Checker& checker, const DeviceSetup& setup) {
  constexpr VkDeviceSize kSize     = VkDeviceSize{1'024U} << 10U;
  constexpr uint32t      kAttempts = 400U;

  D3D9ConstantBuffer&    buffer = Access(setup.device()).constantBuffer(Index::kVsStaticConstants);
  const dakt::byte*      pFirst = buffer.alloc(kSize).data();

  // The GPU does nothing on its own here, so everything stays in use until somebody waits
  const Rc<SwvkDevice>&        device = setup->getSwvkDevice();
  dakt::vector<Rc<SwvkBuffer>> blocks;

  try {
    for (uint32t i = 0U; i < kAttempts; i++) {
      blocks.push_back(device->createBuffer(
        {
         .size   = kSize,
         .usage  = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
         .stages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
         .access = VK_ACCESS_UNIFORM_READ_BIT,
        },
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
    }
  } catch (const SwvkError&) {
    checker.check(!blocks.empty(), "the memory is full");
  }

  checker.check(blocks.size() < kAttempts, "there is a limit");

  const dakt::span<dakt::byte> Again = buffer.alloc(kSize);
  checker.check(Again.size() == kSize && Again.data() != nullptr, "there is still a buffer");
  checker.check(Again.data() == pFirst, "it is the old one");
  dakt::ranges::fill(Again, dakt::byte{1U});
}

auto run() -> int {
  test::Checker checker;

  fake::install();
  fake::reset();

  for (const bool bDma : {false, true}) {
    // A device of its own for each, whose buffers are still empty
    const char* szConfig =
      bDma ? "d3d9.deviceLocalConstantBuffers = True" : "d3d9.deviceLocalConstantBuffers = False";
    const Rc<SwvkDevice> Device = createDevice(szConfig);

    {
      const DeviceSetup Setup(Device);

      for (uint32t i = 0U; i < kD3D9ConstantBufferCount; i++) {
        checkWrap(checker, Setup, static_cast<Index>(i));
      }
    }

    {
      const DeviceSetup Setup(Device);
      checkTyped(checker, Setup);
    }

    if (bDma) {
      const DeviceSetup Setup(createDevice(szConfig));
      checkMixedUploads(checker, Setup);
    }

    for (const uint32t Chunks : {1U, 2U, 3U}) {
      const DeviceSetup Setup(createDevice(szConfig));
      checkUploads(checker, Setup, Chunks, bDma ? 1U : 0U);
    }

    {
      const DeviceSetup Setup(Device);
      checkOutOfMemory(checker, Setup);
    }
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
