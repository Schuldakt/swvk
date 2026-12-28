/// @file fake_vulkan_hang.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checkpoints, buffer markers and device faults of the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_HANG_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_HANG_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <span>
#include <vector>

#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Usage: call @ref install once before the first device is created, in addition to the one of
/// @c fake_vulkan_memory.hxx. The command functions only record. @ref execute does what the GPU
/// would do for a recorded buffer marker; what @c vkGetQueueCheckpointDataNV reports is set in
/// @ref State::checkpoints.
namespace test::fake::hang {

/// @brief A recorded marker command
struct Command {
    VkCommandBuffer         cmd   = VK_NULL_HANDLE;
    VkPipelineStageFlagBits stage = VK_PIPELINE_STAGE_NONE;
    /// Null for @c vkCmdSetCheckpointNV
    VkBuffer     buffer           = VK_NULL_HANDLE;
    VkDeviceSize offset           = 0U;
    /// Value of a buffer marker
    uint32t value                 = 0U;
    /// Pointer of an Nvidia checkpoint, as a number
    uintptrt checkpoint           = 0U;
};

/// @brief A checkpoint that a queue reports
struct Checkpoint {
    VkQueue                 queue  = VK_NULL_HANDLE;
    VkPipelineStageFlagBits stage  = VK_PIPELINE_STAGE_NONE;
    int32t                  marker = -1;
};

struct State {
    dakt::vector<Command>              commands;
    dakt::vector<Checkpoint>           checkpoints;

    dakt::vector<VkDeviceFaultInfoKHR> faults;
    dakt::vector<dakt::byte>           vendorBinary;

    /// Results of the calls that ask for the size, and of those that ask for the data
    VkResult faultCountResult = VK_SUCCESS;
    VkResult faultDataResult  = VK_SUCCESS;
    VkResult debugSizeResult  = VK_SUCCESS;
    VkResult debugDataResult  = VK_SUCCESS;
};

/// @returns The one state of the test. Assign a new object to it to start over.
inline auto state() -> State& {
  static State instance;
  return instance;
}

namespace detail {

VKAPI_ATTR inline void VKAPI_CALL cmdSetCheckpoint(VkCommandBuffer cmd, const void* marker) {
  Command command;
  command.cmd        = cmd;
  command.checkpoint = dakt::bit_cast<uintptrt>(marker);
  state().commands.push_back(command);
}

VKAPI_ATTR inline void VKAPI_CALL cmdWriteBufferMarker(VkCommandBuffer         cmd,
                                                       VkPipelineStageFlagBits stage,
                                                       VkBuffer                buffer,
                                                       VkDeviceSize            offset,
                                                       uint32t                 value) {
  Command command;
  command.cmd    = cmd;
  command.stage  = stage;
  command.buffer = buffer;
  command.offset = offset;
  command.value  = value;
  state().commands.push_back(command);
}

VKAPI_ATTR inline void VKAPI_CALL getQueueCheckpointData(VkQueue             queue,
                                                         uint32t*            count,
                                                         VkCheckpointDataNV* out) {
  dakt::vector<Checkpoint> reported;
  dakt::ranges::copy_if(
    state().checkpoints,
    dakt::back_inserter(reported),
    [queue](const Checkpoint& checkpoint) -> bool { return checkpoint.queue == queue; });

  if (out != nullptr) {
    const dakt::span Target(out, dakt::min(usize{*count}, reported.size()));

    for (usize i = 0U; i < Target.size(); i++) {
      memory::detail::expect(Target[i].sType == VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV);
      Target[i].stage = reported[i].stage;
      Target[i].pCheckpointMarker =
        dakt::bit_cast<void*>(static_cast<uintptrt>(reported[i].marker));
    }
  }

  *count = static_cast<uint32t>(reported.size());
}

VKAPI_ATTR inline auto VKAPI_CALL getDeviceFaultReports(VkDevice /*device*/,
                                                        uint64t               timeout,
                                                        uint32t*              count,
                                                        VkDeviceFaultInfoKHR* out) -> VkResult {
  const State& fake = state();
  memory::detail::expect(timeout == 0U);

  if (out == nullptr) {
    *count = static_cast<uint32t>(fake.faults.size());
    return fake.faultCountResult;
  }

  const dakt::span Target(out, *count);
  memory::detail::expect(Target.size() == fake.faults.size());

  for (usize i = 0U; i < Target.size(); i++) {
    memory::detail::expect(Target[i].sType == VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_KHR);
    Target[i] = fake.faults[i];
  }

  return fake.faultDataResult;
}

VKAPI_ATTR inline auto VKAPI_CALL getDeviceFaultDebugInfo(VkDevice /*device*/,
                                                          VkDeviceFaultDebugInfoKHR* info)
  -> VkResult {
  const State& fake = state();
  memory::detail::expect(info->sType == VK_STRUCTURE_TYPE_DEVICE_FAULT_DEBUG_INFO_KHR);

  if (info->pVendorBinaryData == nullptr) {
    info->vendorBinarySize = static_cast<uint32t>(fake.vendorBinary.size());
    return fake.debugSizeResult;
  }

  memory::detail::expect(info->vendorBinarySize == fake.vendorBinary.size());
  dakt::memcpy(info->pVendorBinaryData, fake.vendorBinary.data(), fake.vendorBinary.size());
  return fake.debugDataResult;
}

} // namespace detail

/// @returns Where the GPU writes the marker of @p command, or @c nullptr if that is not mapped
///          memory inside the buffer
[[nodiscard]] inline auto markerAddress(const Command& command) -> void* {
  const auto& buffer = memory::fromHandle<memory::Buffer>(command.buffer);

  if (buffer.memory
      == nullptr
      || buffer.memory->mapPtr
      == nullptr
      || command.offset
      + sizeof(uint32t)
      > buffer.size) {
    return nullptr;
  }

  return dakt::next(static_cast<char*>(buffer.memory->mapPtr),
                    static_cast<ptrdifft>(buffer.offset + command.offset));
}

/// @brief Writes the marker of a recorded buffer marker command to its buffer
inline void execute(const Command& command) {
  void* pTarget = markerAddress(command);
  memory::detail::expect(pTarget != nullptr);

  if (pTarget != nullptr) {
    dakt::memcpy(pTarget, &command.value, sizeof(command.value));
  }
}

/// @brief Adds the device-level functions to the fake driver. Call once per test program.
inline void install() {
  using util::functionCast;

  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkCmdSetCheckpointNV", functionCast<PFN_vkVoidFunction>(&detail::cmdSetCheckpoint)},
    {"vkCmdWriteBufferMarkerAMD", functionCast<PFN_vkVoidFunction>(&detail::cmdWriteBufferMarker)},
    {"vkGetQueueCheckpointDataNV", functionCast<PFN_vkVoidFunction>(&detail::getQueueCheckpointData)},
    {"vkGetDeviceFaultReportsKHR", functionCast<PFN_vkVoidFunction>(&detail::getDeviceFaultReports)},
    {"vkGetDeviceFaultDebugInfoKHR", functionCast<PFN_vkVoidFunction>(&detail::getDeviceFaultDebugInfo)},
  }));
  // clang-format on
}

} // namespace test::fake::hang

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_HANG_HXX
