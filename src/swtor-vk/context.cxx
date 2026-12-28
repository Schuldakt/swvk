/// @file context.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The foundation of the context: recording, and the synchronization of all commands
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_helpers.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/util.hxx>
#include <sync/signal.hxx>
#include <util/env.hxx>
#include <util/small_vector.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr VkImageUsageFlags kAttachmentUsage =
  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

/// @returns The frames to capture: @c "first" or @c "first:count" in @c SWVK_CAPTURE_FRAMES
[[nodiscard]] auto parseFrameCaptureEnv() -> dakt::pair<uint64t, uint64t> {
  const dakt::string Frames = env::getEnvVar("SWVK_CAPTURE_FRAMES");

  if (Frames.empty()) {
    return {0U, 0U};
  }

  try {
    usize         index = 0U;
    const uint64t First = dakt::stoull(Frames, &index);
    uint64t       count = 1U;

    if (index < Frames.size()) {
      if (Frames[index] != ':') {
        return {0U, 0U};
      }

      count = dakt::stoull(Frames.substr(index + 1U));
    }

    return {First, First + count};
  } catch (const dakt::logic_error& error) {
    // No number, or one that is too large
    Logger::error(error.what());
    return {0U, 0U};
  }
}

[[nodiscard]] auto isWrite(const SwvkResourceAccess& access) noexcept -> bool {
  return (access.access & vk::kAccessWriteMask) != 0U;
}

/// @returns The kind of access that a resource is tracked with
[[nodiscard]] auto accessKind(const SwvkResourceAccess& access) noexcept -> SwvkAccess {
  return isWrite(access) ? SwvkAccess::kWrite : SwvkAccess::kRead;
}

[[nodiscard]] auto makeMemoryBarrier(VkPipelineStageFlags2 srcStages,
                                     VkAccessFlags2        srcAccess,
                                     VkPipelineStageFlags2 dstStages,
                                     VkAccessFlags2        dstAccess) noexcept -> VkMemoryBarrier2 {
  auto barrier          = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  barrier.srcStageMask  = srcStages;
  barrier.srcAccessMask = srcAccess;
  barrier.dstStageMask  = dstStages;
  barrier.dstAccessMask = dstAccess;
  return barrier;
}

/// @returns A barrier without stages, accesses and layouts
[[nodiscard]] auto makeImageBarrier(const SwvkImage&               image,
                                    const VkImageSubresourceRange& subresources) noexcept
  -> VkImageMemoryBarrier2 {
  auto barrier = vk::makeStruct<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image               = image.handle();
  barrier.subresourceRange    = subresources;

  // maintenance9 changed semantics for barriers involving 3D images
  if ((image.info().flags & VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT) != 0U) {
    barrier.subresourceRange.baseArrayLayer = 0U;
    barrier.subresourceRange.layerCount     = VK_REMAINING_ARRAY_LAYERS;
  }

  return barrier;
}

[[nodiscard]] auto makeBufferCopy(VkDeviceSize srcOffset,
                                  VkDeviceSize dstOffset,
                                  VkDeviceSize size) noexcept -> VkBufferCopy2 {
  auto region      = vk::makeStruct<VkBufferCopy2>(VK_STRUCTURE_TYPE_BUFFER_COPY_2);
  region.srcOffset = srcOffset;
  region.dstOffset = dstOffset;
  region.size      = size;
  return region;
}

/// @returns The range that covers some layers of consecutive mip levels
///
/// Array layers of one mip level form a consecutive address range, and individual image aspects are
/// not tracked. This is useful since image views for rendering can only access one mip level.
[[nodiscard]] auto makeAddressRange(const SwvkImage& image,
                                    uint32t          mipLevel,
                                    uint32t          mipCount,
                                    uint32t          layer,
                                    uint32t          layerCount,
                                    SwvkAccessOp     accessOp) noexcept -> SwvkAddressRange {
  return {
   .resource   = image.getResourceId(),
   .accessOp   = accessOp,
   .rangeStart = image.getSubresourceStartAddress(mipLevel, layer),
   .rangeEnd   = image.getSubresourceEndAddress(mipLevel + mipCount - 1U, layer + layerCount - 1U),
  };
}

/// @returns The range that covers a part of one subresource
[[nodiscard]] auto makeAddressRange(const SwvkImage& image,
                                    uint32t          mipLevel,
                                    uint32t          layer,
                                    VkOffset3D       offset,
                                    VkExtent3D       extent,
                                    SwvkAccessOp     accessOp) noexcept -> SwvkAddressRange {
  const VkOffset3D MaxCoord = {
   .x = offset.x + static_cast<int32t>(extent.width) - 1,
   .y = offset.y + static_cast<int32t>(extent.height) - 1,
   .z = offset.z + static_cast<int32t>(extent.depth) - 1,
  };

  return {
   .resource   = image.getResourceId(),
   .accessOp   = accessOp,
   .rangeStart = image.getSubresourceAddressAt(mipLevel, layer, offset),
   .rangeEnd   = image.getSubresourceAddressAt(mipLevel, layer, MaxCoord),
  };
}

[[nodiscard]] auto makeAddressRange(const SwvkBuffer& buffer,
                                    VkDeviceSize      offset,
                                    VkDeviceSize      size,
                                    SwvkAccessOp      accessOp) noexcept -> SwvkAddressRange {
  return {
   .resource   = buffer.getResourceId(),
   .accessOp   = accessOp,
   .rangeStart = offset,
   .rangeEnd   = offset + size - 1U,
  };
}

/// @brief Tracks an access that later commands may have to wait for
void insertRange(SwvkBarrierTracker&     tracker,
                 const SwvkAddressRange& range,
                 bool                    hasWrite,
                 bool                    hasRead) {
  if (hasWrite) {
    tracker.insertRange(range, SwvkAccess::kWrite);
  }

  if (hasRead) {
    tracker.insertRange(range, SwvkAccess::kRead);
  }
}

/// @brief Adds an access to a memory barrier if the regular barriers of the resource do not handle
///        it
/// @param barrier Barrier to extend
/// @param access The access
/// @param stages Stages that the resource was created with
/// @param accessMask Accesses that the resource was created with
/// @param isSdma Whether the transfer queue is used, which has to wait for a semaphore anyway
void addIrregularAccess(VkMemoryBarrier2&         barrier,
                        const SwvkResourceAccess& access,
                        VkPipelineStageFlags      stages,
                        VkAccessFlags             accessMask,
                        bool                      isSdma) noexcept {
  const bool bRegular = (access.stages & ~VkPipelineStageFlags2{stages})
                        == 0U
                        && (access.access & ~VkAccessFlags2{accessMask})
                        == 0U;

  if (isSdma || !bRegular) [[unlikely]] {
    barrier.srcStageMask  |= isSdma ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : stages;
    barrier.srcAccessMask |= isSdma ? VK_ACCESS_2_NONE : accessMask;
    barrier.dstStageMask  |= access.stages;
    barrier.dstAccessMask |= access.access;
  }
}

} // namespace

SwvkContext::SwvkContext(Rc<SwvkDevice> device)
    : m_device(dakt::move(device))
    , m_common(&m_device->objects())
    , m_sdma_acquires(*m_device, SwvkCmdBuffer::kSdmaBarriers)
    , m_sdma_barriers(*m_device, SwvkCmdBuffer::kSdmaBuffer)
    , m_init_acquires(*m_device, SwvkCmdBuffer::kInitBarriers)
    , m_init_barriers(*m_device, SwvkCmdBuffer::kInitBuffer)
    , m_exec_barriers(*m_device, SwvkCmdBuffer::kExecBuffer)
    , m_query_manager(m_common->queryPool())
    , m_descriptor_worker(m_device)
    , m_implicit_resolves(m_device) {
  // Create descriptor heap or legacy pool object, depending on feature support
  if (m_device->canUseDescriptorHeap()) {
    m_descriptor_heap = makeRc<SwvkResourceDescriptorHeap>(m_device.ptr());
    m_features.set(SwvkContextFeature::kDescriptorHeap);
  } else if (m_device->canUseDescriptorBuffer()) {
    m_descriptor_heap = makeRc<SwvkResourceDescriptorHeap>(m_device.ptr());
    m_features.set(SwvkContextFeature::kDescriptorBuffer);
  } else {
    m_descriptor_pool = makeRc<SwvkDescriptorPool>(m_device.ptr());

    if (m_device->config().enableDescriptorUpdateTemplates) {
      m_features.set(SwvkContextFeature::kDescriptorTemplates);
    }
  }

  // Init framebuffer info with default render pass in case the app does not explicitly bind any
  // render targets
  m_state.om.framebufferInfo       = makeFramebufferInfo(m_state.om.renderTargets);

  // Global barrier for graphics pipelines. This is only used to avoid write-after-read hazards
  // after a render pass, so the access mask here can be zero.
  m_render_pass_barrier_dst.stages = m_device->getShaderPipelineStages()
                                     | VK_PIPELINE_STAGE_TRANSFER_BIT
                                     | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                                     | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                                     | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;

  // Store the lifetime tracking bit as a context feature so that we don't have to scan device
  // features at draw time
  if (m_device->mustTrackPipelineLifetime()) {
    m_features.set(SwvkContextFeature::kTrackGraphicsPipeline);
  }

  // Variable multisample rate is needed to efficiently support rendering without bound render
  // targets, otherwise we may have to interrupt the current render pass whenever the requested
  // rasterizer sample count changes
  if (m_device->features().core.features.variableMultisampleRate != VK_FALSE) {
    m_features.set(SwvkContextFeature::kVariableMultisampleRate);
  }

  // Check whether we can batch direct draws
  if (m_device->features().extMultiDraw.multiDraw
      != VK_FALSE
      && m_device->properties().extMultiDraw.maxMultiDrawCount
      >= kDirectMultiDrawBatchSize) {
    m_features.set(SwvkContextFeature::kDirectMultiDraw);
  }

  // Create timeline semaphore for resource tracking IDs
  m_tracking_fence = m_device->createFence({});

  // Add a fast path to query debug utils support, and set up the capture helper
  if (m_device->debugFlags().test(SwvkDebugFlag::kCapture)) {
    m_features.set(SwvkContextFeature::kDebugUtils);

    const auto [First, Last] = parseFrameCaptureEnv();
    m_frames_to_capture      = {.first = First, .last = Last};
  }
}

