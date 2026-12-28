/// @file buffer_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Locks buffers on the Vulkan driver of the machine and reads back what the GPU sees
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <sync/signal.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::DeviceSetup;
using test::real::RealDevice;
using Words                     = dakt::vector<uint32t>;

constexpr uint32t kWordSize     = sizeof(uint32t);
constexpr DWORD   kStaticUsage  = D3DUSAGE_WRITEONLY;
constexpr DWORD   kDynamicUsage = D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC;

/// @brief What the GPU read from a buffer
struct Reading {
    Rc<SwvkBuffer>     result;

    [[nodiscard]] auto words() const -> Words {
      Words words(result->info().size / kWordSize);
      dakt::memcpy(words.data(), result->mapPtr(0U), words.size() * kWordSize);
      return words;
    }
};

/// @brief Makes the GPU copy a buffer, after everything that was recorded so far
///
/// Only waits until the copy is recorded. The result is valid once the device is idle.
template <typename Buffer>
auto readBuffer(const DeviceSetup& setup, const Com<Buffer>& buffer) -> Reading {
  const D3D9CommonBuffer& common = buffer->getCommonBuffer();
  Reading                 reading;

  reading.result = setup->getSwvkDevice()->createBuffer(
    {
     .size   = common.desc().size,
     .usage  = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
     .stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
     .access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT,
    },
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
      | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
      | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);

  const auto Recorded = makeRc<sync::Fence>();
  auto       command  = [cSource   = common.getBuffer(D3D9CommonBufferType::kReal),
                         cResult   = reading.result,
                         cRecorded = Recorded](SwvkContext* context) -> void {
    context->copyBuffer(cResult, 0U, cSource, 0U, cResult->info().size);
    cRecorded->signal(1U);
  };

  // Injected commands overtake those that wait, so there must not be any
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

  SwvkCsChunkRef chunk = setup->allocCsChunk();

  if (chunk->push(command)) {
    setup->injectCsChunk(dakt::move(chunk));
    Recorded->wait(1U);
  }

  return reading;
}

/// @brief Submits everything and waits for the GPU
void finish(const DeviceSetup& setup) {
  setup->flush();
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  setup->getSwvkDevice()->waitForIdle();
}

/// @returns Words that differ from those of any other seed
auto pattern(usize count, uint32t seed) -> Words {
  constexpr uint32t kStep = 0x0001'0000U;
  Words             words(count);
  dakt::ranges::iota(words, seed * kStep);
  return words;
}

/// @brief Locks a buffer and writes to it, as the game does
/// @param first The first word
/// @param all Whether to pass 0 for the size, as is usual for the whole buffer
/// @returns Whether every call succeeded
template <typename Buffer>
auto write(
  const Com<Buffer>& buffer, dakt::span<const uint32t> words, uint32t first, bool all, DWORD flags)
  -> bool {
  void*      pData  = nullptr;
  const auto Offset = static_cast<uint32t>(first * kWordSize);
  const auto Size   = static_cast<uint32t>(all ? 0U : words.size_bytes());

  if (buffer->Lock(Offset, Size, &pData, flags) != D3D_OK) {
    return false;
  }

  dakt::memcpy(pData, words.data(), words.size_bytes());
  return buffer->Unlock() == D3D_OK;
}

template <typename Buffer>
auto createBuffer(const DeviceSetup& setup, UINT size, DWORD usage, D3DPOOL pool = D3DPOOL_DEFAULT)
  -> Com<Buffer> {
  constexpr bool kVertex = dakt::is_same_v<Buffer, D3D9VertexBuffer>;

  return setup.createBuffer<Buffer>({
   .type   = kVertex ? D3DRTYPE_VERTEXBUFFER : D3DRTYPE_INDEXBUFFER,
   .size   = size,
   .usage  = usage,
   .format = kVertex ? D3D9Format::kVertexData : D3D9Format::kIndex16,
   .pool   = pool,
  });
}

/// @brief Writes a whole buffer and then parts of it, with every flag
template <typename Buffer>
void checkFlags(test::Checker& checker, const DeviceSetup& setup, UINT size, DWORD usage) {
  const auto Count  = static_cast<uint32t>(size / kWordSize);
  const auto Object = createBuffer<Buffer>(setup, size, usage);
  uint32t    seed   = 1U;
  Words      model  = pattern(Count, seed);

  checker.check(write(Object, model, 0U, true, 0U), "the whole buffer, without flags");
  dakt::vector<dakt::pair<Reading, Words>> readings;
  readings.emplace_back(readBuffer(setup, Object), model);

  for (const DWORD dwFlags : {DWORD{D3DLOCK_DISCARD},
                              DWORD{D3DLOCK_NOOVERWRITE},
                              DWORD{D3DLOCK_READONLY},
                              DWORD{D3DLOCK_NOSYSLOCK},
                              DWORD{0U}}) {
    // A discard leaves nothing of the old contents, so it has to write everything
    const bool    bAll  = dwFlags == D3DLOCK_DISCARD;
    const uint32t First = bAll ? 0U : Count / 4U;
    const Words   Part  = pattern(bAll ? Count : Count / 2U, ++seed);

    // Without a wait for the GPU, only no overwrite needs it to be done with the range
    if (dwFlags == D3DLOCK_NOOVERWRITE) {
      finish(setup);
    }

    checker.check(write(Object, Part, First, bAll, dwFlags), "a lock with flags");
    dakt::ranges::copy(Part, dakt::span(model).subspan(First).begin());
    readings.emplace_back(readBuffer(setup, Object), model);
  }

  finish(setup);

  for (const auto& [Result, Expected] : readings) {
    checker.check(Result.words() == Expected, "the GPU sees what was written before it reads");
  }
}

