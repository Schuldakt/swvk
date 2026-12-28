/// @file descriptor_worker.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Worker thread that writes descriptor sets to descriptor memory
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <exception>
#include <span>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_worker.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/stats.hxx>
#include <sync/signal.hxx>
#include <util/env.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

SwvkDescriptorCopyWorker::SwvkDescriptorCopyWorker(Rc<SwvkDevice> device)
    : m_device(dakt::move(device))
    , m_vkd(m_device->vkd())
    , m_append_fence(makeRc<sync::Fence>())
    , m_consume_fence(makeRc<sync::Fence>()) {
  if (m_device->canUseDescriptorHeap() || m_device->canUseDescriptorBuffer()) {
    m_thread = Thread([this] -> void { runWorker(); });
  }
}

SwvkDescriptorCopyWorker::~SwvkDescriptorCopyWorker() {
  if (!m_thread.joinable()) {
    return;
  }

  try {
    m_consume_fence->wait(m_append_fence->value());
    m_append_fence->signal(kStopValue);
    m_thread.join();
  } catch (...) {
    // The thread would go on using this object
    dakt::terminate();
  }
}

auto SwvkDescriptorCopyWorker::flushBlock() -> Block& {
  // No need to do anything if the block is empty
  if (m_blocks[m_block_index].rangeCount == 0U) {
    return m_blocks[m_block_index];
  }

  // Ensure the next block is actually usable
  const uint64t Append = m_append_fence->value() + 1U;
  m_append_fence->signal(Append);

  if (Append >= kBlockCount) {
    m_consume_fence->wait(Append - kBlockCount + 1U);
  }

  m_block_index = Append % kBlockCount;
  return m_blocks[m_block_index];
}

void SwvkDescriptorCopyWorker::processBlock(Block& block) const {
  // Local memory for uniform buffer descriptors in each set
  dakt::array<SwvkDescriptor, kMaxNumUniformBufferSlots> scratchDescriptors;

  dakt::span<const SwvkDescriptor*>                      descriptors(block.descriptors);
  dakt::span<const SwvkDescriptorCopyBuffer>             buffers(block.buffers);

  for (const SwvkDescriptorCopyRange& range : dakt::span(block.ranges).first(block.rangeCount)) {
    const auto Descriptors = descriptors.first(range.descriptorCount);
    const auto Buffers     = buffers.first(range.bufferCount);

    writeBufferDescriptors(dakt::span(scratchDescriptors).first(Buffers.size()), Buffers);

    for (usize i = 0U; i < Buffers.size(); i++) {
      Descriptors[Buffers[i].indexInSet] = &scratchDescriptors[i];
    }

    range.layout->update(range.descriptorMemory, Descriptors);

    descriptors = descriptors.subspan(range.descriptorCount);
    buffers     = buffers.subspan(range.bufferCount);
  }

  // Reset entire block to avoid stale descriptors if anything goes wrong; may improve
  // debuggability.
  block = Block();
}

void SwvkDescriptorCopyWorker::runWorker() {
  env::setThreadName("swvk-descriptor");

  uint64t consume = 0U;

  while (true) {
    m_append_fence->wait(consume + 1U);

    // Explicitly check current append counter value since that's how we stop the worker thread
    const uint64t Append = m_append_fence->value();

    if (Append == kStopValue) {
      return;
    }

    // Process all blocks that have been queued up
    const auto Start = HighResolutionClock::now();

    while (consume < Append) {
      processBlock(m_blocks[consume % kBlockCount]);

      consume += 1U;
      m_consume_fence->signal(consume);
    }

    // Update stat counters
    const auto Elapsed =
      dakt::chrono::duration_cast<dakt::chrono::microseconds>(HighResolutionClock::now() - Start);

    m_device->addStatCtr(SwvkStatCounter::kDescriptorCopyBusyTicks,
                         static_cast<uint64t>(Elapsed.count()));
  }
}

void SwvkDescriptorCopyWorker::writeBufferDescriptors(
  dakt::span<SwvkDescriptor>                 descriptors,
  dakt::span<const SwvkDescriptorCopyBuffer> buffers) const {
  if (m_device->canUseDescriptorHeap()) {
    writeHeapDescriptors(descriptors, buffers);
  } else {
    getBufferDescriptors(descriptors, buffers);
  }
}

void SwvkDescriptorCopyWorker::writeHeapDescriptors(
  dakt::span<SwvkDescriptor>                 descriptors,
  dakt::span<const SwvkDescriptorCopyBuffer> buffers) const {
  // Batch API calls to avoid overhead
  constexpr usize                                      kMaxWrites   = 32U;

  dakt::array<VkHostAddressRangeEXT, kMaxWrites>       hostRanges   = {};
  dakt::array<VkDeviceAddressRangeEXT, kMaxWrites>     bufferRanges = {};
  dakt::array<VkResourceDescriptorInfoEXT, kMaxWrites> writes       = {};

  while (!buffers.empty()) {
    const usize Count = dakt::min(buffers.size(), kMaxWrites);

    for (usize i = 0U; i < Count; i++) {
      const SwvkDescriptorCopyBuffer& buffer = buffers[i];

      hostRanges[i]                          = descriptors[i].getHostAddressRange();
      bufferRanges[i]                        = {.address = buffer.gpuAddress, .size = buffer.size};

      writes[i] =
        vk::makeStruct<VkResourceDescriptorInfoEXT>(VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT);
      writes[i].type = static_cast<VkDescriptorType>(buffer.descriptorType);

      // Without an address range, this writes a null descriptor
      if (buffer.size != 0U) {
        writes[i].data = dakt::bit_cast<VkResourceDescriptorDataEXT>(&bufferRanges[i]);
      }
    }

    m_vkd->vkWriteResourceDescriptorsEXT(
      m_vkd->device(), static_cast<uint32t>(Count), writes.data(), hostRanges.data());

    descriptors = descriptors.subspan(Count);
    buffers     = buffers.subspan(Count);
  }
}

void SwvkDescriptorCopyWorker::getBufferDescriptors(
  dakt::span<SwvkDescriptor>                 descriptors,
  dakt::span<const SwvkDescriptorCopyBuffer> buffers) const {
  const auto& properties = m_device->getDescriptorProperties();

  for (usize i = 0U; i < buffers.size(); i++) {
    const SwvkDescriptorCopyBuffer& buffer = buffers[i];

    auto                            bufferInfo =
      vk::makeStruct<VkDescriptorAddressInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT);
    bufferInfo.address = buffer.gpuAddress;
    bufferInfo.range   = buffer.size;

    auto descriptorInfo =
      vk::makeStruct<VkDescriptorGetInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
    descriptorInfo.type = static_cast<VkDescriptorType>(buffer.descriptorType);

    // Without an address range, this gets a null descriptor
    if (buffer.size != 0U) {
      descriptorInfo.data = dakt::bit_cast<VkDescriptorDataEXT>(&bufferInfo);
    }

    m_vkd->vkGetDescriptorEXT(m_vkd->device(),
                              &descriptorInfo,
                              properties.getDescriptorTypeInfo(descriptorInfo.type).size,
                              descriptors[i].descriptor.data());
  }
}

DAKTLIB_END_NAMESPACE_SWVK