SwvkContext::~SwvkContext() = default;

void SwvkContext::beginRecording(const Rc<SwvkCommandList>& cmdList) {
  m_cmd = cmdList;

  if (m_cmd == m_prepared_cmd) {
    m_prepared_cmd = nullptr;
  } else {
    m_cmd->init();
  }

  // If this is the first command list ever, check if we want to capture the first frame
  if (m_tracking_id == 0U && m_frames_to_capture.first == 0U && m_frames_to_capture.last != 0U)
    [[unlikely]] {
    beginFrameCapture();
  }

  m_tracking_id += 1U;

  beginCurrentCommands();

  if (m_frame_count >= m_frames_to_capture.first && m_frame_count < m_frames_to_capture.last) {
    beginFrameCapture();
  }
}

auto SwvkContext::endRecording(const VkDebugUtilsLabelEXT* reason) -> Rc<SwvkCommandList> {
  endCurrentCommands();
  relocateQueuedResources();

  m_implicit_resolves.cleanup(m_tracking_id);

  // Make sure to emit the submission reason always at the very end
  if (m_features.test(SwvkContextFeature::kDebugUtils)
      && reason
      != nullptr
      && reason->pLabelName
      != nullptr
      && *reason->pLabelName
      != '\0') [[unlikely]] {
    m_cmd->cmdInsertDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer, *reason);
  }

  m_cmd->finalize();
  return dakt::exchange(m_cmd, nullptr);
}

void SwvkContext::endFrame() {
  endRenderPass(true);

  m_render_pass_index  = 0U;
  m_frame_count       += 1U;

  endFrameCapture();
}

void SwvkContext::flushCommandList(const VkDebugUtilsLabelEXT* reason, uint64t submissionId) {
  // If necessary, block any async queue on previous command completion
  if (m_submit_wait_id != 0U) {
    m_cmd->waitFence(m_tracking_fence, dakt::exchange(m_submit_wait_id, 0U));
  }

  // Signal tracking timeline to current tracking ID
  m_cmd->signalFence(m_tracking_fence, m_tracking_id);
  m_submit_last_id = m_tracking_id;

  // Flush pending descriptor updates and assign the sync point to the submission
  if (m_features.any(SwvkContextFeature::kDescriptorHeap, SwvkContextFeature::kDescriptorBuffer)) {
    m_cmd->setDescriptorSyncHandle(m_descriptor_worker.getSyncHandle());
  }

  m_device->submitCommandList(endRecording(reason), submissionId);

  // If we have a zero buffer, see if we can get rid of it
  freeZeroBuffer();

  beginRecording(m_prepared_cmd != nullptr ? m_prepared_cmd : m_device->createCommandList());
}

void SwvkContext::prepareCommandList() {
  if (m_prepared_cmd == nullptr) {
    m_prepared_cmd = m_device->createCommandList();
    m_prepared_cmd->init();
  }
}

auto SwvkContext::beginExternalRendering() -> Rc<SwvkCommandList> {
  // Flush and invalidate everything
  endCurrentCommands();
  beginCurrentCommands();

  return m_cmd;
}

void SwvkContext::beginQuery(const Rc<SwvkQuery>& query) {
  m_query_manager.enableQuery(m_cmd, query);
}

void SwvkContext::endQuery(const Rc<SwvkQuery>& query) {
  m_query_manager.disableQuery(m_cmd, query);
}

void SwvkContext::writeTimestamp(const Rc<SwvkQuery>& query) {
  m_query_manager.writeTimestamp(m_cmd, query);
}

void SwvkContext::signalGpuEvent(const Rc<SwvkEvent>& event) {
  endRenderPass(true);

  Rc<SwvkGpuEvent> gpuEvent = m_common->eventPool().allocEvent();
  event->assignGpuEvent(gpuEvent);

  // Supported client APIs can't access device memory in a defined manner without triggering a queue
  // submission first, so we really only need to wait for prior commands, especially queries, to
  // complete.
  const VkMemoryBarrier2 Barrier =
    makeMemoryBarrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_NONE, 0U, VK_ACCESS_2_NONE);

  auto depInfo               = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  depInfo.memoryBarrierCount = 1U;
  depInfo.pMemoryBarriers    = &Barrier;

  m_cmd->cmdSetEvent(gpuEvent->handle(), depInfo);
  m_cmd->track(dakt::move(gpuEvent));
}

void SwvkContext::signal(const Rc<sync::Signal>& signal, uint64t value) {
  m_cmd->queueSignal(signal, value);
}

void SwvkContext::beginDebugLabel(const VkDebugUtilsLabelEXT& label) {
  if (m_features.test(SwvkContextFeature::kDebugUtils)) {
    pushDebugRegion(label, util::SwvkDebugLabelType::kExternal);
  }
}

void SwvkContext::endDebugLabel() {
  if (m_features.test(SwvkContextFeature::kDebugUtils)) {
    popDebugRegion(util::SwvkDebugLabelType::kExternal);
  }
}

void SwvkContext::insertDebugLabel(const VkDebugUtilsLabelEXT& label) {
  if (m_features.test(SwvkContextFeature::kDebugUtils)) {
    m_cmd->cmdInsertDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer, label);
  }
}

void SwvkContext::emitGraphicsBarrier(VkPipelineStageFlags srcStages,
                                      VkAccessFlags        srcAccess,
                                      VkPipelineStageFlags dstStages,
                                      VkAccessFlags        dstAccess) {
  const bool bHasBarrier = (srcStages | dstStages) != 0U;

  // Emit barrier early so we can fold this into the spill render pass barrier if possible
  if (bHasBarrier) {
    accessMemory(SwvkCmdBuffer::kExecBuffer, srcStages, srcAccess, dstStages, dstAccess);
  }

  endRenderPass(true);

  // Flush barriers if there was no active render pass. This is necessary because there are no
  // resources associated with the barrier to allow tracking.
  if (bHasBarrier) {
    flushBarriers();
  }
}

void SwvkContext::transformImage(const Rc<SwvkImage>&           dstImage,
                                 const VkImageSubresourceRange& dstSubresources,
                                 VkImageLayout                  srcLayout,
                                 VkImageLayout                  dstLayout) {
  endRenderPass(false);

  if (srcLayout != dstLayout) {
    const SwvkResourceAccess Access(*dstImage,
                                    dstSubresources,
                                    dstLayout,
                                    dstImage->info().stages,
                                    dstImage->info().access,
                                    srcLayout == VK_IMAGE_LAYOUT_UNDEFINED);

    acquireResources(SwvkCmdBuffer::kExecBuffer, AccessBatch(&Access, 1U));
  }
}

