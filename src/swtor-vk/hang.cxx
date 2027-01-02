/// @file hang.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checkpoints that tell which commands the GPU was working on when it hung
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <bit>
#include <cstddef>
#include <cstring>
#include <iomanip>
#include <ios>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/hang.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <util/env.hxx>
#include <util/file.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Size of the marker buffer, enough for 32 queues
constexpr VkDeviceSize kMarkerBufferSize = 256U;

/// Width of checkpoint numbers in the log
constexpr int kIndexWidth                = 6;

/// @returns The marker that stands for a checkpoint. Not a valid pointer.
[[nodiscard]] auto toMarker(int32t checkpoint) noexcept -> const void* {
  return dakt::bit_cast<const void*>(static_cast<uintptrt>(checkpoint));
}

/// @returns The checkpoint that a marker stands for
[[nodiscard]] auto fromMarker(const void* marker) noexcept -> int32t {
  return static_cast<int32t>(dakt::bit_cast<uintptrt>(marker));
}

} // namespace

SwvkCheckpointBuffer::SwvkCheckpointBuffer(SwvkDevice* device)
    : m_device(device) {
  if (m_device->debugFlags().test(SwvkDebugFlag::kHang)) {
    m_checkpoints.resize(kNumCheckpoints);
  }
}

SwvkCheckpointBuffer::~SwvkCheckpointBuffer() = default;

