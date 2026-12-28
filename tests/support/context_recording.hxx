/// @file context_recording.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A context that records for a test, and the buffers and values that such tests use
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_SUPPORT_CONTEXT_RECORDING_HXX
#define SWVK_TESTS_SUPPORT_CONTEXT_RECORDING_HXX

#include <core/config>

#include <algorithm>
#include <cstring>
#include <exception>
#include <ranges>
#include <span>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::context {

using Bytes                                    = dakt::vector<uint8t>;

inline constexpr VkMemoryPropertyFlags kVidmem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
inline constexpr VkMemoryPropertyFlags kSysmem = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                 | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                 | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

/// @brief Steps through values without any visible pattern
class Sequence {

  public:
    /// @returns A number below @p count
    [[nodiscard]] auto next(uint32t count) noexcept -> uint32t {
      constexpr uint64t kStep    = 0x9E3779B97F4A7C15ULL;
      constexpr uint64t kFactor  = 0xBF58476D1CE4E5B9ULL;

      m_value                   += kStep;
      return static_cast<uint32t>(((m_value ^ (m_value >> bit::kBitsPerDword)) * kFactor)
                                  >> bit::kBitsPerDword)
             % count;
    }

    /// @returns Whether something happens that does so once in @p count times
    [[nodiscard]] auto once(uint32t count) noexcept -> bool { return next(count) == 0U; }

    /// @returns Bytes that are never 0 and, as a depth value, always between 0 and 1
    [[nodiscard]] auto bytes(usize count) -> Bytes {
      constexpr uint32t kRange = 59U;

      Bytes             result(count);
      dakt::ranges::generate(result,
                             [this] -> uint8t { return static_cast<uint8t>(1U + next(kRange)); });
      return result;
    }

  private:
    uint64t m_value = 0U;
};

/// @brief A context that is recording
class Recording {

  public:
    explicit Recording(const Rc<SwvkDevice>& device)
        : m_device(device)
        , m_context(makeRc<SwvkContext>(device)) {
      m_context->beginRecording(m_device->createCommandList());
    }

    ~Recording() {
      try {
        // Also after an exception, when only the state of the list matters
        finish();
      } catch (...) {
        dakt::terminate();
      }
    }

    Recording(const Recording&)                                  = delete;
    Recording(Recording&&)                                       = delete;
    auto               operator=(const Recording&) -> Recording& = delete;
    auto               operator=(Recording&&) -> Recording&      = delete;

    [[nodiscard]] auto operator->() const noexcept -> SwvkContext* { return m_context.ptr(); }

    [[nodiscard]] auto operator*() const noexcept -> SwvkContext& { return *m_context; }

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return *m_device; }

    /// @brief Submits what was recorded and waits for it
    void finish() {
      m_context->flushCommandList(nullptr, 0U);
      m_device->waitForIdle();
    }

  private:
    Rc<SwvkDevice>  m_device;
    Rc<SwvkContext> m_context;
};

/// @returns A buffer that is copied to and from. In system memory, the host reads it.
[[nodiscard]] inline auto createBuffer(SwvkDevice&           device,
                                       VkDeviceSize          size,
                                       VkMemoryPropertyFlags memory,
                                       VkBufferUsageFlags    usage = 0U) -> Rc<SwvkBuffer> {
  SwvkBufferCreateInfo info;
  info.size   = size;
  info.usage  = usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;

  if ((memory & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0U) {
    info.stages |= VK_PIPELINE_STAGE_HOST_BIT;
    info.access |= VK_ACCESS_HOST_READ_BIT;
  }

  info.debugName = "Test buffer";
  return device.createBuffer(info, memory);
}

/// @returns A buffer in system memory with the given contents, which the GPU only reads
template <dakt::ranges::contiguous_range R>
[[nodiscard]] auto createStaging(SwvkDevice& device, const R& data, VkBufferUsageFlags usage = 0U)
  -> Rc<SwvkBuffer> {
  const auto           Data = dakt::as_bytes(dakt::span(data));

  SwvkBufferCreateInfo info;
  info.size             = Data.size();
  info.usage            = usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  info.stages           = VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access           = VK_ACCESS_TRANSFER_READ_BIT;

  Rc<SwvkBuffer> buffer = device.createBuffer(info, kSysmem);
  dakt::memcpy(buffer->mapPtr(0U), Data.data(), Data.size());
  return buffer;
}

[[nodiscard]] inline auto readBytes(const SwvkBuffer& buffer) -> Bytes {
  Bytes result(buffer.info().size);
  dakt::memcpy(result.data(), buffer.mapPtr(0U), result.size());
  return result;
}

} // namespace test::context

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_CONTEXT_RECORDING_HXX