void SwvkContext::copyBuffer(const Rc<SwvkBuffer>& dstBuffer,
                             VkDeviceSize          dstOffset,
                             const Rc<SwvkBuffer>& srcBuffer,
                             VkDeviceSize          srcOffset,
                             VkDeviceSize          numBytes) {
  const dakt::array Batch = {
   SwvkResourceAccess(*dstBuffer,
                      dstOffset,
                      numBytes,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT),
   SwvkResourceAccess(*srcBuffer,
                      srcOffset,
                      numBytes,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_READ_BIT),
  };

  const bool bFromVidmem = (srcBuffer->memFlags() & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0U;

  const SwvkCmdBuffer CmdBuffer = prepareOutOfOrderTransfer(
    bFromVidmem ? SwvkCmdBuffer::kInitBuffer : SwvkCmdBuffer::kSdmaBuffer, Batch);

  if (CmdBuffer == SwvkCmdBuffer::kExecBuffer) {
    endRenderPass(true);
  }

  syncResources(CmdBuffer, Batch);

  // Only now, since the destination may have got new storage
  const SwvkResourceBufferInfo SrcSlice = srcBuffer->getSliceInfo(srcOffset, numBytes);
  const SwvkResourceBufferInfo DstSlice = dstBuffer->getSliceInfo(dstOffset, numBytes);
  const VkBufferCopy2 Region = makeBufferCopy(SrcSlice.offset, DstSlice.offset, DstSlice.size);

  auto copyInfo        = vk::makeStruct<VkCopyBufferInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2);
  copyInfo.srcBuffer   = SrcSlice.buffer;
  copyInfo.dstBuffer   = DstSlice.buffer;
  copyInfo.regionCount = 1U;
  copyInfo.pRegions    = &Region;

  m_cmd->cmdCopyBuffer(CmdBuffer, copyInfo);
}

void SwvkContext::uploadBuffer(const Rc<SwvkBuffer>& buffer,
                               VkDeviceSize          bufferOffset,
                               const Rc<SwvkBuffer>& source,
                               VkDeviceSize          sourceOffset,
                               VkDeviceSize          size) {
  const SwvkResourceBufferInfo DstSlice = buffer->getSliceInfo(bufferOffset, size);
  const SwvkResourceBufferInfo SrcSlice = source->getSliceInfo(sourceOffset, size);

  // The frontend uploads its constant buffers piece by piece, a few in turn. All uploads are
  // executed before everything else in the submission, so pieces that follow each other can be
  // copied at once.
  const auto Continues = [&DstSlice, &SrcSlice](const PendingUpload& upload) -> bool {
    return upload.dstBuffer
           == DstSlice.buffer
           && upload.srcBuffer
           == SrcSlice.buffer
           && upload.dstOffset
           + upload.size
           == DstSlice.offset
           && upload.srcOffset
           + upload.size
           == SrcSlice.offset;
  };

  if (const auto Previous = dakt::ranges::find_if(m_pending_uploads, Continues);
      Previous != m_pending_uploads.end()) {
    Previous->size += DstSlice.size;
  } else {
    m_pending_uploads.push_back({
     .buffer    = buffer,
     .dstBuffer = DstSlice.buffer,
     .srcBuffer = SrcSlice.buffer,
     .dstOffset = DstSlice.offset,
     .srcOffset = SrcSlice.offset,
     .size      = DstSlice.size,
    });
  }

  m_cmd->track(source, SwvkAccess::kRead);
  m_cmd->track(buffer, SwvkAccess::kWrite);
}

void SwvkContext::flushUploads() {
  for (const PendingUpload& upload : m_pending_uploads) {
    const VkBufferCopy2 Region = makeBufferCopy(upload.srcOffset, upload.dstOffset, upload.size);

    auto copyInfo        = vk::makeStruct<VkCopyBufferInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2);
    copyInfo.srcBuffer   = upload.srcBuffer;
    copyInfo.dstBuffer   = upload.dstBuffer;
    copyInfo.regionCount = 1U;
    copyInfo.pRegions    = &Region;

    m_cmd->cmdCopyBuffer(SwvkCmdBuffer::kSdmaBuffer, copyInfo);

    accessBufferTransfer(
      *upload.buffer, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
  }

  m_pending_uploads.clear();
}

void SwvkContext::invalidateBuffer(const Rc<SwvkBuffer>&        buffer,
                                   Rc<SwvkResourceAllocation>&& slice) {
  m_cmd->track(buffer->assignStorage(dakt::move(slice)));

  buffer->resetTracking();

  // We also need to update all bindings that the buffer may be bound to either directly or through
  // views
  const VkBufferUsageFlags Usage =
    buffer->info().usage
    & ~static_cast<VkBufferUsageFlags>(VK_BUFFER_USAGE_TRANSFER_DST_BIT
                                       | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                                       | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);

  // Fast early-out for plain uniform buffers, very common
  if (Usage == VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) [[likely]] {
    m_descriptor_state.dirtyBuffers(buffer->getShaderStages());
    return;
  }

  if ((Usage & (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) != 0U) {
    m_descriptor_state.dirtyBuffers(buffer->getShaderStages());
  }

  if ((Usage
       & (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
          | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT
          | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT))
      != 0U) {
    m_descriptor_state.dirtyViews(buffer->getShaderStages());
  }

  if ((Usage & VK_BUFFER_USAGE_INDEX_BUFFER_BIT) != 0U) {
    m_flags.set(SwvkContextFlag::kGpDirtyIndexBuffer);
  }

  if ((Usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) != 0U) {
    m_flags.set(SwvkContextFlag::kGpDirtyVertexBuffers);
  }
}

void SwvkContext::beginCurrentCommands() {
  beginActiveDebugRegions();

  // The current state of the internal command buffer is undefined, so we have to bind and set up
  // everything before any draw command is recorded
  m_flags.clr(SwvkContextFlag::kGpRenderPassActive, SwvkContextFlag::kGpIndependentSets);
  m_flags.set(kGpDirtyCommandState);
  m_flags.set(SwvkContextFlag::kGpDirtyRenderTargets, SwvkContextFlag::kGpDirtyPipeline);

  m_descriptor_state.dirtyStages(VK_SHADER_STAGE_ALL_GRAPHICS);

  m_state.gp.pipeline = nullptr;

  m_cmd->setTrackingId(m_tracking_id);

  if (m_features.any(SwvkContextFeature::kDescriptorHeap, SwvkContextFeature::kDescriptorBuffer)) {
    m_cmd->setDescriptorHeap(m_descriptor_heap);
  } else {
    m_cmd->setDescriptorPool(m_descriptor_pool);
  }
}

void SwvkContext::endCurrentCommands() {
  endRenderPass(true);

  prepareSharedImages();
  flushUploads();

  m_sdma_acquires.finalize(m_cmd);
  m_sdma_barriers.finalize(m_cmd);
  m_init_acquires.finalize(m_cmd);
  m_init_barriers.finalize(m_cmd);
  m_exec_barriers.finalize(m_cmd);

  m_barrier_tracker.clear();

  endActiveDebugRegions();
}

void SwvkContext::freeZeroBuffer() {
  constexpr uint64t kZeroBufferLifetime = 4'096U;

  // Don't free the zero buffer if it is still kept alive by a prior submission anyway
  if (m_zero_buffer == nullptr || m_zero_buffer->isInUse(SwvkAccess::kWrite)) {
    return;
  }

  // Delete zero buffer if it hasn't been actively used in a while
  if (m_zero_buffer->getTrackId() + kZeroBufferLifetime < m_tracking_id) {
    m_zero_buffer = nullptr;
  }
}

void SwvkContext::beginFrameCapture() {
  if (m_features.test(SwvkContextFeature::kDebugUtils) && !m_frame_capture_active) {
    m_cmd->cmdInsertDebugUtilsLabel(SwvkCmdBuffer::kSdmaBarriers,
                                    vk::makeLabel(0U, "capture-marker,begin_capture"));
    m_frame_capture_active = true;
  }
}

void SwvkContext::endFrameCapture() {
  if (m_features.test(SwvkContextFeature::kDebugUtils) && m_frame_capture_active) {
    m_cmd->cmdInsertDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer,
                                    vk::makeLabel(0U, "capture-marker,end_capture"));
    m_frame_capture_active = false;
  }
}

void SwvkContext::pushDebugRegion(const VkDebugUtilsLabelEXT& label,
                                  util::SwvkDebugLabelType    type) {
  m_cmd->cmdBeginDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer, label);
  m_debug_label_stack.emplace_back(label, type);
}

void SwvkContext::popDebugRegion(util::SwvkDebugLabelType type) {
  // Find last active region of the given type
  usize index = m_debug_label_stack.size();

  while (index != 0U && m_debug_label_stack[index - 1U].type() != type) {
    index -= 1U;
  }

  if (index == 0U) {
    return;
  }

  // End all debug regions inside the scope we want to end, as well as the debug region of the
  // requested type itself
  for (usize i = index; i <= m_debug_label_stack.size(); i++) {
    m_cmd->cmdEndDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer);
  }

  // Re-emit nested debug regions and erase the region we ended
  for (usize i = index; i < m_debug_label_stack.size(); i++) {
    m_cmd->cmdBeginDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer, m_debug_label_stack[i].get());
    m_debug_label_stack[i - 1U] = m_debug_label_stack[i];
  }

  m_debug_label_stack.pop_back();
}

