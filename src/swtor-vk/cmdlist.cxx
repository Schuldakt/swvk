/// @file cmdlist.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Command buffers that rendering commands are recorded into, and their submission
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <exception>
#include <ios>
#include <span>
#include <string_view>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/hang.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/stats.hxx>
#include <util/error.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Number of descriptors in a set that are written without a heap allocation
constexpr usize kEmbeddedDescriptors  = 8U;

/// Command buffers that can bind descriptors when descriptor heaps are used
constexpr dakt::array kHeapCmdBuffers = {
 SwvkCmdBuffer::kExecBuffer,
 SwvkCmdBuffer::kInitBuffer,
 SwvkCmdBuffer::kInitBarriers,
};

/// Command buffers that can bind descriptors when descriptor buffers are used
constexpr dakt::array kDescriptorBufferCmdBuffers = {
 SwvkCmdBuffer::kExecBuffer,
 SwvkCmdBuffer::kInitBuffer,
};

/// @brief What waits for a semaphore: all commands, with all of their accesses
///
/// Commands wait for the same time with TOP_OF_PIPE, which upstream has here, but without any access.
/// The semaphore makes everything that was written before it visible this way, so the first command
/// of a submission needs no barrier for what another queue has written in the same layout. It also
/// keeps the validation layer from false reports, see tests/real/sync_layer_real_test.cxx.
constexpr VkPipelineStageFlags2 kWaitStages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

[[nodiscard]] constexpr auto indexOf(SwvkCmdBuffer cmdBuffer) noexcept -> usize {
  return static_cast<usize>(cmdBuffer);
}

/// @returns The queue that a command buffer is submitted to
[[nodiscard]] auto getQueueForCommandBuffer(const SwvkDevice* device,
                                            SwvkCmdBuffer     cmdBuffer) noexcept
  -> const SwvkDeviceQueue& {
  return cmdBuffer < SwvkCmdBuffer::kSdmaBuffer ? device->queues().graphics
                                                : device->queues().transfer;
}

/// @returns The label around a whole command buffer in capture tools
[[nodiscard]] constexpr auto getLabel(SwvkCmdBuffer type) noexcept -> VkDebugUtilsLabelEXT {
  constexpr uint32t kExecColor         = 0xDCC0A2U;
  constexpr uint32t kInitColor         = 0xC0DCA2U;
  constexpr uint32t kInitBarriersColor = 0xD0E6B8U;
  constexpr uint32t kSdmaColor         = 0xC0A2DCU;
  constexpr uint32t kSdmaBarriersColor = 0xD0B8E6U;

  switch (type) {
    case SwvkCmdBuffer::kInitBuffer  : return vk::makeLabel(kInitColor, "Init commands");
    case SwvkCmdBuffer::kInitBarriers: return vk::makeLabel(kInitBarriersColor, "Init barriers");
    case SwvkCmdBuffer::kSdmaBuffer  : return vk::makeLabel(kSdmaColor, "Upload commands");
    case SwvkCmdBuffer::kSdmaBarriers: return vk::makeLabel(kSdmaBarriersColor, "Upload barriers");
    default                          : return vk::makeLabel(kExecColor, "Graphics commands");
  }
}

[[nodiscard]] auto
makeSemaphoreInfo(VkSemaphore semaphore, uint64t value, VkPipelineStageFlags2 stageMask) noexcept
  -> VkSemaphoreSubmitInfo {
  auto result      = vk::makeStruct<VkSemaphoreSubmitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
  result.semaphore = semaphore;
  result.value     = value;
  result.stageMask = stageMask;
  return result;
}

[[nodiscard]] auto getHeapBindInfo(const SwvkDescriptorHeapBindingInfo& heapInfo) noexcept
  -> VkBindHeapInfoEXT {
  auto result = vk::makeStruct<VkBindHeapInfoEXT>(VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT);
  result.heapRange.address = heapInfo.gpuAddress;
  result.heapRange.size    = heapInfo.bufferSize;
  result.reservedRangeSize = heapInfo.reservedSize;
  return result;
}

[[nodiscard]] auto makePushDataInfo(uint32t offset, dakt::span<const dakt::byte> data) noexcept
  -> VkPushDataInfoEXT {
  auto result         = vk::makeStruct<VkPushDataInfoEXT>(VK_STRUCTURE_TYPE_PUSH_DATA_INFO_EXT);
  result.offset       = offset;
  result.data.address = data.data();
  result.data.size    = data.size();
  return result;
}

/// @returns Whether a descriptor is written from a buffer range instead of taken from a view
/// @param type Descriptor type
[[nodiscard]] constexpr auto isBufferDescriptor(VkDescriptorType type) noexcept -> bool {
  return type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
}

/// @returns Whether a descriptor of this type comes from a buffer view or an image view
[[nodiscard]] constexpr auto isViewDescriptor(VkDescriptorType type) noexcept -> bool {
  switch (type) {
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT    : return true;
    default                                     : return false;
  }
}

void logUnhandledType(VkDescriptorType type) {
  Logger::error(str::format("Unhandled descriptor type ", type));
}

/// @returns What a descriptor update template reads for a descriptor
[[nodiscard]] auto getLegacyDescriptor(const SwvkDescriptorWrite& write) -> SwvkLegacyDescriptor {
  if (isBufferDescriptor(write.descriptorType)) {
    if (write.descriptor != nullptr) {
      return write.descriptor->legacy;
    }

    return SwvkLegacyDescriptor(VkDescriptorBufferInfo{
     .buffer = write.buffer.buffer,
     .offset = write.buffer.offset,
     .range  = write.buffer.buffer != VK_NULL_HANDLE ? write.buffer.size : VK_WHOLE_SIZE,
    });
  }

  if (!isViewDescriptor(write.descriptorType)) {
    logUnhandledType(write.descriptorType);
    return {};
  }

  return write.descriptor != nullptr ? write.descriptor->legacy : SwvkLegacyDescriptor();
}