auto SwvkCheckpointBuffer::addCheckpoint(const SwvkDeviceQueue& queue,
                                         VkCommandBuffer        cmd,
                                         int32t                 prev,
                                         dakt::string_view      text) -> int32t {
  const dakt::scoped_lock Lock(m_mutex);

  const int32t            Index = getNextCheckpoint();

  // Assume that entry is default-initialized
  SwvkCheckpoint& entry         = entryAt(Index);

  if (prev >= 0) {
    entryAt(prev).next = Index;
    entry.prev         = prev;
  }

  str::strlcpy(entry.info, text);

  const auto& Vk = m_device->vkd();

  if (m_device->features().nvDeviceDiagnosticCheckpoints != VK_FALSE) {
    // Need to record the 'end' marker for the previous command.
    Vk->vkCmdSetCheckpointNV(cmd, toMarker(prev));
  } else if (m_device->features().amdBufferMarker != VK_FALSE) {
    // Record both the 'end' marker for the previous command as well as the 'start' marker for the
    // new one on the AMD path.
    const auto PrevMarkers = getMarkerBuffer(queue, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    const auto NextMarkers = getMarkerBuffer(queue, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);

    if (prev >= 0) {
      Vk->vkCmdWriteBufferMarkerAMD(cmd,
                                    VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                    PrevMarkers.buffer,
                                    PrevMarkers.offset,
                                    static_cast<uint32t>(prev));
    }

    Vk->vkCmdWriteBufferMarkerAMD(cmd,
                                  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                  NextMarkers.buffer,
                                  NextMarkers.offset,
                                  static_cast<uint32t>(Index));
  }

  return Index;
}

void SwvkCheckpointBuffer::endCommandBuffer(const SwvkDeviceQueue& queue,
                                            VkCommandBuffer        cmd,
                                            int32t                 prev) {
  const dakt::scoped_lock Lock(m_mutex);

  if (prev < 0) {
    return;
  }

  const auto& Vk = m_device->vkd();

  if (m_device->features().nvDeviceDiagnosticCheckpoints != VK_FALSE) {
    // Need to add unique queues, even if we don't have a reason to use the result here.
    getQueueIndex(queue);

    Vk->vkCmdSetCheckpointNV(cmd, toMarker(prev));
  } else if (m_device->features().amdBufferMarker != VK_FALSE) {
    // Record last end marker into command buffer
    const auto PrevMarkers = getMarkerBuffer(queue, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);

    Vk->vkCmdWriteBufferMarkerAMD(cmd,
                                  VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                  PrevMarkers.buffer,
                                  PrevMarkers.offset,
                                  static_cast<uint32t>(prev));
  }
}

void SwvkCheckpointBuffer::printHangInfo() {
  const dakt::scoped_lock Lock(m_mutex);

  if (dakt::exchange(m_hung, true)) {
    return;
  }

  Logger::error("SWVK: Hang detected:");

  if (m_device->features().khrDeviceFault.deviceFault != VK_FALSE) {
    logDeviceFaults();
  }

  if (m_device->features().nvDeviceDiagnosticCheckpoints != VK_FALSE) {
    for (const SwvkDeviceQueue& queue : m_marker_queues) {
      logQueueCheckpoints(queue);
    }
  } else if (m_device->features().amdBufferMarker != VK_FALSE) {
    // Every queue in the list has a marker already, so this does not add to the list
    for (const SwvkDeviceQueue& queue : m_marker_queues) {
      const int32t HangTop    = readMarker(queue, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
      const int32t HangBottom = readMarker(queue, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);

      if (HangTop != HangBottom) {
        logHangCommands(queue, HangTop, HangBottom);
      }
    }
  } else if (!m_checkpoints.empty()) {
    Logger::error("Cannot determine hang location.");
  }

  if (m_device->features().khrDeviceFault.deviceFaultVendorBinary != VK_FALSE) {
    dumpDeviceFaultInfo();
  }
}

auto SwvkCheckpointBuffer::entryAt(int32t index) -> SwvkCheckpoint& {
  return m_checkpoints.at(static_cast<usize>(index));
}

auto SwvkCheckpointBuffer::entryAt(int32t index) const -> const SwvkCheckpoint& {
  return m_checkpoints.at(static_cast<usize>(index));
}

auto SwvkCheckpointBuffer::getNextCheckpoint() -> int32t {
  const int32t Index  = m_next;

  // Wrap checkpoint indices around. This is a linked list, a higher index does not necessarily
  // imply later execution.
  m_next             += 1;

  if (dakt::cmp_equal(m_next, kNumCheckpoints)) {
    m_next = 0;
  }

  // Remove any existing links to other commands
  SwvkCheckpoint& entry = entryAt(Index);

  if (entry.prev >= 0) {
    entryAt(entry.prev).next = -1;
  }

  if (entry.next >= 0) {
    entryAt(entry.next).prev = -1;
  }

  entry = SwvkCheckpoint();
  return Index;
}

auto SwvkCheckpointBuffer::getQueueIndex(const SwvkDeviceQueue& queue) -> usize {
  for (usize i = 0U; i < m_marker_queues.size(); i++) {
    if (m_marker_queues[i].queueHandle == queue.queueHandle) {
      return i;
    }
  }

  m_marker_queues.push_back(queue);
  return m_marker_queues.size() - 1U;
}

auto SwvkCheckpointBuffer::getMarkerBuffer(const SwvkDeviceQueue&  queue,
                                           VkPipelineStageFlagBits stage)
  -> SwvkResourceBufferInfo {
  if (m_marker_buffer == nullptr) {
    m_marker_buffer = createMarkerBuffer();
  }

  const VkDeviceSize Offset =
    (sizeof(Marker) * getQueueIndex(queue))
    + (stage == VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT ? offsetof(Marker, bottom)
                                                     : offsetof(Marker, top));

  return m_marker_buffer->getSliceInfo(Offset, sizeof(uint32t));
}

auto SwvkCheckpointBuffer::createMarkerBuffer() -> Rc<SwvkBuffer> {
  constexpr int              kNoMarker = -1;

  const SwvkBufferCreateInfo Info      = {
   .size      = kMarkerBufferSize,
   .usage     = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
   .stages    = VK_PIPELINE_STAGE_TRANSFER_BIT,
   .access    = VK_ACCESS_TRANSFER_WRITE_BIT,
   .debugName = "Hang markers",
  };

  auto buffer = m_device->createBuffer(Info,
                                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                         | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                         | VK_MEMORY_PROPERTY_HOST_CACHED_BIT
                                         | VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD
                                         | VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD);

  dakt::memset(buffer->mapPtr(0U), kNoMarker, Info.size);
  return buffer;
}

auto SwvkCheckpointBuffer::readMarker(const SwvkDeviceQueue& queue, VkPipelineStageFlagBits stage)
  -> int32t {
  const auto* pMarker = static_cast<const int32t*>(getMarkerBuffer(queue, stage).mapPtr);

  // The buffer is always mapped, but static analysis cannot know that
  return pMarker != nullptr ? *pMarker : -1;
}

void SwvkCheckpointBuffer::logQueueCheckpoints(const SwvkDeviceQueue& queue) {
  const auto& Vk              = m_device->vkd();

  uint32t     checkpointCount = 0U;
  Vk->vkGetQueueCheckpointDataNV(queue.queueHandle, &checkpointCount, nullptr);

  dakt::vector<VkCheckpointDataNV> checkpointData(
    checkpointCount, vk::makeStruct<VkCheckpointDataNV>(VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV));
  Vk->vkGetQueueCheckpointDataNV(queue.queueHandle, &checkpointCount, checkpointData.data());

  int32t hangTop    = -1;
  int32t hangBottom = -1;

  for (const VkCheckpointDataNV& checkpoint : checkpointData) {
    if (checkpoint.stage == VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT) {
      hangTop = fromMarker(checkpoint.pCheckpointMarker);
    }

    if (checkpoint.stage == VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT) {
      hangBottom = fromMarker(checkpoint.pCheckpointMarker);
    }
  }

  if (hangTop != hangBottom) {
    logHangCommands(queue, hangTop, hangBottom);
  }
}

void SwvkCheckpointBuffer::logHangCommands(const SwvkDeviceQueue& queue,
                                           int32t                 lastBegun,
                                           int32t                 lastComplete) {
  Logger::error(str::format("Queue family ", queue.queueFamily, ", index ", queue.queueIndex));

  const CommandRange ListComplete = getCommandList(lastComplete);
  const CommandRange ListBegun    = getCommandList(lastBegun);

  Logger::error(str::format("Last command completed: ", lastComplete));
  Logger::error(str::format("Last command started:   ", lastBegun));

  if (ListComplete.first == ListBegun.first) {
    logHangCommandSequence(ListComplete, lastBegun, lastComplete);
  } else {
    logHangCommandSequence(ListComplete, -1, lastComplete);
    Logger::error("...");
    logHangCommandSequence(ListBegun, lastBegun, -1);
  }
}

void SwvkCheckpointBuffer::logHangCommandSequence(const CommandRange& list,
                                                  int32t              lastBegun,
                                                  int32t              lastComplete) {
  int32t index = list.first;

  while (index >= 0) {
    const SwvkCheckpoint& Entry = entryAt(index);
    Logger::error(str::format(dakt::setw(kIndexWidth), index, ": ", vk::fixedString(Entry.info)));

    if (index == lastComplete) {
      Logger::error("!!! Potential hang region BEGIN !!!");
    }

    if (index == lastBegun) {
      Logger::error("!!! Potential hang region END !!!");
    }

    if (index == list.last) {
      break;
    }

    index = Entry.next;
  }
}

void SwvkCheckpointBuffer::logDeviceFaults() {
  const auto& Vk         = m_device->vkd();

  uint32t     faultCount = 0U;
  VkResult    status     = Vk->vkGetDeviceFaultReportsKHR(Vk->device(), 0U, &faultCount, nullptr);

  if (status < 0) {
    Logger::error(str::format("Failed to get device faults: ", status));
    return;
  }

  if (faultCount == 0U) {
    Logger::error("The driver reports no fault.");
    return;
  }

  dakt::vector<VkDeviceFaultInfoKHR> faults(
    faultCount, vk::makeStruct<VkDeviceFaultInfoKHR>(VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_KHR));
  status = Vk->vkGetDeviceFaultReportsKHR(Vk->device(), 0U, &faultCount, faults.data());

  if (status < 0) {
    Logger::error(str::format("Failed to get device faults: ", status));
    return;
  }

  dakt::optional<uint64t> groupId;

  for (const VkDeviceFaultInfoKHR& fault : faults) {
    if (groupId != fault.groupId) {
      groupId = fault.groupId;

      Logger::error(str::format("Device fault ", fault.groupId, ":"));
    }

    Logger::error(dakt::string(vk::fixedString(fault.description)));

    if ((fault.flags & VK_DEVICE_FAULT_FLAG_MEMORY_ADDRESS_KHR) != 0U) {
      Logger::error(
        str::format("- Memory address: ", faultAddressToString(fault.faultAddressInfo)));
      Logger::error("  "
                    + m_device->memoryAllocator().describeAddress(
                      fault.faultAddressInfo.reportedAddress));
    }

    if ((fault.flags & VK_DEVICE_FAULT_FLAG_INSTRUCTION_ADDRESS_KHR) != 0U) {
      Logger::error(
        str::format("- Instruction address: ", faultAddressToString(fault.instructionAddressInfo)));
    }

    if ((fault.flags & VK_DEVICE_FAULT_FLAG_VENDOR_KHR) != 0U) {
      Logger::error(str::format("- Error code: 0x",
                                dakt::hex,
                                fault.vendorInfo.vendorFaultCode,
                                " (0x",
                                fault.vendorInfo.vendorFaultData,
                                ")"));
      Logger::error(str::format("- Error info: ", vk::fixedString(fault.vendorInfo.description)));
    }
  }
}

void SwvkCheckpointBuffer::dumpDeviceFaultInfo() {
  const auto& Vk = m_device->vkd();

  auto        debugInfo =
    vk::makeStruct<VkDeviceFaultDebugInfoKHR>(VK_STRUCTURE_TYPE_DEVICE_FAULT_DEBUG_INFO_KHR);
  VkResult status = Vk->vkGetDeviceFaultDebugInfoKHR(Vk->device(), &debugInfo);

  if (status != VK_SUCCESS) {
    Logger::error(str::format("Failed to get device fault debug info: ", status));
    return;
  }

  if (debugInfo.vendorBinarySize == 0U) {
    Logger::error("No vendor binary present.");
    return;
  }

  dakt::vector<dakt::byte> debugData(debugInfo.vendorBinarySize);
  debugInfo.pVendorBinaryData = debugData.data();
  status                      = Vk->vkGetDeviceFaultDebugInfoKHR(Vk->device(), &debugInfo);

  if (status != VK_SUCCESS) {
    Logger::error(str::format("Failed to get device fault debug info: ", status));
    return;
  }

  dakt::string path = env::getEnvVar("SWVK_LOG_PATH");

  // Like the log, no file is written unless the user names a directory for it
  if (path.empty() || path == "none") {
    Logger::error("Device fault debug info is not written: SWVK_LOG_PATH is not set");
    return;
  }

  if (path.back() != '/') {
    path += '/';
  }

  path += env::getExeBaseName();
  path += "_device_fault.bin";

  // Upstream only passes the truncate flag, which does nothing without write access: the file
  // could never be opened.
  util::File file(path, util::FileFlag::kAllowWrite | util::FileFlag::kTruncate);

  if (!file) {
    Logger::error(str::format("Failed to open ", path));
    return;
  }

  file.append(debugData);
  Logger::error(str::format("Dumped device fault debug info to ", path));
}

auto SwvkCheckpointBuffer::getCommandList(int32t command) const -> CommandRange {
  if (command == -1) {
    return {};
  }

  CommandRange range = {.first = command, .last = command};

  while (entryAt(range.first).prev >= 0) {
    range.first = entryAt(range.first).prev;
  }

  while (entryAt(range.last).next >= 0) {
    range.last = entryAt(range.last).next;
  }

  return range;
}

auto SwvkCheckpointBuffer::faultAddressToString(const VkDeviceFaultAddressInfoKHR& address)
  -> dakt::string {
  // The precision is a power of two
  const VkDeviceAddress Mask   = address.addressPrecision - 1U;
  const VkDeviceAddress Lo     = address.reportedAddress & ~Mask;
  const VkDeviceAddress Hi     = address.reportedAddress | Mask;

  dakt::string          result = str::format("0x", dakt::hex, Lo);

  if (Lo != Hi) {
    result += str::format(" - 0x", dakt::hex, Hi);
  }

  result += str::format(" (type ", static_cast<int>(address.addressType), ")");
  return result;
}

DAKTLIB_END_NAMESPACE_SWVK
