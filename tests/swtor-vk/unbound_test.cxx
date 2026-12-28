/// @file unbound_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the dummy resources on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <span>
#include <string_view>
#include <type_traits>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_sampler.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/unbound.hxx>
#include <util/error.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake            = test::fake::sampler;
namespace fake_descriptor = test::fake::descriptor;
namespace fake_memory     = test::fake::memory;

static_assert(!dakt::is_copy_constructible_v<SwvkUnboundResources>);
static_assert(!dakt::is_move_constructible_v<SwvkUnboundResources>);

constexpr auto kModels = dakt::to_array<fake::Model>({
 fake::Model::kLegacy,
 fake::Model::kBuffer,
 fake::Model::kHeap,
});

/// @returns Whether the whole buffer is mapped and zero
auto isZero(const SwvkResourceBufferInfo& info) -> bool {
  if (info.mapPtr == nullptr) {
    return false;
  }

  return dakt::ranges::all_of(
    dakt::span(static_cast<const unsigned char*>(info.mapPtr), static_cast<usize>(info.size)),
    [](unsigned char value) -> bool { return value == 0U; });
}

/// @brief Everything is created on the first use, and only once
void checkLazy(test::Checker& checker) {
  for (const fake::Model Model : kModels) {
    fake::reset();

    {
      const Rc<SwvkDevice> Device     = fake::createDevice(Model);
      const auto           MemoryUsed = [&Device]() -> uint64t {
        return Device->getMemoryStats(0U).memoryUsed;
      };

      const uint64t        Before = MemoryUsed();

      SwvkUnboundResources dummies(Device.ptr());
      checker.check(Before == MemoryUsed(), "nothing is created up front");

      const SwvkResourceBufferInfo First = dummies.bufferInfo();
      const uint64t                After = MemoryUsed();
      checker.check(After - Before == kMaxUniformBufferSize, "the first use creates the buffer");
      checker.check(First.buffer != VK_NULL_HANDLE && First.gpuAddress != 0U, "a buffer");
      checker.check(First.size == kMaxUniformBufferSize && isZero(First), "filled with zeroes");

      const SwvkResourceBufferInfo Second = dummies.bufferInfo();
      checker.check(Second.buffer
                      == First.buffer
                      && Second.offset
                      == First.offset
                      && Second.mapPtr
                      == First.mapPtr
                      && MemoryUsed()
                      == After,
                    "the buffer is created once");

      const SwvkSamplerDescriptor Sampler = dummies.samplerInfo();
      const SwvkSamplerDescriptor Again   = dummies.samplerInfo();
      checker.check((Sampler.samplerObject != VK_NULL_HANDLE) == (Model != fake::Model::kHeap),
                    "a sampler object unless there is a descriptor heap");
      checker.check(Sampler.samplerObject
                      == Again.samplerObject
                      && Sampler.samplerIndex
                      == Again.samplerIndex
                      && MemoryUsed()
                      == After,
                    "the sampler is created once");

      // The pool shares samplers, and always has one with these properties
      checker.check(Sampler.samplerIndex == 0U, "the default sampler of the pool");
    }

    checker.check(fake::isClean(), "nothing is left behind");
  }
}