/// @returns The mapped memory of a descriptor allocation
[[nodiscard]] auto mappedBytes(const SwvkResourceBufferInfo& storage) noexcept
  -> dakt::span<dakt::byte> {
  return {static_cast<dakt::byte*>(storage.mapPtr), static_cast<usize>(storage.size)};
}

} // namespace

void SwvkCommandSubmission::waitSemaphore(VkSemaphore           semaphore,
                                          uint64t               value,
                                          VkPipelineStageFlags2 stageMask) {
  m_semaphore_waits.push_back(makeSemaphoreInfo(semaphore, value, stageMask));
}

void SwvkCommandSubmission::signalSemaphore(VkSemaphore           semaphore,
                                            uint64t               value,
                                            VkPipelineStageFlags2 stageMask) {
  m_semaphore_signals.push_back(makeSemaphoreInfo(semaphore, value, stageMask));
}

void SwvkCommandSubmission::executeCommandBuffer(VkCommandBuffer commandBuffer) {
  auto info =
    vk::makeStruct<VkCommandBufferSubmitInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
  info.commandBuffer = commandBuffer;

  m_command_buffers.push_back(info);
}

auto SwvkCommandSubmission::submit(const SwvkDevice* device, VkQueue queue) -> VkResult {
  if (isEmpty()) {
    return VK_SUCCESS;
  }

  auto info = vk::makeStruct<VkSubmitInfo2>(VK_STRUCTURE_TYPE_SUBMIT_INFO_2);

  if (!m_semaphore_waits.empty()) {
    info.waitSemaphoreInfoCount = static_cast<uint32t>(m_semaphore_waits.size());
    info.pWaitSemaphoreInfos    = m_semaphore_waits.data();
  }

  if (!m_command_buffers.empty()) {
    info.commandBufferInfoCount = static_cast<uint32t>(m_command_buffers.size());
    info.pCommandBufferInfos    = m_command_buffers.data();
  }

  if (!m_semaphore_signals.empty()) {
    info.signalSemaphoreInfoCount = static_cast<uint32t>(m_semaphore_signals.size());
    info.pSignalSemaphoreInfos    = m_semaphore_signals.data();
  }

  const VkResult Status = device->vkd()->vkQueueSubmit2(queue, 1U, &info, VK_NULL_HANDLE);

  reset();
  return Status;
}

void SwvkCommandSubmission::reset() noexcept {
  m_semaphore_waits.clear();
  m_semaphore_signals.clear();
  m_command_buffers.clear();
}

auto SwvkCommandSubmission::isEmpty() const noexcept -> bool {
  return m_semaphore_waits.empty() && m_semaphore_signals.empty() && m_command_buffers.empty();
}

SwvkCommandPool::SwvkCommandPool(SwvkDevice* device, uint32t queueFamily)
    : m_device(device) {
  const auto& vkd = m_device->vkd();

  auto info = vk::makeStruct<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
  info.queueFamilyIndex = queueFamily;

  const VkResult Status = vkd->vkCreateCommandPool(vkd->device(), &info, nullptr, &m_command_pool);

  if (Status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to create command pool: ", Status));
  }
}

SwvkCommandPool::~SwvkCommandPool() {
  const auto& vkd = m_device->vkd();
  vkd->vkDestroyCommandPool(vkd->device(), m_command_pool, nullptr);
}

auto SwvkCommandPool::nextBuffer(BufferList& list, VkCommandBufferLevel level) -> VkCommandBuffer {
  if (list.next == list.buffers.size()) {
    // Allocate a new command buffer and add it to the list
    const auto& vkd = m_device->vkd();

    auto        info =
      vk::makeStruct<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    info.commandPool         = m_command_pool;
    info.level               = level;
    info.commandBufferCount  = 1U;

    VkCommandBuffer Commands = VK_NULL_HANDLE;
    const VkResult  Status   = vkd->vkAllocateCommandBuffers(vkd->device(), &info, &Commands);

    if (Status != VK_SUCCESS) {
      throw SwvkError(str::format("Failed to allocate command buffer: ", Status));
    }

    list.buffers.push_back(Commands);
  }

  // All command buffers from here on are in reset state, so they can be begun safely
  return list.buffers[list.next++];
}

auto SwvkCommandPool::getCommandBuffer(SwvkCmdBuffer type) -> VkCommandBuffer {
  const VkCommandBuffer Commands = nextBuffer(m_primary, VK_COMMAND_BUFFER_LEVEL_PRIMARY);

  auto info = vk::makeStruct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
  info.flags            = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

  const VkResult Status = m_device->vkd()->vkBeginCommandBuffer(Commands, &info);

  if (Status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to begin command buffer: ", Status));
  }

  if (m_device->debugFlags().test(SwvkDebugFlag::kCapture)) {
    const VkDebugUtilsLabelEXT Label = getLabel(type);
    m_device->vki()->vkCmdBeginDebugUtilsLabelEXT(Commands, &Label);
  }

  return Commands;
}