void SwvkContext::beginActiveDebugRegions() {
  for (const util::SwvkDebugLabel& region : m_debug_label_stack) {
    m_cmd->cmdBeginDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer, region.get());
  }
}

void SwvkContext::endActiveDebugRegions() {
  for (usize i = 0U; i < m_debug_label_stack.size(); i++) {
    m_cmd->cmdEndDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer);
  }
}

void SwvkContext::unbindGraphicsPipeline() {
  m_flags.set(kGpDirtyCommandState);
  m_flags.set(SwvkContextFlag::kGpDirtyPipeline, SwvkContextFlag::kGpDirtySpecConstants);
  m_flags.clr(SwvkContextFlag::kGpHasPushData);

  m_state.gp.pipeline = nullptr;
}

auto SwvkContext::makeFramebufferInfo(const SwvkRenderTargets& renderTargets) const
  -> SwvkFramebufferInfo {
  return {renderTargets, m_device->getDefaultFramebufferSize()};
}

auto SwvkContext::flushDeferredClear(const SwvkImage&               image,
                                     const VkImageSubresourceRange& subresources) -> bool {
  if ((image.info().usage & kAttachmentUsage) == 0U) {
    return false;
  }

  SwvkClearBatch clearBatch;
  usize          kept = 0U;

  for (usize i = 0U; i < m_deferred_clears.size(); i++) {
    SwvkDeferredClear& entry = m_deferred_clears[i];

    if (entry.imageView->image()
        == &image
        && ((entry.clearAspects | entry.discardAspects) & subresources.aspectMask)
        != 0U
        && vk::checkSubresourceRangeOverlap(entry.imageView->imageSubresources(), subresources)) {
      clearBatch.add(batchClear(
        entry.imageView, -1, entry.discardAspects, entry.clearAspects, entry.clearValue));
    } else {
      if (kept < i) {
        m_deferred_clears[kept] = dakt::move(entry);
      }

      kept += 1U;
    }
  }

  if (kept == m_deferred_clears.size()) {
    return false;
  }

  m_deferred_clears.resize(kept);

  // Need to call this *after* removing the clear from the list since this will try to run clears
  // out-of-order
  performClears(clearBatch);
  return true;
}

auto SwvkContext::findDeferredClear(const SwvkImage&               image,
                                    const VkImageSubresourceRange& subresources)
  -> SwvkDeferredClear* {
  for (SwvkDeferredClear& entry : m_deferred_clears) {
    if (entry.imageView->image()
        == &image
        && (subresources.aspectMask & entry.clearAspects)
        == subresources.aspectMask
        && vk::checkSubresourceRangeSuperset(entry.imageView->imageSubresources(), subresources)) {
      return &entry;
    }
  }

  return nullptr;
}

auto SwvkContext::findOverlappingDeferredClear(const SwvkImage&               image,
                                               const VkImageSubresourceRange& subresources)
  -> SwvkDeferredClear* {
  // Upstream combines the aspects with an operator that makes the test always true. They are left
  // out here, so that a clear of the other aspect is found as well, as upstream.
  for (SwvkDeferredClear& entry : m_deferred_clears) {
    if (entry.imageView->image()
        == &image
        && vk::checkSubresourceRangeOverlap(entry.imageView->imageSubresources(), subresources)) {
      return &entry;
    }
  }

  return nullptr;
}

auto SwvkContext::findOverlappingDeferredResolve(const SwvkImage&               image,
                                                 const VkImageSubresourceRange& subresources)
  -> SwvkDeferredResolve* {
  for (SwvkDeferredResolve& entry : m_deferred_resolves) {
    if (entry.imageView
        != nullptr
        && entry.imageView->image()
        == &image
        && vk::checkSubresourceRangeOverlap(entry.imageView->imageSubresources(), subresources)) {
      return &entry;
    }
  }

  return nullptr;
}

auto SwvkContext::isBoundAsRenderTarget(const SwvkImage&               image,
                                        const VkImageSubresourceRange& subresources) const -> bool {
  const SwvkFramebufferInfo& framebuffer = m_state.om.framebufferInfo;

  for (uint32t i = 0U; i < framebuffer.numAttachments(); i++) {
    const Rc<SwvkImageView>& view = framebuffer.getAttachment(i).view;

    if (view
        != nullptr
        && view->image()
        == &image
        && vk::checkSubresourceRangeOverlap(view->imageSubresources(), subresources)) {
      return true;
    }
  }

  return false;
}

auto SwvkContext::findColorAttachmentIndex(const SwvkImage&               image,
                                           const VkImageSubresourceRange& subresources) const
  -> int32t {
  for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
    const Rc<SwvkImageView>& view = m_state.om.framebufferInfo.getColorTarget(i).view;

    if (view == nullptr || view->image() != &image) {
      continue;
    }

    const VkImageSubresourceRange ViewSubresources = view->imageSubresources();

    if ((ViewSubresources.aspectMask & subresources.aspectMask)
        == subresources.aspectMask
        && vk::checkSubresourceRangeSuperset(ViewSubresources, subresources)) {
      return static_cast<int32t>(i);
    }
  }

  return -1;
}

void SwvkContext::flushImageLayoutTransitions(SwvkCmdBuffer cmdBuffer) {
  if (m_image_layout_transitions.empty()) {
    return;
  }

  if (cmdBuffer == SwvkCmdBuffer::kExecBuffer) {
    auto depInfo = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    depInfo.imageMemoryBarrierCount = static_cast<uint32t>(m_image_layout_transitions.size());
    depInfo.pImageMemoryBarriers    = m_image_layout_transitions.data();

    m_cmd->cmdPipelineBarrier(cmdBuffer, depInfo);
  } else {
    // If we're recording into an out-of-order command buffer, batch layout transitions into a
    // dedicated command buffer in order to avoid pipeline stalls
    if (cmdBuffer == SwvkCmdBuffer::kInitBuffer) {
      cmdBuffer = SwvkCmdBuffer::kInitBarriers;
    } else if (cmdBuffer == SwvkCmdBuffer::kSdmaBuffer) {
      cmdBuffer = SwvkCmdBuffer::kSdmaBarriers;
    }

    SwvkBarrierBatch& batch = getBarrierBatch(cmdBuffer);

    for (const VkImageMemoryBarrier2& barrier : m_image_layout_transitions) {
      batch.addImageBarrier(barrier);
    }
  }

  m_image_layout_transitions.clear();
}

void SwvkContext::addImageLayoutTransition(const SwvkImage&               image,
                                           const VkImageSubresourceRange& subresources,
                                           VkImageLayout                  srcLayout,
                                           VkPipelineStageFlags2          srcStages,
                                           VkAccessFlags2                 srcAccess,
                                           VkImageLayout                  dstLayout,
                                           VkPipelineStageFlags2          dstStages,
                                           VkAccessFlags2                 dstAccess) {
  if (srcLayout == dstLayout && srcStages == dstStages) {
    return;
  }

  VkImageMemoryBarrier2 barrier = makeImageBarrier(image, subresources);
  barrier.srcStageMask          = srcStages;
  barrier.srcAccessMask         = srcAccess;
  barrier.dstStageMask          = dstStages;
  barrier.dstAccessMask         = dstAccess;
  barrier.oldLayout             = srcLayout;
  barrier.newLayout             = dstLayout;

  m_image_layout_transitions.push_back(barrier);
}

void SwvkContext::addImageInitTransition(const SwvkImage&               image,
                                         const VkImageSubresourceRange& subresources,
                                         VkImageLayout                  dstLayout,
                                         VkPipelineStageFlags2          dstStages,
                                         VkAccessFlags2                 dstAccess) {
  addImageLayoutTransition(
    image, subresources, VK_IMAGE_LAYOUT_UNDEFINED, 0U, 0U, dstLayout, dstStages, dstAccess);
}

void SwvkContext::trackNonDefaultImageLayout(SwvkImage& image) {
  if (!dakt::ranges::contains(m_non_default_layout_images, &image, &Rc<SwvkImage>::ptr)) {
    m_non_default_layout_images.emplace_back(&image);
  }
}