/// @brief What the sampler is created with
void checkSampler(test::Checker& checker) {
  constexpr float kMaxLod = 4'095.0F / 256.0F;

  fake::reset();

  {
    const Rc<SwvkDevice>        Device = fake::createDevice(fake::Model::kLegacy);
    SwvkUnboundResources        dummies(Device.ptr());

    const SwvkSamplerDescriptor Sampler = dummies.samplerInfo();
    const fake::CreateInfo&     created =
      fake_descriptor::detail::objectOf<fake::Sampler>(Sampler.samplerObject).info;

    checker.check(created.info.minFilter
                    == VK_FILTER_LINEAR
                    && created.info.magFilter
                    == VK_FILTER_LINEAR
                    && created.info.mipmapMode
                    == VK_SAMPLER_MIPMAP_MODE_LINEAR,
                  "linear filter");
    checker.check(created.info.addressModeU
                    == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                    && created.info.addressModeV
                    == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                    && created.info.addressModeW
                    == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                  "clamped to the edge");
    checker.check(created.info.minLod
                    == 0.0F
                    && created.info.maxLod
                    == kMaxLod
                    && created.info.mipLodBias
                    == 0.0F,
                  "all levels of detail");
    checker.check(created.info.anisotropyEnable
                    == VK_FALSE
                    && created.info.compareEnable
                    == VK_FALSE
                    && created.info.unnormalizedCoordinates
                    == VK_FALSE
                    && created.chain.empty(),
                  "nothing else");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @brief What the buffer is created with
///
/// Buffers are ranges of larger ones that support every usage. Only if the memory type seemed not
/// to support a usage when the device was created, a buffer has a Vulkan buffer of its own.
void checkBuffer(test::Checker& checker) {
  constexpr VkBufferUsageFlags kUsage   = VK_BUFFER_USAGE_TRANSFER_DST_BIT
                                          | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                                          | VK_BUFFER_USAGE_INDEX_BUFFER_BIT
                                          | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                                          | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                                          | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT
                                          | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
  constexpr VkBufferUsageFlags kMissing = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;

  fake::reset();
  fake_memory::state().bufferUsage = ~kMissing;

  {
    const Rc<SwvkDevice> Device      = fake::createDevice(fake::Model::kLegacy);
    fake_memory::state().bufferUsage = ~0U;

    SwvkUnboundResources         dummies(Device.ptr());
    const SwvkResourceBufferInfo Info   = dummies.bufferInfo();
    const auto&                  buffer = fake_memory::fromHandle<fake_memory::Buffer>(Info.buffer);

    checker.check(buffer.size == kMaxUniformBufferSize && buffer.flags == 0U, "size of the buffer");
    checker.check((buffer.usage & ~VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) == kUsage,
                  "usage of the buffer");
    checker.check(buffer.memory != nullptr && buffer.memory->typeIndex == 0U,
                  "in video memory that the host can write to");
    checker.check(isZero(Info), "filled with zeroes");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @returns Whether @p fn throws an @c SwvkError
template <typename Fn> auto throws(const Fn& fn) -> bool {
  try {
    static_cast<void>(fn());
    return false;
  } catch (const SwvkError&) {
    return true;
  }
}

/// @brief A failure is reported, and the next use tries again
void checkFailure(test::Checker& checker) {
  constexpr uint32t kMany = 100U;

  fake::reset();

  {
    const Rc<SwvkDevice> Device = fake::createDevice(fake::Model::kLegacy);
    SwvkUnboundResources dummies(Device.ptr());

    fake_memory::state().allocateFailures = kMany;
    checker.check(throws([&dummies]() -> auto { return dummies.bufferInfo(); }), "out of memory");

    fake_memory::state().allocateFailures = 0U;
    checker.check(isZero(dummies.bufferInfo()), "the next use creates the buffer");
  }

  checker.check(fake::isClean(), "nothing is left behind");
}

/// @brief Several threads that need the resources for the first time at once
void checkThreads(test::Checker& checker) {
  constexpr usize kThreads = 8U;
  constexpr int   kRounds  = 20;

  struct Result {
      SwvkResourceBufferInfo buffer;
      SwvkSamplerDescriptor  sampler;
      bool                   zero = false;
  };

  for (int i = 0; i < kRounds; i++) {
    fake::reset();

    {
      const Rc<SwvkDevice>          Device = fake::createDevice(fake::Model::kLegacy);
      SwvkUnboundResources          dummies(Device.ptr());

      dakt::atomic<bool>            start = {false};
      dakt::array<Result, kThreads> results;
      dakt::array<Thread, kThreads> threads;

      for (usize j = 0U; j < kThreads; j++) {
        threads[j] = Thread([&start, &dummies, &result = results[j]]() -> void {
          while (!start.load()) {
            this_thread::yield();
          }

          result.buffer  = dummies.bufferInfo();
          result.sampler = dummies.samplerInfo();
          result.zero    = isZero(result.buffer);
        });
      }

      start.store(true);

      for (Thread& thread : threads) {
        thread.join();
      }

      checker.check(dakt::ranges::all_of(results,
                                         [&results](const Result& result) -> bool {
                                           return result.zero
                                                  && result.buffer.mapPtr
                                                  == results[0U].buffer.mapPtr
                                                  && result.sampler.samplerObject
                                                  == results[0U].sampler.samplerObject;
                                         }),
                    "all threads get the same resources");
    }

    checker.check(fake::isClean(), "nothing is left behind");
  }
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkLazy(checker);
  checkSampler(checker);
  checkBuffer(checker);
  checkFailure(checker);
  checkThreads(checker);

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