auto SwvkCommandPool::getSecondaryCommandBuffer(
  const VkCommandBufferInheritanceInfo& inheritanceInfo) -> VkCommandBuffer {
  // Assume that the secondary command buffer contains only rendering commands
  const VkCommandBuffer Commands = nextBuffer(m_secondary, VK_COMMAND_BUFFER_LEVEL_SECONDARY);

  auto info = vk::makeStruct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
  info.flags =
    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
  info.pInheritanceInfo = &inheritanceInfo;

  const VkResult Status = m_device->vkd()->vkBeginCommandBuffer(Commands, &info);

  if (Status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to begin secondary command buffer: ", Status));
  }

  return Commands;
}

void SwvkCommandPool::reset() {
  if (m_primary.next == 0U && m_secondary.next == 0U) {
    return;
  }

  const auto&    vkd    = m_device->vkd();
  const VkResult Status = vkd->vkResetCommandPool(vkd->device(), m_command_pool, 0U);

  if (Status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to reset command pool: ", Status));
  }

  m_primary.next   = 0U;
  m_secondary.next = 0U;
}

SwvkCommandList::SwvkCommandList(SwvkDevice* device)
    : m_device(device)
    , m_vkd(device->vkd())
    , m_vki(device->vki())
    , m_checkpoints(device->getCheckpointBuffer()) {
  const uint32t GraphicsFamily = m_device->queues().graphics.queueFamily;
  const uint32t TransferFamily = m_device->queues().transfer.queueFamily;

  m_graphics_pool              = makeRc<SwvkCommandPool>(device, GraphicsFamily);
  m_transfer_pool              = TransferFamily != GraphicsFamily
                                   ? makeRc<SwvkCommandPool>(device, TransferFamily)
                                   : m_graphics_pool;

  resetCheckpoints();
}

SwvkCommandList::~SwvkCommandList() {
  try {
    reset();
  } catch (...) {
    dakt::terminate();
  }
}

auto SwvkCommandList::submit(const SwvkTimelineSemaphores& semaphores,
                             SwvkTimelineSemaphoreValues&  timelines) -> VkResult {
  // Wait for pending descriptor copies to finish
  m_descriptor_sync.synchronize();

  m_command_submission.reset();

  // Wait for per-command list semaphores on first submission
  if (!m_cmd_submissions.empty()) {
    for (const SwvkFenceValuePair& wait : m_wait_semaphores) {
      m_command_submission.waitSemaphore(
        wait.fence->handle(), wait.value, kWaitStages);
    }
  }

  for (usize i = 0U; i < m_cmd_submissions.size(); i++) {
    const SwvkCommandSubmissionInfo& info    = m_cmd_submissions[i];
    const bool                       bIsLast = i + 1U == m_cmd_submissions.size();

    VkResult                         status  = submitTransfer(info, semaphores, timelines);

    if (status != VK_SUCCESS) {
      return status;
    }

    // We promise to never do weird stuff to WSI images on the transfer queue, so blocking graphics
    // is sufficient
    if (i == 0U && m_wsi_semaphores.acquire != VK_NULL_HANDLE) {
      m_command_submission.waitSemaphore(
        m_wsi_semaphores.acquire, 0U, kWaitStages);
    }

    status = submitGraphics(info, semaphores, timelines, bIsLast);

    if (status != VK_SUCCESS) {
      return status;
    }

    // Finally, submit semaphore wait on the transfer queue. If this is not the final iteration,
    // fold the wait into the next one.
    if (info.syncSdma) {
      m_command_submission.waitSemaphore(
        semaphores.graphics, timelines.graphics, kWaitStages);

      if (bIsLast) {
        return m_command_submission.submit(m_device, m_device->queues().transfer.queueHandle);
      }
    }
  }

  return VK_SUCCESS;
}

void SwvkCommandList::executeCommandBuffers(const SwvkCommandSubmissionInfo& info,
                                            dakt::span<const SwvkCmdBuffer>  types) {
  for (const SwvkCmdBuffer Type : types) {
    if (const VkCommandBuffer Commands = info.cmdBuffers[indexOf(Type)];
        Commands != VK_NULL_HANDLE) {
      m_command_submission.executeCommandBuffer(Commands);
    }
  }
}

auto SwvkCommandList::submitTransfer(const SwvkCommandSubmissionInfo& info,
                                     const SwvkTimelineSemaphores&    semaphores,
                                     SwvkTimelineSemaphoreValues&     timelines) -> VkResult {
  constexpr dakt::array kTypes = {SwvkCmdBuffer::kSdmaBarriers, SwvkCmdBuffer::kSdmaBuffer};
  executeCommandBuffers(info, kTypes);

  // If we had either a transfer command or a semaphore wait, submit to the transfer queue so that
  // all subsequent commands get stalled as necessary.
  if (!m_device->hasDedicatedTransferQueue() || m_command_submission.isEmpty()) {
    return VK_SUCCESS;
  }

  timelines.transfer += 1U;
  m_command_submission.signalSemaphore(
    semaphores.transfer, timelines.transfer, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);

  const VkResult Status =
    m_command_submission.submit(m_device, m_device->queues().transfer.queueHandle);

  if (Status == VK_SUCCESS) {
    m_command_submission.waitSemaphore(
      semaphores.transfer, timelines.transfer, kWaitStages);
  }

  return Status;
}