auto SwvkContext::overlapsRenderTarget(const SwvkImage&               image,
                                       const VkImageSubresourceRange& subresources) const -> bool {
  const auto Overlaps = [&image, &subresources](const SwvkAttachment& attachment) -> bool {
    if (attachment.view == nullptr || attachment.view->image() != &image) {
      return false;
    }

    const VkImageSubresourceRange ViewSubresources = attachment.view->imageSubresources();

    return (subresources.aspectMask & ViewSubresources.aspectMask)
           != 0U
           && vk::checkSubresourceRangeOverlap(subresources, ViewSubresources);
  };

  const SwvkRenderTargets& targets = m_state.om.framebufferInfo.attachments();
  const VkImageUsageFlags  Usage   = image.info().usage;

  return ((Usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U && Overlaps(targets.depth))
         || ((Usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
             != 0U
             && dakt::ranges::any_of(targets.color, Overlaps));
}

auto SwvkContext::restoreImageLayout(SwvkImage&                     image,
                                     const VkImageSubresourceRange& subresources,
                                     bool                           keepAttachments) -> bool {
  const auto Restore = [this, &image](const VkImageSubresourceRange& range) -> void {
    const SwvkImageCreateInfo& info = image.info();
    transitionImageLayout(SwvkCmdBuffer::kExecBuffer,
                          image,
                          range,
                          info.stages,
                          info.access,
                          info.layout,
                          info.stages,
                          info.access,
                          false);
  };

  // Note that this method does not flush layout transitions
  m_cmd->track(&image, SwvkAccess::kRead);

  if (!keepAttachments || !overlapsRenderTarget(image, subresources)) [[likely]] {
    // Transition entire image to its default layout in one go
    Restore(subresources);
    return true;
  }

  // Iterate over each plane and mip level, and check whether there is any overlap with bound render
  // targets
  VkImageAspectFlags aspects = image.formatInfo()->aspectMask;

  while (aspects != 0U) {
    VkImageSubresourceRange range = subresources;
    range.aspectMask              = vk::getNextAspect(aspects);
    range.levelCount              = 1U;

    for (uint32t mip = 0U; mip < subresources.levelCount; mip++) {
      range.baseMipLevel   = subresources.baseMipLevel + mip;
      range.baseArrayLayer = subresources.baseArrayLayer;
      range.layerCount     = subresources.layerCount;

      if (!overlapsRenderTarget(image, range)) {
        // Transition entire mip level at once
        Restore(range);
        continue;
      }

      // Scan and transition array layers one by one
      range.layerCount = 1U;

      for (uint32t layer = 0U; layer < subresources.layerCount; layer++) {
        range.baseArrayLayer = subresources.baseArrayLayer + layer;

        if (!overlapsRenderTarget(image, range)) {
          Restore(range);
        }
      }
    }
  }

  return false;
}

template <typename Pred>
void SwvkContext::restoreImageLayouts(const Pred& pred, bool keepAttachments) {
  usize kept = 0U;

  for (usize i = 0U; i < m_non_default_layout_images.size(); i++) {
    Rc<SwvkImage>& image = m_non_default_layout_images[i];

    if (pred(*image)
        && restoreImageLayout(*image, image->getAvailableSubresources(), keepAttachments)) {
      continue;
    }

    if (kept < i) {
      m_non_default_layout_images[kept] = dakt::move(image);
    }

    kept += 1U;
  }

  if (kept < m_non_default_layout_images.size()) {
    m_non_default_layout_images.resize(kept);

    flushImageLayoutTransitions(SwvkCmdBuffer::kExecBuffer);
  }
}

void SwvkContext::prepareShaderReadableImages(bool renderPass) {
  // Flush pending clears and emit barriers before potentially emitting layout transitions affecting
  // the same images
  if (!m_deferred_clears.empty()) {
    flushClears(renderPass);
    flushBarriers();
  }

  // Just transition all images for the time being, we can make this more granular for tilers as
  // necessary. When changing this, we will also need to ensure that we don't keep destroyed images
  // alive.
  if (!m_non_default_layout_images.empty()) {
    flushBarriers();

    restoreImageLayouts([](const SwvkImage& /*image*/) -> bool { return true; }, renderPass);
  }
}

void SwvkContext::prepareSharedImages() {
  constexpr usize                             kEmbeddedImages = 8U;

  SmallVector<Rc<SwvkImage>, kEmbeddedImages> imagesToClear;

  // Only flush clears for shared images, and restore layouts
  for (const SwvkDeferredClear& clear : m_deferred_clears) {
    if (clear.imageView->image()->info().shared != VK_FALSE) {
      imagesToClear.push_back(Rc<SwvkImage>(clear.imageView->image()));
    }
  }

  for (const Rc<SwvkImage>& image : imagesToClear) {
    flushDeferredClear(*image, image->getAvailableSubresources());
  }

  if (!imagesToClear.empty()) {
    flushBarriers();
  }

  restoreImageLayouts(
    [](const SwvkImage& image) -> bool { return image.info().shared != VK_FALSE; }, false);
}

auto SwvkContext::transitionImageLayout(SwvkCmdBuffer                  cmdBuffer,
                                        SwvkImage&                     image,
                                        const VkImageSubresourceRange& subresources,
                                        VkPipelineStageFlags2          srcStages,
                                        VkAccessFlags2                 srcAccess,
                                        VkImageLayout                  dstLayout,
                                        VkPipelineStageFlags2          dstStages,
                                        VkAccessFlags2                 dstAccess,
                                        bool                           discard) -> bool {
  // If all subresources are in the correct layout, we don't need to do anything. If we're
  // discarding a render target, re-initialize the image since doing so may lead to more efficient
  // compression in some cases.
  VkImageLayout srcLayout = VK_IMAGE_LAYOUT_UNDEFINED;

  // Always respect discard flag on SDMA queue since we won't issue any queue ownership transfers to
  // that queue
  if (!discard
      || ((image.info().usage & kAttachmentUsage)
          == 0U
          && cmdBuffer
          < SwvkCmdBuffer::kSdmaBuffer)) {
    srcLayout = image.queryLayout(subresources);
  }

  if (srcLayout == dstLayout) [[likely]] {
    return false;
  }

  // Just ensure that semaphore synchronization propagates properly and filter out bits unsupported
  // on the queue
  if (cmdBuffer == SwvkCmdBuffer::kSdmaBarriers) {
    srcStages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    srcAccess = VK_ACCESS_2_NONE;
  }

  if (srcLayout == VK_IMAGE_LAYOUT_MAX_ENUM) {
    // Every subresource may be in a layout of its own
    const uint32t      SubresourceCount = subresources.levelCount * subresources.layerCount;
    VkImageAspectFlags aspects          = subresources.aspectMask;

    while (aspects != 0U) {
      const VkImageAspectFlags Aspect = vk::getNextAspect(aspects);

      for (uint32t i = 0U; i < SubresourceCount; i++) {
        const VkImageSubresource Subresource = {
         .aspectMask = Aspect,
         .mipLevel   = subresources.baseMipLevel + (i / subresources.layerCount),
         .arrayLayer = subresources.baseArrayLayer + (i % subresources.layerCount),
        };

        srcLayout = image.queryLayout(Subresource);

        if (srcLayout != dstLayout) {
          addImageLayoutTransition(image,
                                   vk::makeSubresourceRange(Subresource),
                                   srcLayout,
                                   srcStages,
                                   srcAccess,
                                   dstLayout,
                                   dstStages,
                                   dstAccess);
        }
      }
    }
  } else {
    addImageLayoutTransition(
      image, subresources, srcLayout, srcStages, srcAccess, dstLayout, dstStages, dstAccess);
  }

  if (dstLayout != image.info().layout) {
    trackNonDefaultImageLayout(image);
  }

  image.trackLayout(subresources, dstLayout);

  // Need to track for writes here even if the actual access itself is read-only
  m_cmd->track(&image, SwvkAccess::kWrite);
  return true;
}

auto SwvkContext::hasPendingAccess(const SwvkResourceAccess& access) const -> bool {
  const auto HasAccess = [this, &access](SwvkAccess kind) -> bool {
    if (access.buffer != nullptr) {
      return resourceHasAccess(
        *access.buffer, access.bufferOffset, access.bufferSize, kind, SwvkAccessOp());
    }

    if (access.imageExtent.width == 0U) {
      return resourceHasAccess(*access.image, access.imageSubresources, kind, SwvkAccessOp());
    }

    return resourceHasAccess(*access.image,
                             vk::pickSubresourceLayers(access.imageSubresources, 0U),
                             access.imageOffset,
                             access.imageExtent,
                             kind,
                             SwvkAccessOp());
  };

  return HasAccess(SwvkAccess::kWrite) || (isWrite(access) && HasAccess(SwvkAccess::kRead));
}

void SwvkContext::acquireResources(SwvkCmdBuffer cmdBuffer, AccessBatch batch, bool flushClears) {
  if (cmdBuffer == SwvkCmdBuffer::kInitBuffer) {
    cmdBuffer = SwvkCmdBuffer::kInitBarriers;
  } else if (cmdBuffer == SwvkCmdBuffer::kSdmaBuffer) {
    cmdBuffer = SwvkCmdBuffer::kSdmaBarriers;
  }

  const bool bExec = cmdBuffer == SwvkCmdBuffer::kExecBuffer;
  const bool bSdma = cmdBuffer == SwvkCmdBuffer::kSdmaBarriers;

  // For out-of-order operations we know that the resource can't have any pending accesses that
  // would require synchronization
  bool needsFlush  = !bExec;

  if (bExec && flushClears) {
    // If we need to flush any clears, we need to do so *before* modifying any global state since
    // clears themselves may need to issue barriers
    for (const SwvkResourceAccess& access : batch) {
      if (access.image != nullptr) {
        const auto Subresources = access.image->getAvailableSubresources();
        needsFlush              = flushDeferredClear(*access.image, Subresources) || needsFlush;
      }
    }
  }

  // Even if we have to perform the current operation on the main command buffer, we can still try
  // to move layout transitions that may be necessary to an out-of-order command buffer in order to
  // avoid additional barriers
  bool promoteTransitions  = m_image_layout_transitions.empty();

  // Accesses that regular barriers don't handle
  VkMemoryBarrier2 barrier = makeMemoryBarrier(0U, 0U, 0U, 0U);

  for (const SwvkResourceAccess& access : batch) {
    if (access.buffer != nullptr) {
      const SwvkBufferCreateInfo& info = access.buffer->info();
      needsFlush                       = needsFlush || hasPendingAccess(access);

      addIrregularAccess(barrier, access, info.stages, info.access, bSdma);
      m_cmd->track(access.buffer, accessKind(access));
    } else if (access.image != nullptr) {
      const SwvkImageCreateInfo& info = access.image->info();
      needsFlush                      = needsFlush || hasPendingAccess(access);

      addIrregularAccess(barrier, access, info.stages, info.access, bSdma);

      const bool bCanPromote    = !access.image->isTracked(m_tracking_id, SwvkAccess::kWrite);
      const bool bHasTransition = transitionImageLayout(cmdBuffer,
                                                        *access.image,
                                                        access.imageSubresources,
                                                        info.stages,
                                                        info.access,
                                                        access.imageLayout,
                                                        access.stages,
                                                        access.access,
                                                        access.discard);

      // A transition also has to wait for pending reads. The barrier for it only names the regular
      // stages of the image, which are not those that read the source of a depth-stencil resolve.
      needsFlush =
        needsFlush
        || (bHasTransition
            && resourceHasAccess(
              *access.image, access.imageSubresources, SwvkAccess::kRead, SwvkAccessOp()));

      promoteTransitions = promoteTransitions && (bCanPromote || !bHasTransition);
      m_cmd->track(access.image, accessKind(access));
    }
  }

  // If the resource can be accessed in ways that regular barriers don't handle, emit a global
  // memory barrier to sort it out
  if ((barrier.srcStageMask | barrier.dstStageMask) != 0U) [[unlikely]] {
    getBarrierBatch(cmdBuffer).addMemoryBarrier(barrier);
    needsFlush = true;
  }

  if (bExec && needsFlush) {
    flushBarriers();
  }

  // Move layout transitions and discards to init command buffer if possible, and if there is going
  // to be one. Upstream always does this, but a command buffer for one or two transitions of render
  // targets costs more than the barrier, see accessBufferTransfer.
  if (bExec && promoteTransitions && !m_init_acquires.isEmpty()) {
    cmdBuffer = SwvkCmdBuffer::kInitBarriers;
  }

  flushImageLayoutTransitions(cmdBuffer);
}

void SwvkContext::releaseResources(SwvkCmdBuffer cmdBuffer, AccessBatch batch) {
  const bool bSdma = cmdBuffer >= SwvkCmdBuffer::kSdmaBuffer;

  for (const SwvkResourceAccess& access : batch) {
    if (access.buffer != nullptr) {
      if (bSdma) {
        accessBufferTransfer(*access.buffer, access.stages, access.access);
      } else {
        accessBuffer(cmdBuffer,
                     *access.buffer,
                     access.bufferOffset,
                     access.bufferSize,
                     access.stages,
                     access.access,
                     SwvkAccessOp());
      }
    } else if (access.image != nullptr) {
      const SwvkImageCreateInfo& info = access.image->info();

      if (bSdma) {
        accessImageTransfer(*access.image,
                            access.imageSubresources,
                            access.imageLayout,
                            access.stages,
                            access.access);
      } else if (access.imageExtent.width == 0U) {
        accessImage(cmdBuffer,
                    *access.image,
                    access.imageSubresources,
                    access.imageLayout,
                    access.stages,
                    access.access,
                    access.imageLayout,
                    info.stages,
                    info.access,
                    SwvkAccessOp());
      } else {
        accessImageRegion(cmdBuffer,
                          *access.image,
                          vk::pickSubresourceLayers(access.imageSubresources, 0U),
                          access.imageOffset,
                          access.imageExtent,
                          access.imageLayout,
                          access.stages,
                          access.access,
                          access.imageLayout,
                          info.stages,
                          info.access,
                          SwvkAccessOp());
      }
    }
  }
}

void SwvkContext::syncResources(SwvkCmdBuffer cmdBuffer, AccessBatch batch, bool flushClears) {
  acquireResources(cmdBuffer, batch, flushClears);
  releaseResources(cmdBuffer, batch);
}

void SwvkContext::accessMemory(SwvkCmdBuffer         cmdBuffer,
                               VkPipelineStageFlags2 srcStages,
                               VkAccessFlags2        srcAccess,
                               VkPipelineStageFlags2 dstStages,
                               VkAccessFlags2        dstAccess) {
  getBarrierBatch(cmdBuffer).addMemoryBarrier(
    makeMemoryBarrier(srcStages, srcAccess, dstStages, dstAccess));
}

void SwvkContext::accessImage(SwvkCmdBuffer                  cmdBuffer,
                              const SwvkImage&               image,
                              const VkImageSubresourceRange& subresources,
                              VkImageLayout                  srcLayout,
                              VkPipelineStageFlags2          srcStages,
                              VkAccessFlags2                 srcAccess,
                              SwvkAccessOp                   accessOp) {
  accessImage(cmdBuffer,
              image,
              subresources,
              srcLayout,
              srcStages,
              srcAccess,
              image.info().layout,
              image.info().stages,
              image.info().access,
              accessOp);
}

void SwvkContext::accessImage(SwvkCmdBuffer         cmdBuffer,
                              const SwvkImageView&  imageView,
                              VkPipelineStageFlags2 srcStages,
                              VkAccessFlags2        srcAccess,
                              SwvkAccessOp          accessOp) {
  accessImage(cmdBuffer,
              *imageView.image(),
              imageView.imageSubresources(),
              imageView.image()->info().layout,
              srcStages,
              srcAccess,
              accessOp);
}

void SwvkContext::accessImage(SwvkCmdBuffer                  cmdBuffer,
                              const SwvkImage&               image,
                              const VkImageSubresourceRange& subresources,
                              VkImageLayout                  srcLayout,
                              VkPipelineStageFlags2          srcStages,
                              VkAccessFlags2                 srcAccess,
                              VkImageLayout                  dstLayout,
                              VkPipelineStageFlags2          dstStages,
                              VkAccessFlags2                 dstAccess,
                              SwvkAccessOp                   accessOp) {
  VkImageMemoryBarrier2 barrier = makeImageBarrier(image, subresources);
  barrier.srcStageMask          = srcStages;
  barrier.srcAccessMask         = srcAccess;
  barrier.dstStageMask          = dstStages;
  barrier.dstAccessMask         = dstAccess;
  barrier.oldLayout             = srcLayout;
  barrier.newLayout             = dstLayout;

  if ((subresources.aspectMask & kDepthStencilAspects) != 0U) {
    barrier.subresourceRange.aspectMask = image.formatInfo()->aspectMask;
  }

  getBarrierBatch(cmdBuffer).addImageBarrier(barrier);

  if (cmdBuffer != SwvkCmdBuffer::kExecBuffer) {
    return;
  }

  const bool bHasWrite = (srcAccess & vk::kAccessWriteMask) != 0U || srcLayout != dstLayout;
  const bool bHasRead  = (srcAccess & vk::kAccessReadMask) != 0U;

  // The layers of consecutive mip levels are only consecutive if these are all layers
  const bool bSingleRange =
    subresources.levelCount == 1U || subresources.layerCount == image.info().numLayers;

  const uint32t RangeCount    = bSingleRange ? 1U : subresources.levelCount;
  const uint32t LevelsInRange = bSingleRange ? subresources.levelCount : 1U;

  for (uint32t i = 0U; i < RangeCount; i++) {
    insertRange(m_barrier_tracker,
                makeAddressRange(image,
                                 subresources.baseMipLevel + i,
                                 LevelsInRange,
                                 subresources.baseArrayLayer,
                                 subresources.layerCount,
                                 accessOp),
                bHasWrite,
                bHasRead);
  }
}

void SwvkContext::accessImageRegion(SwvkCmdBuffer                   cmdBuffer,
                                    const SwvkImage&                image,
                                    const VkImageSubresourceLayers& subresources,
                                    VkOffset3D                      offset,
                                    VkExtent3D                      extent,
                                    VkImageLayout                   srcLayout,
                                    VkPipelineStageFlags2           srcStages,
                                    VkAccessFlags2                  srcAccess,
                                    VkImageLayout                   dstLayout,
                                    VkPipelineStageFlags2           dstStages,
                                    VkAccessFlags2                  dstAccess,
                                    SwvkAccessOp                    accessOp) {
  // If the image layout needs to change, access the entire image
  if (srcLayout != dstLayout) {
    accessImage(cmdBuffer,
                image,
                vk::makeSubresourceRange(subresources),
                srcLayout,
                srcStages,
                srcAccess,
                dstLayout,
                dstStages,
                dstAccess,
                accessOp);
    return;
  }

  // No layout transition, just emit a plain memory barrier
  accessMemory(cmdBuffer, srcStages, srcAccess, dstStages, dstAccess);

  if (cmdBuffer != SwvkCmdBuffer::kExecBuffer) {
    return;
  }

  const bool bHasWrite = (srcAccess & vk::kAccessWriteMask) != 0U;
  const bool bHasRead  = (srcAccess & vk::kAccessReadMask) != 0U;

  if (extent == image.mipLevelExtent(subresources.mipLevel)) {
    insertRange(m_barrier_tracker,
                makeAddressRange(image,
                                 subresources.mipLevel,
                                 1U,
                                 subresources.baseArrayLayer,
                                 subresources.layerCount,
                                 accessOp),
                bHasWrite,
                bHasRead);
  } else {
    for (uint32t i = 0U; i < subresources.layerCount; i++) {
      insertRange(
        m_barrier_tracker,
        makeAddressRange(
          image, subresources.mipLevel, subresources.baseArrayLayer + i, offset, extent, accessOp),
        bHasWrite,
        bHasRead);
    }
  }
}

void SwvkContext::accessImageTransfer(const SwvkImage&               image,
                                      const VkImageSubresourceRange& subresources,
                                      VkImageLayout                  srcLayout,
                                      VkPipelineStageFlags2          srcStages,
                                      VkAccessFlags2                 srcAccess) {
  VkImageMemoryBarrier2 barrier = makeImageBarrier(image, subresources);
  barrier.srcStageMask          = srcStages;
  barrier.srcAccessMask         = srcAccess;
  barrier.dstStageMask          = image.info().stages;
  barrier.dstAccessMask         = image.info().access;
  barrier.oldLayout             = srcLayout;
  barrier.newLayout             = image.info().layout;

  if (!m_device->hasDedicatedTransferQueue()) {
    m_sdma_barriers.addImageBarrier(barrier);
    return;
  }

  // The image changes its owner, which takes the same transition on both queues
  barrier.srcQueueFamilyIndex = m_device->queues().transfer.queueFamily;
  barrier.dstQueueFamilyIndex = m_device->queues().graphics.queueFamily;
  barrier.dstStageMask        = srcStages;
  barrier.dstAccessMask       = VK_ACCESS_2_NONE;
  m_sdma_barriers.addImageBarrier(barrier);

  barrier.srcAccessMask = VK_ACCESS_2_NONE;
  barrier.dstStageMask  = image.info().stages;
  barrier.dstAccessMask = image.info().access;
  m_init_acquires.addImageBarrier(barrier);
}

void SwvkContext::accessBuffer(SwvkCmdBuffer         cmdBuffer,
                               const SwvkBuffer&     buffer,
                               VkDeviceSize          offset,
                               VkDeviceSize          size,
                               VkPipelineStageFlags2 srcStages,
                               VkAccessFlags2        srcAccess,
                               SwvkAccessOp          accessOp) {
  if (size == 0U) [[unlikely]] {
    return;
  }

  accessMemory(cmdBuffer, srcStages, srcAccess, buffer.info().stages, buffer.info().access);

  if (cmdBuffer == SwvkCmdBuffer::kExecBuffer) {
    insertRange(m_barrier_tracker,
                makeAddressRange(buffer, offset, size, accessOp),
                (srcAccess & vk::kAccessWriteMask) != 0U,
                (srcAccess & vk::kAccessReadMask) != 0U);
  }
}

void SwvkContext::accessBuffer(SwvkCmdBuffer          cmdBuffer,
                               const SwvkBufferSlice& bufferSlice,
                               VkPipelineStageFlags2  srcStages,
                               VkAccessFlags2         srcAccess,
                               SwvkAccessOp           accessOp) {
  accessBuffer(cmdBuffer,
               *bufferSlice.buffer(),
               bufferSlice.offset(),
               bufferSlice.length(),
               srcStages,
               srcAccess,
               accessOp);
}

void SwvkContext::accessBuffer(SwvkCmdBuffer         cmdBuffer,
                               const SwvkBufferView& bufferView,
                               VkPipelineStageFlags2 srcStages,
                               VkAccessFlags2        srcAccess,
                               SwvkAccessOp          accessOp) {
  accessBuffer(cmdBuffer,
               *bufferView.buffer(),
               bufferView.info().offset,
               bufferView.info().size,
               srcStages,
               srcAccess,
               accessOp);
}

void SwvkContext::accessBufferTransfer(const SwvkBuffer&     buffer,
                                       VkPipelineStageFlags2 srcStages,
                                       VkAccessFlags2        srcAccess) {
  const SwvkBufferCreateInfo& info = buffer.info();

  if (m_device->hasDedicatedTransferQueue()) {
    // No queue ownership transfer necessary since buffers all use SHARING_MODE_CONCURRENT
    m_sdma_barriers.addMemoryBarrier(
      makeMemoryBarrier(srcStages, srcAccess, srcStages, VK_ACCESS_2_NONE));

    // The graphics queue waits for the uploads with a semaphore, which makes them visible to all
    // of its commands (see kWaitStages in cmdlist.cxx). Upstream has a barrier here as well, which
    // needs a command buffer of its own in nearly every submission. To begin one, Nvidia's driver
    // may have to wait for a lock that a present on another thread holds for up to a millisecond.
    // Semaphores do not include the host, though.
    if ((info.access & vk::kAccessHostMask) != 0U) {
      m_init_acquires.addMemoryBarrier(
        makeMemoryBarrier(srcStages, VK_ACCESS_2_NONE, info.stages, info.access));
    }
  } else {
    m_sdma_barriers.addMemoryBarrier(
      makeMemoryBarrier(srcStages, srcAccess, info.stages, info.access));
  }
}

void SwvkContext::flushBarriers() {
  m_exec_barriers.flush(m_cmd);
  m_barrier_tracker.clear();
}

auto SwvkContext::resourceHasAccess(const SwvkBuffer& buffer,
                                    VkDeviceSize      offset,
                                    VkDeviceSize      size,
                                    SwvkAccess        access,
                                    SwvkAccessOp      accessOp) const -> bool {
  return size
         != 0U
         && m_barrier_tracker.findRange(makeAddressRange(buffer, offset, size, accessOp), access);
}

auto SwvkContext::resourceHasAccess(const SwvkBufferView& bufferView,
                                    SwvkAccess            access,
                                    SwvkAccessOp          accessOp) const -> bool {
  return resourceHasAccess(
    *bufferView.buffer(), bufferView.info().offset, bufferView.info().size, access, accessOp);
}

auto SwvkContext::resourceHasAccess(const SwvkImage&               image,
                                    const VkImageSubresourceRange& subresources,
                                    SwvkAccess                     access,
                                    SwvkAccessOp                   accessOp) const -> bool {
  const auto HasAccess = [&](uint32t mipLevel, uint32t mipCount) -> bool {
    return m_barrier_tracker.findRange(
      makeAddressRange(
        image, mipLevel, mipCount, subresources.baseArrayLayer, subresources.layerCount, accessOp),
      access);
  };

  // Probe all subresources first, only check individual mip levels if there are overlaps and if we
  // are checking a subset of array layers of multiple mips
  const bool bDirty = HasAccess(subresources.baseMipLevel, subresources.levelCount);

  if (!bDirty
      || subresources.levelCount
      == 1U
      || subresources.layerCount
      == image.info().numLayers) {
    return bDirty;
  }

  for (uint32t i = 0U; i < subresources.levelCount; i++) {
    if (HasAccess(subresources.baseMipLevel + i, 1U)) {
      return true;
    }
  }

  return false;
}

auto SwvkContext::resourceHasAccess(const SwvkImage&                image,
                                    const VkImageSubresourceLayers& subresources,
                                    VkOffset3D                      offset,
                                    VkExtent3D                      extent,
                                    SwvkAccess                      access,
                                    SwvkAccessOp                    accessOp) const -> bool {
  // If there are multiple subresources, check whether any of them have been touched before checking
  // individual regions. If the given region covers the entire image, there is also no need to check
  // more granularly.
  const bool bFullSize = image.mipLevelExtent(subresources.mipLevel) == extent;

  if (subresources.layerCount > 1U || bFullSize) {
    const bool bDirty = m_barrier_tracker.findRange(makeAddressRange(image,
                                                                     subresources.mipLevel,
                                                                     1U,
                                                                     subresources.baseArrayLayer,
                                                                     subresources.layerCount,
                                                                     accessOp),
                                                    access);

    if (!bDirty || bFullSize) {
      return bDirty;
    }
  }

  // Check given image region in each subresource
  for (uint32t i = 0U; i < subresources.layerCount; i++) {
    const SwvkAddressRange Range = makeAddressRange(
      image, subresources.mipLevel, subresources.baseArrayLayer + i, offset, extent, accessOp);

    if (m_barrier_tracker.findRange(Range, access)) {
      return true;
    }
  }

  return false;
}

auto SwvkContext::resourceHasAccess(const SwvkImageView& imageView,
                                    SwvkAccess           access,
                                    SwvkAccessOp         accessOp) const -> bool {
  return resourceHasAccess(*imageView.image(), imageView.imageSubresources(), access, accessOp);
}

auto SwvkContext::getBarrierBatch(SwvkCmdBuffer cmdBuffer) noexcept -> SwvkBarrierBatch& {
  switch (cmdBuffer) {
    case SwvkCmdBuffer::kInitBuffer  : return m_init_barriers;
    case SwvkCmdBuffer::kInitBarriers: return m_init_acquires;
    case SwvkCmdBuffer::kSdmaBuffer  : return m_sdma_barriers;
    case SwvkCmdBuffer::kSdmaBarriers: return m_sdma_acquires;
    case SwvkCmdBuffer::kExecBuffer  :
    default                          : return m_exec_barriers;
  }
}

auto SwvkContext::prepareOutOfOrderTransfer(SwvkCmdBuffer cmdBuffer, AccessBatch batch)
  -> SwvkCmdBuffer {
  for (const SwvkResourceAccess& access : batch) {
    if (access.buffer != nullptr) {
      cmdBuffer = prepareOutOfOrderTransfer(
        cmdBuffer, *access.buffer, access.bufferOffset, access.bufferSize, accessKind(access));
    } else if (access.image != nullptr) {
      cmdBuffer = prepareOutOfOrderTransfer(
        cmdBuffer, *access.image, access.imageSubresources, access.discard, accessKind(access));
    }

    if (cmdBuffer == SwvkCmdBuffer::kExecBuffer) {
      break;
    }
  }

  return cmdBuffer;
}

auto SwvkContext::prepareOutOfOrderTransfer(SwvkCmdBuffer cmdBuffer,
                                            SwvkBuffer&   buffer,
                                            VkDeviceSize  offset,
                                            VkDeviceSize  size,
                                            SwvkAccess    access) -> SwvkCmdBuffer {
  // If the buffer hasn't been used in the previous submission, we're good. Force proper
  // synchronization, but allow for some overlap.
  if (cmdBuffer == SwvkCmdBuffer::kSdmaBuffer && buffer.getTrackId() < m_submit_last_id) {
    m_submit_wait_id = dakt::max(m_submit_wait_id, buffer.getTrackId());
    return cmdBuffer;
  }

  // Similarly, if we're reading from a buffer that cannot be written by the GPU, we can also safely
  // perform the transfer op on any command buffer
  if (access == SwvkAccess::kRead && (buffer.info().access & vk::kAccessWriteMask) == 0U) {
    return cmdBuffer;
  }

  // Otherwise, our only option is to discard, which we can only do if we're writing the full
  // buffer. Therefore, the resource being read should always be checked first so that unnecessary
  // discards are avoided.
  const bool bCanDiscard = access
                           == SwvkAccess::kWrite
                           && offset
                           == 0U
                           && size
                           == buffer.info().size
                           && buffer.canRelocate();

  if (!bCanDiscard && cmdBuffer == SwvkCmdBuffer::kSdmaBuffer) {
    cmdBuffer = SwvkCmdBuffer::kInitBuffer;
  }

  // If the resource hasn't been used in the current command buffer yet or if both uses are reads,
  // we can at least use this buffer in init commands
  if (cmdBuffer < SwvkCmdBuffer::kSdmaBuffer && !buffer.isTracked(m_tracking_id, access)) {
    return cmdBuffer;
  }

  // Buffer is in use, now we *really* need to discard
  if (!bCanDiscard) {
    return SwvkCmdBuffer::kExecBuffer;
  }

  // Ignore large buffers to keep memory overhead in check. Use a higher threshold when a render
  // pass is active to avoid interrupting it. Also ignore the limit on SDMA since making large
  // uploads asynchronous should be highly beneficial.
  if (cmdBuffer < SwvkCmdBuffer::kSdmaBuffer) {
    const VkDeviceSize Threshold =
      m_flags.test(SwvkContextFlag::kGpRenderPassActive) ? kMaxDiscardSizeInRp : kMaxDiscardSize;

    if (size > Threshold) {
      return SwvkCmdBuffer::kExecBuffer;
    }
  }

  // Actually allocate and assign new backing storage. Without memory for it the buffer keeps its
  // storage and the transfer is done in order; upstream passes on the null allocation and crashes.
  auto storage = buffer.allocateStorage();

  if (storage == nullptr) {
    return SwvkCmdBuffer::kExecBuffer;
  }

  invalidateBuffer(Rc<SwvkBuffer>(&buffer), dakt::move(storage));
  return cmdBuffer;
}

auto SwvkContext::prepareOutOfOrderTransfer(SwvkCmdBuffer                  cmdBuffer,
                                            const SwvkImage&               image,
                                            const VkImageSubresourceRange& subresources,
                                            bool                           discard,
                                            SwvkAccess access) -> SwvkCmdBuffer {
  // Reject any images that use non-default image layouts since per-subresource layout tracking
  // relies on proper ordering
  if (!image.hasUnifiedLayout()) [[unlikely]] {
    return SwvkCmdBuffer::kExecBuffer;
  }

  // Ensure correct order of operations in case the image is a render target and is either currently
  // bound for rendering or has any pending clears or resolves
  if ((image.info().usage & kAttachmentUsage)
      != 0U
      && (findOverlappingDeferredClear(image, subresources)
          != nullptr
          || findOverlappingDeferredResolve(image, subresources)
          != nullptr
          || (m_flags.test(SwvkContextFlag::kGpRenderPassActive)
              && isBoundAsRenderTarget(image, subresources)))) {
    return SwvkCmdBuffer::kExecBuffer;
  }

  // Ignore images with more than one subresource since we'll usually see multiple uploads back to
  // back
  if (image.formatInfo()->aspectMask
      != VK_IMAGE_ASPECT_COLOR_BIT
      || image.info().numLayers
      > 1U
      || image.info().mipLevels
      > 1U) {
    return SwvkCmdBuffer::kExecBuffer;
  }

  // For SDMA copies, we need to verify a few things to make sure that the image can actually be
  // written on the transfer queue
  if (cmdBuffer == SwvkCmdBuffer::kSdmaBuffer) {
    // We can't do anything clever w.r.t. ownership transfers, so only allow SDMA copies to happen
    // if we discard the entire image. If it hasn't been used in the previous submission, simply
    // synchronize queues and perform the upload. Don't attempt to discard images because emitting
    // the initial transition would get weird.
    if (discard
        && m_device->features().khrMaintenance11.maintenance11
        != VK_FALSE
        && image.getTrackId()
        < m_submit_last_id) {
      m_submit_wait_id = dakt::max(m_submit_wait_id, image.getTrackId());
      return cmdBuffer;
    }

    // Fall back to regular out-of-order command buffer
    cmdBuffer = SwvkCmdBuffer::kInitBuffer;
  }

  // If the image hasn't been used yet or all uses are reads, we can use it in the init command
  // buffer. Treat discards as a write since we will reinitialize the image.
  return image.isTracked(m_tracking_id, discard ? SwvkAccess::kWrite : access)
           ? SwvkCmdBuffer::kExecBuffer
           : cmdBuffer;
}

auto SwvkContext::prepareOutOfOrderTransition(const SwvkImage& image) const noexcept -> bool {
  return !image.isTracked(m_tracking_id, SwvkAccess::kWrite);
}

DAKTLIB_END_NAMESPACE_SWVK