/// @brief Writes to one buffer in every frame while the GPU still reads from earlier ones
void checkFrames(test::Checker& checker, const DeviceSetup& setup, DWORD usage, DWORD flags) {
  // The buffer of the interface that the game locks most
  constexpr UINT              kSize    = 48'000U;
  constexpr uint32t           kFrames  = 120U;

  const Com<D3D9VertexBuffer> Vertices = createBuffer<D3D9VertexBuffer>(setup, kSize, usage);
  dakt::vector<Reading>       readings;
  bool                        bWritten = true;

  for (uint32t frame = 0U; frame < kFrames; frame++) {
    bWritten = write(Vertices, pattern(kSize / kWordSize, frame + 1U), 0U, true, flags) && bWritten;
    readings.push_back(readBuffer(setup, Vertices));
  }

  finish(setup);
  checker.check(bWritten, "every frame is written");

  uint32t correct = 0U;

  for (uint32t frame = 0U; frame < kFrames; frame++) {
    correct += readings[frame].words() == pattern(kSize / kWordSize, frame + 1U) ? 1U : 0U;
  }

  checker.check(correct == kFrames, "no frame overwrites the one before");
}

/// @brief Fills more than one chunk of the command stream with uploads
void checkManyUploads(test::Checker& checker, const DeviceSetup& setup) {
  constexpr uint32t          kWords = 4'096U;

  const Com<D3D9IndexBuffer> Indices =
    createBuffer<D3D9IndexBuffer>(setup, kWords * kWordSize, kStaticUsage);
  const Words Expected = pattern(kWords, 3U);
  bool        bWritten = write(Indices, pattern(kWords, 2U), 0U, true, 0U);

  for (uint32t i = 0U; i < kWords; i++) {
    bWritten = write(Indices, dakt::span(Expected).subspan(i, 1U), i, false, 0U) && bWritten;
  }

  const Reading Result = readBuffer(setup, Indices);
  finish(setup);
  checker.check(bWritten && Result.words() == Expected, "one upload for every word");
}

/// @brief Reads from a static buffer and changes a part of what is locked
///
/// The copy of the contents is gone by then, so it has to come back from the GPU.
void checkPartialChange(test::Checker& checker, const DeviceSetup& setup) {
  constexpr uint32t kWords   = 5'000U;
  constexpr uint32t kChanged = 1'234U;
  constexpr uint32t kValue   = 0xDEAD'BEEFU;

  const auto        Object   = createBuffer<D3D9VertexBuffer>(setup, kWords * kWordSize, 0U);
  Words             model    = pattern(kWords, 1U);
  checker.check(write(Object, model, 0U, true, 0U) && !Object->getCommonBuffer().hasCopy(),
                "written and released");

  for (uint32t round = 0U; round < 3U; round++) {
    void* pData = nullptr;
    checker.check(Object->Lock(0U, 0U, &pData, 0U) == D3D_OK, "locked again");

    const dakt::span<uint32t> Locked(static_cast<uint32t*>(pData), kWords);
    checker.check(dakt::ranges::equal(Locked, model), "the contents are there");

    Locked[kChanged + round] = kValue;
    model[kChanged + round]  = kValue;
    checker.check(Object->Unlock() == D3D_OK, "unlocked");
  }

  const Reading Result = readBuffer(setup, Object);
  finish(setup);
  checker.check(Result.words() == model, "what was left out is as before");
}

/// @brief Uploads managed buffers, which the game does not have
void checkManaged(test::Checker& checker, const DeviceSetup& setup) {
  constexpr UINT              kSize = 1'024U;

  const Com<D3D9VertexBuffer> Vertices =
    createBuffer<D3D9VertexBuffer>(setup, kSize, kStaticUsage, D3DPOOL_MANAGED);
  const Words Expected = pattern(kSize / kWordSize, 1U);

  checker.check(write(Vertices, Expected, 0U, true, 0U), "write");
  Vertices->PreLoad();

  const Reading Result = readBuffer(setup, Vertices);
  finish(setup);
  checker.check(Result.words() == Expected, "preloaded");
}

void checkDevice(test::Checker& checker, const RealDevice& real) {
  // The smallest and the largest dynamic buffer of the game, and the median
  constexpr UINT    kSmall  = 128U;
  constexpr UINT    kMedium = 1'024U;
  constexpr UINT    kLarge  = 960'000U;

  const DeviceSetup Setup(real.device());

  for (const uint32t Size : {kSmall, kMedium, kLarge}) {
    for (const DWORD dwUsage : {kStaticUsage, kDynamicUsage, DWORD{0U}, DWORD{D3DUSAGE_DYNAMIC}}) {
      checkFlags<D3D9VertexBuffer>(checker, Setup, Size, dwUsage);
      checkFlags<D3D9IndexBuffer>(checker, Setup, Size, dwUsage);
    }
  }

  checkFrames(checker, Setup, kDynamicUsage, D3DLOCK_DISCARD);
  checkFrames(checker, Setup, kDynamicUsage, 0U);
  checkFrames(checker, Setup, kStaticUsage, 0U);
  checkManyUploads(checker, Setup);
  checkManaged(checker, Setup);

  checker.check(Setup->getLosableCounter() == 0U, "all buffers are gone");

  // A device of its own, since one stops to release copies after some readbacks
  const DeviceSetup Fresh(real.device());
  checkPartialChange(checker, Fresh);
}

void run(test::Checker& checker) {
  test::real::forEachModel(
    checker, [&checker](const RealDevice& real) -> void { checkDevice(checker, real); });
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