auto SwvkCommandList::submitGraphics(const SwvkCommandSubmissionInfo& info,
                                     const SwvkTimelineSemaphores&    semaphores,
                                     SwvkTimelineSemaphoreValues&     timelines,
                                     bool                             isLast) -> VkResult {
  constexpr dakt::array kTypes = {SwvkCmdBuffer::kInitBarriers, SwvkCmdBuffer::kInitBuffer};
  const VkQueue         Queue  = m_device->queues().graphics.queueHandle;

  executeCommandBuffers(info, kTypes);

  // Only submit the main command buffer if it has actually been used
  if (info.execCommands) {
    m_command_submission.executeCommandBuffer(info.cmdBuffers[indexOf(SwvkCmdBuffer::kExecBuffer)]);
  }

  if (isLast) {
    // Signal per-command list semaphores on the final submission
    for (const SwvkFenceValuePair& signal : m_signal_semaphores) {
      m_command_submission.signalSemaphore(
        signal.fence->handle(), signal.value, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
    }

    // Signal WSI semaphore on the final submission
    if (m_wsi_semaphores.present != VK_NULL_HANDLE) {
      m_command_submission.signalSemaphore(
        m_wsi_semaphores.present, 0U, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
    }
  }

  timelines.graphics += 1U;
  m_command_submission.signalSemaphore(
    semaphores.graphics, timelines.graphics, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);

  // Finally, submit all graphics commands of the current submission
  const VkResult Status = m_command_submission.submit(m_device, Queue);

  if (Status
      != VK_SUCCESS
      || !isLast
      || (m_wsi_semaphores.present
          == VK_NULL_HANDLE
          && m_wsi_semaphores.acquire
          == VK_NULL_HANDLE)) {
    return Status;
  }

  // If there are WSI semaphores involved, do another submit only containing a timeline semaphore
  // signal so that we can be sure that they are safe to use afterwards.
  timelines.graphics += 1U;
  m_command_submission.signalSemaphore(
    semaphores.graphics, timelines.graphics, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);

  return m_command_submission.submit(m_device, Queue);
}

void SwvkCommandList::init() {
  // Make sure the main command buffer is initialized since we can reasonably expect that to always
  // get used. Saves some checks during command recording.
  m_cmd = SwvkCommandSubmissionInfo();
  addCommandBuffer(SwvkCmdBuffer::kExecBuffer);
}

void SwvkCommandList::finalize() {
  // Reset the descriptor range to not keep it alive for too long. Descriptor ranges are tracked
  // when bound.
  if (m_device->canUseDescriptorHeap() || m_device->canUseDescriptorBuffer()) {
    countDescriptorStats();

    m_descriptor_range = nullptr;
    m_descriptor_heap  = nullptr;
  } else if (m_descriptor_pool != nullptr) {
    m_descriptor_pool->updateStats(m_stat_counters);
  }

  // Commit current set of command buffers
  m_cmd_submissions.push_back(m_cmd);

  // For consistency, end all command buffers here, regardless of whether they have been used.
  for (usize i = 0U; i < kCmdBufferCount; i++) {
    const VkCommandBuffer Commands = m_cmd.cmdBuffers[i];

    if (Commands != VK_NULL_HANDLE) {
      if (m_checkpoints != nullptr) {
        m_checkpoints->endCommandBuffer(
          getQueueForCommandBuffer(m_device, static_cast<SwvkCmdBuffer>(i)),
          Commands,
          m_checkpoint_ids[i]);
      }

      endCommandBuffer(Commands);
    }
  }

  // Reset all command buffer handles
  m_cmd = SwvkCommandSubmissionInfo();

  // Increment queue submission count
  m_stat_counters.addCtr(SwvkStatCounter::kQueueSubmitCount, m_cmd_submissions.size());
}

void SwvkCommandList::next() {
  // An execution command buffer always exists, even if unused.
  const bool bHasCommands = m_cmd.execCommands
                            || dakt::ranges::any_of(dakt::span(m_cmd.cmdBuffers).subspan<1U>(),
                                                    [](VkCommandBuffer commands) -> bool {
                                                      return commands != VK_NULL_HANDLE;
                                                    });

  if (!bHasCommands) {
    return;
  }

  for (const VkCommandBuffer Commands : m_cmd.cmdBuffers) {
    if (Commands != VK_NULL_HANDLE) {
      endCommandBuffer(Commands);
    }
  }

  m_cmd_submissions.push_back(m_cmd);

  init();
}

void SwvkCommandList::reset() {
  resetCheckpoints();

  // We will re-apply heap bindings first thing in a new command list, so reset this flag here
  m_descriptor_heap_invalidated = false;

  // Free resources and other objects that are no longer in use
  m_object_tracker.clear();

  // Less important stuff
  m_signal_tracker.reset();
  m_stat_counters.reset();

  // Recycle descriptor pools
  if (m_descriptor_pool != nullptr) {
    m_descriptor_pool->notifyCompletion(m_tracking_id);
    m_descriptor_pool = nullptr;
  }

  // Release pipelines
  for (SwvkGraphicsPipeline* pPipeline : m_pipelines) {
    pPipeline->releasePipeline();
  }

  m_pipelines.clear();

  m_wait_semaphores.clear();
  m_signal_semaphores.clear();

  m_cmd_submissions.clear();

  m_wsi_semaphores = PresenterSync();

  // Reset actual command buffers and pools
  m_graphics_pool->reset();
  m_transfer_pool->reset();
}

void SwvkCommandList::bindResources(SwvkCmdBuffer                         cmdBuffer,
                                    const SwvkPipelineLayout*             layout,
                                    dakt::span<const SwvkDescriptorWrite> descriptors,
                                    dakt::span<const dakt::byte>          pushData) {
  if (m_device->canUseDescriptorHeap()) {
    bindResourcesDescriptorHeap(cmdBuffer, layout, descriptors, pushData);
  } else if (m_device->canUseDescriptorBuffer()) {
    bindResourcesDescriptorBuffer(cmdBuffer, layout, descriptors, pushData);
  } else {
    bindResourcesLegacy(cmdBuffer, layout, descriptors, pushData);
  }
}

void SwvkCommandList::bindResourcesLegacy(SwvkCmdBuffer                         cmdBuffer,
                                          const SwvkPipelineLayout*             layout,
                                          dakt::span<const SwvkDescriptorWrite> descriptors,
                                          dakt::span<const dakt::byte>          pushData) {
  constexpr usize                kEmbeddedInfos = 16U;

  const SwvkDescriptorSetLayout* pSetLayout     = layout->getDescriptorSetLayout(0U);

  // Update descriptor set as necessary
  if (!descriptors.empty() && pSetLayout != nullptr && !pSetLayout->isEmpty()) {
    const VkDescriptorSet Set = m_descriptor_pool->alloc(m_tracking_id, pSetLayout);

    SmallVector<SwvkLegacyDescriptor, kEmbeddedInfos> infos;

    for (const SwvkDescriptorWrite& write : descriptors) {
      infos.push_back(getLegacyDescriptor(write));
    }

    updateDescriptorSetWithTemplate(Set, pSetLayout->getSetUpdateTemplate(), infos.data());

    // Bind set as well as the global sampler heap, if requested
    SmallVector<VkDescriptorSet, 2U> sets;

    if (layout->usesSamplerHeap()) {
      sets.push_back(m_device->getSamplerDescriptorSet().set);
    }

    sets.push_back(Set);

    auto bindInfo =
      vk::makeStruct<VkBindDescriptorSetsInfo>(VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO);
    bindInfo.stageFlags         = layout->getShaderStageMask();
    bindInfo.layout             = layout->getPipelineLayout();
    bindInfo.firstSet           = 0U;
    bindInfo.descriptorSetCount = static_cast<uint32t>(sets.size());
    bindInfo.pDescriptorSets    = sets.data();

    cmdBindDescriptorSets(cmdBuffer, bindInfo);
  }

  bindPushConstants(cmdBuffer, layout, pushData);
}

void SwvkCommandList::bindResourcesDescriptorHeap(SwvkCmdBuffer                         cmdBuffer,
                                                  const SwvkPipelineLayout*             layout,
                                                  dakt::span<const SwvkDescriptorWrite> descriptors,
                                                  dakt::span<const dakt::byte>          pushData) {
  const SwvkDescriptorSetLayout* pSetLayout = layout->getDescriptorSetLayout(0U);

  // Whether heaps are valid is command list state, not context state, to facilitate interactions
  // with external rendering
  ensureDescriptorHeapBinding();

  // For built-in pipelines, the push data layout will have shader-defined constants first, then a
  // byte offset to the descriptor set, in contrast to regular pipelines.
  const SwvkPushDataBlock PushDataBlock = layout->getPushData();

  if (!pushData.empty() && !PushDataBlock.isEmpty()) {
    cmdPushData(cmdBuffer, makePushDataInfo(0U, pushData));
  }

  if (descriptors.empty() || pSetLayout == nullptr || pSetLayout->isEmpty()) {
    return;
  }

  // Assume that a descriptor heap is already active and that we're not recording into a secondary
  // command buffer.
  if (!canAllocateDescriptors(layout)) {
    createDescriptorRange();
  }

  // Need to pre-allocate arrays with a fixed size so pointers remain valid
  SmallVector<SwvkDescriptor, kEmbeddedDescriptors>              buffers(descriptors.size());
  SmallVector<VkDeviceAddressRangeEXT, kEmbeddedDescriptors>     bufferRanges(descriptors.size());

  SmallVector<VkHostAddressRangeEXT, kEmbeddedDescriptors>       hostRanges;
  SmallVector<VkResourceDescriptorInfoEXT, kEmbeddedDescriptors> writes;

  // Populate descriptor arrays with necessary information
  SmallVector<const SwvkDescriptor*, kEmbeddedDescriptors> sources;

  for (const SwvkDescriptorWrite& write : descriptors) {
    if (isBufferDescriptor(write.descriptorType)) {
      SwvkDescriptor&          descriptor = buffers[writes.size()];
      VkDeviceAddressRangeEXT& range      = bufferRanges[writes.size()];

      range = {.address = write.buffer.gpuAddress, .size = write.buffer.size};

      auto info =
        vk::makeStruct<VkResourceDescriptorInfoEXT>(VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT);
      info.type = write.descriptorType;
      info.data = {.pAddressRange = &range};

      hostRanges.push_back(descriptor.getHostAddressRange());
      writes.push_back(info);
      sources.push_back(&descriptor);
    } else if (isViewDescriptor(write.descriptorType)) {
      sources.push_back(viewDescriptor(write));
    } else {
      logUnhandledType(write.descriptorType);
    }
  }

  // Write out buffer descriptors
  if (!writes.empty()) {
    m_vkd->vkWriteResourceDescriptorsEXT(
      m_vkd->device(), static_cast<uint32t>(writes.size()), writes.data(), hostRanges.data());
  }

  // Allocate descriptor storage and update the set
  const SwvkResourceBufferInfo Storage = allocateDescriptors(pSetLayout);
  pSetLayout->update(mappedBytes(Storage), sources);

  // Bind the set by updating the appropriate push constant
  const auto SetOffset = static_cast<uint32t>(Storage.offset >> layout->getDescriptorOffsetShift());

  cmdPushData(
    cmdBuffer,
    makePushDataInfo(PushDataBlock.getSize(), dakt::as_bytes(dakt::span(&SetOffset, 1U))));
}

void SwvkCommandList::bindResourcesDescriptorBuffer(
  SwvkCmdBuffer                         cmdBuffer,
  const SwvkPipelineLayout*             layout,
  dakt::span<const SwvkDescriptorWrite> descriptors,
  dakt::span<const dakt::byte>          pushData) {
  const SwvkDescriptorSetLayout* pSetLayout = layout->getDescriptorSetLayout(0U);

  if (!descriptors.empty() && pSetLayout != nullptr && !pSetLayout->isEmpty()) {
    // Assume that a descriptor heap is already active and that we're not recording into a secondary
    // command buffer.
    if (!canAllocateDescriptors(layout)) {
      createDescriptorRange();
    }

    // Populate descriptor arrays with necessary information
    SmallVector<const SwvkDescriptor*, kEmbeddedDescriptors> sources;

    // Never grows, since the sources point into it
    SmallVector<SwvkDescriptor, kEmbeddedDescriptors> buffers;
    buffers.reserve(descriptors.size());

    for (const SwvkDescriptorWrite& write : descriptors) {
      if (isBufferDescriptor(write.descriptorType)) {
        SwvkDescriptor& descriptor = buffers.emplace_back();

        auto            bufferInfo =
          vk::makeStruct<VkDescriptorAddressInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT);
        bufferInfo.address = write.buffer.gpuAddress;
        bufferInfo.range   = write.buffer.size;

        auto info =
          vk::makeStruct<VkDescriptorGetInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
        info.type = write.descriptorType;

        if (write.buffer.size != 0U) {
          if (write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            info.data = {.pStorageBuffer = &bufferInfo};
          } else {
            info.data = {.pUniformBuffer = &bufferInfo};
          }
        }

        m_vkd->vkGetDescriptorEXT(
          m_vkd->device(),
          &info,
          m_device->getDescriptorProperties().getDescriptorTypeInfo(write.descriptorType).size,
          descriptor.descriptor.data());

        sources.push_back(&descriptor);
      } else if (isViewDescriptor(write.descriptorType)) {
        sources.push_back(viewDescriptor(write));
      } else {
        logUnhandledType(write.descriptorType);
      }
    }

    // Allocate descriptor storage and update the set
    const SwvkResourceBufferInfo Storage = allocateDescriptors(pSetLayout);
    pSetLayout->update(mappedBytes(Storage), sources);

    // Bind actual descriptors. Buffer 0 is the sampler heap, buffer 1 the resource heap.
    dakt::array<uint32t, 2U>      bufferIndices  = {};
    dakt::array<VkDeviceSize, 2U> bufferOffsets  = {};

    uint32t                       setCount       = layout->usesSamplerHeap() ? 1U : 0U;

    bufferIndices[setCount]                      = 1U;
    bufferOffsets[setCount]                      = Storage.offset;
    setCount                                    += 1U;

    auto bindInfo = vk::makeStruct<VkSetDescriptorBufferOffsetsInfoEXT>(
      VK_STRUCTURE_TYPE_SET_DESCRIPTOR_BUFFER_OFFSETS_INFO_EXT);
    bindInfo.stageFlags     = layout->getShaderStageMask();
    bindInfo.layout         = layout->getPipelineLayout();
    bindInfo.firstSet       = 0U;
    bindInfo.setCount       = setCount;
    bindInfo.pBufferIndices = bufferIndices.data();
    bindInfo.pOffsets       = bufferOffsets.data();

    cmdSetDescriptorBufferOffsetsEXT(cmdBuffer, bindInfo);
  }

  bindPushConstants(cmdBuffer, layout, pushData);
}

void SwvkCommandList::bindPushConstants(SwvkCmdBuffer                cmdBuffer,
                                        const SwvkPipelineLayout*    layout,
                                        dakt::span<const dakt::byte> pushData) {
  const SwvkPushDataBlock PushDataBlock = layout->getPushData();

  if (pushData.empty() || PushDataBlock.isEmpty()) {
    return;
  }

  // The block may be larger than the given data
  dakt::array<dakt::byte, kMaxTotalPushDataSize> dataCopy = {};
  dakt::memcpy(dataCopy.data(), pushData.data(), dakt::min(dataCopy.size(), pushData.size()));

  auto info       = vk::makeStruct<VkPushConstantsInfo>(VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO);
  info.layout     = layout->getPipelineLayout();
  info.stageFlags = PushDataBlock.getStageMask();
  info.offset     = PushDataBlock.getOffset();
  info.size       = PushDataBlock.getSize();
  info.pValues    = dataCopy.data();

  cmdPushConstants(cmdBuffer, info);
}

auto SwvkCommandList::viewDescriptor(const SwvkDescriptorWrite& write) const noexcept
  -> const SwvkDescriptor* {
  return write.descriptor != nullptr
           ? write.descriptor
           : m_device->getDescriptorProperties().getNullDescriptor(write.descriptorType);
}

auto SwvkCommandList::createDescriptorRange() -> bool {
  countDescriptorStats();

  const VkDeviceAddress OldBaseAddress =
    m_descriptor_range != nullptr ? m_descriptor_range->getHeapInfo().gpuAddress : 0U;

  m_descriptor_range                   = m_descriptor_heap->allocRange();
  const VkDeviceAddress NewBaseAddress = m_descriptor_range->getHeapInfo().gpuAddress;

  if (NewBaseAddress != OldBaseAddress) [[unlikely]] {
    if (m_exec_buffer != VK_NULL_HANDLE) {
      // Can't rebind heap on secondary
      m_descriptor_range = nullptr;
      return false;
    }

    if (m_device->canUseDescriptorHeap()) {
      rebindResourceHeap();
    } else if (m_device->canUseDescriptorBuffer()) {
      rebindDescriptorBuffers();
    }
  }

  m_descriptor_offset = m_descriptor_range->getAllocationOffset();

  track(m_descriptor_range);
  return true;
}

void SwvkCommandList::beginSecondaryCommandBuffer(VkCommandBufferInheritanceInfo inheritanceInfo) {
  auto heapInheritance = vk::makeStruct<VkCommandBufferInheritanceDescriptorHeapInfoEXT>(
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_DESCRIPTOR_HEAP_INFO_EXT);

  VkBindHeapInfoEXT samplerHeap  = {};
  VkBindHeapInfoEXT resourceHeap = {};

  if (m_device->canUseDescriptorHeap()) {
    samplerHeap                           = getHeapBindInfo(m_device->getSamplerDescriptorHeap());
    resourceHeap                          = getHeapBindInfo(m_descriptor_range->getHeapInfo());

    heapInheritance.pNext                 = dakt::exchange(inheritanceInfo.pNext, &heapInheritance);
    heapInheritance.pSamplerHeapBindInfo  = &samplerHeap;
    heapInheritance.pResourceHeapBindInfo = &resourceHeap;
  }

  const VkCommandBuffer Secondary = m_graphics_pool->getSecondaryCommandBuffer(inheritanceInfo);

  if (m_device->canUseDescriptorBuffer()) {
    bindDescriptorBuffers(Secondary);
  }

  m_exec_buffer = dakt::exchange(m_cmd.cmdBuffers[indexOf(SwvkCmdBuffer::kExecBuffer)], Secondary);
}

auto SwvkCommandList::endSecondaryCommandBuffer() -> VkCommandBuffer {
  const VkCommandBuffer Commands = getCmdBuffer();
  const VkResult        Status   = m_vkd->vkEndCommandBuffer(Commands);

  if (Status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to end secondary command buffer: ", Status));
  }

  m_cmd.cmdBuffers[indexOf(SwvkCmdBuffer::kExecBuffer)] =
    dakt::exchange(m_exec_buffer, VK_NULL_HANDLE);
  return Commands;
}

void SwvkCommandList::cmdExecuteCommands(dakt::span<const VkCommandBuffer> commandBuffers) {
  m_cmd.execCommands            = true;

  const VkCommandBuffer Primary = getCmdBuffer();
  m_vkd->vkCmdExecuteCommands(
    Primary, static_cast<uint32t>(commandBuffers.size()), commandBuffers.data());

  // Executing secondary command buffers leaves the bindings of the primary one undefined
  if (m_device->canUseDescriptorBuffer()) {
    bindDescriptorBuffers(Primary);
  }
}

void SwvkCommandList::setDescriptorHeap(Rc<SwvkResourceDescriptorHeap> heap) {
  // External rendering reapplies state, but we really want to avoid that for heap binding
  if (m_descriptor_heap == heap) {
    return;
  }

  m_descriptor_heap   = dakt::move(heap);
  m_descriptor_range  = m_descriptor_heap->getRange();
  m_descriptor_offset = m_descriptor_range->getAllocationOffset();

  if (m_device->canUseDescriptorHeap()) {
    rebindResourceHeap();
  } else if (m_device->canUseDescriptorBuffer()) {
    rebindDescriptorBuffers();
  }

  track(m_descriptor_range);
}

void SwvkCommandList::rebindSamplerHeap() {
  // Secondary command buffer must not be active when this gets called
  for (const SwvkCmdBuffer Type : kHeapCmdBuffers) {
    bindSamplerHeap(m_cmd.cmdBuffers[indexOf(Type)]);
  }
}

void SwvkCommandList::rebindResourceHeap() {
  // Secondary command buffer must not be active when this gets called
  for (const SwvkCmdBuffer Type : kHeapCmdBuffers) {
    bindResourceHeap(m_cmd.cmdBuffers[indexOf(Type)]);
  }
}

void SwvkCommandList::rebindDescriptorBuffers() {
  // Secondary command buffer must not be active when this gets called
  for (const SwvkCmdBuffer Type : kDescriptorBufferCmdBuffers) {
    bindDescriptorBuffers(m_cmd.cmdBuffers[indexOf(Type)]);
  }
}

void SwvkCommandList::restoreDescriptorBindings() {
  // Descriptor sets are bound by the context, which considers all of them dirty
  if (m_device->canUseDescriptorHeap()) {
    bindSamplerHeap(getCmdBuffer());
    bindResourceHeap(getCmdBuffer());
  } else if (m_device->canUseDescriptorBuffer()) {
    bindDescriptorBuffers(getCmdBuffer());
  }
}

void SwvkCommandList::bindSamplerHeap(VkCommandBuffer cmdBuffer) {
  if (cmdBuffer == VK_NULL_HANDLE) {
    return;
  }

  const VkBindHeapInfoEXT BindInfo = getHeapBindInfo(m_device->getSamplerDescriptorHeap());
  m_vkd->vkCmdBindSamplerHeapEXT(cmdBuffer, &BindInfo);
}

void SwvkCommandList::bindResourceHeap(VkCommandBuffer cmdBuffer) {
  if (cmdBuffer == VK_NULL_HANDLE || m_descriptor_range == nullptr) {
    return;
  }

  const VkBindHeapInfoEXT BindInfo = getHeapBindInfo(m_descriptor_range->getHeapInfo());
  m_vkd->vkCmdBindResourceHeapEXT(cmdBuffer, &BindInfo);
}

void SwvkCommandList::bindDescriptorBuffers(VkCommandBuffer cmdBuffer) {
  if (cmdBuffer == VK_NULL_HANDLE || m_descriptor_range == nullptr) {
    return;
  }

  auto samplerHeap = vk::makeStruct<VkDescriptorBufferBindingInfoEXT>(
    VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT);
  samplerHeap.address = m_device->getSamplerDescriptorHeap().gpuAddress;
  samplerHeap.usage   = VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT;

  auto resourceHeap   = vk::makeStruct<VkDescriptorBufferBindingInfoEXT>(
    VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT);
  resourceHeap.address    = m_descriptor_range->getHeapInfo().gpuAddress;
  resourceHeap.usage      = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;

  const dakt::array Heaps = {samplerHeap, resourceHeap};
  m_vkd->vkCmdBindDescriptorBuffersEXT(cmdBuffer, static_cast<uint32t>(Heaps.size()), Heaps.data());
}

void SwvkCommandList::endCommandBuffer(VkCommandBuffer cmdBuffer) {
  if (m_device->debugFlags().test(SwvkDebugFlag::kCapture)) {
    m_vki->vkCmdEndDebugUtilsLabelEXT(cmdBuffer);
  }

  const VkResult Status = m_vkd->vkEndCommandBuffer(cmdBuffer);

  if (Status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to end command buffer: ", Status));
  }
}

auto SwvkCommandList::addCommandBuffer(SwvkCmdBuffer type) -> VkCommandBuffer {
  const VkCommandBuffer Commands = type >= SwvkCmdBuffer::kSdmaBuffer
                                     ? m_transfer_pool->getCommandBuffer(type)
                                     : m_graphics_pool->getCommandBuffer(type);

  if (type <= SwvkCmdBuffer::kInitBarriers && m_device->canUseDescriptorHeap()) {
    bindSamplerHeap(Commands);
    bindResourceHeap(Commands);
  }

  if (type <= SwvkCmdBuffer::kInitBuffer && m_device->canUseDescriptorBuffer()) {
    bindDescriptorBuffers(Commands);
  }

  m_cmd.cmdBuffers[indexOf(type)] = Commands;
  return Commands;
}

void SwvkCommandList::countDescriptorStats() {
  if (m_descriptor_range != nullptr) {
    addStatCtr(SwvkStatCounter::kDescriptorHeapUsed,
               m_descriptor_range->getAllocationOffset() - m_descriptor_offset);
  }
}

void SwvkCommandList::resetCheckpoints() noexcept {
  m_checkpoint_ids.fill(-1);
}

void SwvkCommandList::addCheckpoint(SwvkCmdBuffer cmdBuffer, dakt::string_view text) {
  int32t& checkpoint = m_checkpoint_ids[indexOf(cmdBuffer)];

  checkpoint         = m_checkpoints->addCheckpoint(
    getQueueForCommandBuffer(m_device, cmdBuffer), getCmdBuffer(cmdBuffer), checkpoint, text);
}

void SwvkCommandList::debugDispatch(SwvkCmdBuffer     cmdBuffer,
                                    dakt::string_view text,
                                    VkExtent3D        groups) {
  addCheckpoint(
    cmdBuffer, str::format(text, " (", groups.width, ", ", groups.height, ", ", groups.depth, ")"));
}

void SwvkCommandList::debugDraw(SwvkCmdBuffer     cmdBuffer,
                                dakt::string_view text,
                                uint32t           first,
                                uint32t           second) {
  addCheckpoint(cmdBuffer, str::format(text, " (", first, ", ", second, ")"));
}

void SwvkCommandList::debugDrawMulti(SwvkCmdBuffer     cmdBuffer,
                                     dakt::string_view text,
                                     uint32t           count) {
  addCheckpoint(cmdBuffer, str::format(text, " (", count, ")"));
}

void SwvkCommandList::debugBarrier(SwvkCmdBuffer cmdBuffer, const VkDependencyInfo& depInfo) {
  VkMemoryBarrier2 barrier = {};

  const auto       Merge   = [&barrier](const auto& item) -> void {
    barrier.srcStageMask  |= item.srcStageMask;
    barrier.srcAccessMask |= item.srcAccessMask;
    barrier.dstStageMask  |= item.dstStageMask;
    barrier.dstAccessMask |= item.dstAccessMask;
  };

  dakt::ranges::for_each(dakt::span(depInfo.pMemoryBarriers, depInfo.memoryBarrierCount), Merge);
  dakt::ranges::for_each(dakt::span(depInfo.pImageMemoryBarriers, depInfo.imageMemoryBarrierCount),
                         Merge);

  addCheckpoint(cmdBuffer,
                str::format("Barrier (",
                            depInfo.memoryBarrierCount,
                            ", ",
                            depInfo.imageMemoryBarrierCount,
                            "): 0x",
                            dakt::hex,
                            barrier.srcStageMask,
                            ":0x",
                            barrier.srcAccessMask,
                            " -> 0x",
                            barrier.dstStageMask,
                            ":0x",
                            barrier.dstAccessMask));
}

DAKTLIB_END_NAMESPACE_SWVK
