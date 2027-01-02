/// @file cmdlist.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Command buffers that rendering commands are recorded into, and their submission
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_CMDLIST_HXX
#define SWVK_SWTOR_VK_CMDLIST_HXX

#include <core/config>

#include <array>
#include <concepts>
#include <cstddef>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/signal.hxx>
#include <swtor-vk/stats.hxx>
#include <sync/signal.hxx>
#include <util/small_vector.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkCheckpointBuffer;
class SwvkDevice;

/// @brief Immediate descriptor write
///
/// Takes descriptor info either from an existing view descriptor or from a buffer range.
struct SwvkDescriptorWrite {
    /// Actual descriptor type
    VkDescriptorType descriptorType  = VK_DESCRIPTOR_TYPE_MAX_ENUM;
    /// Pointer to view descriptor. Used for all image descriptors as well as texel buffer
    /// descriptors. If null, a null descriptor of the corresponding type will be created.
    const SwvkDescriptor* descriptor = nullptr;
    /// Buffer info, used for storage and uniform buffers. May be used to build a null descriptor.
    SwvkResourceBufferInfo buffer;
};

/// @brief Timeline semaphore pair, one semaphore for each queue
struct SwvkTimelineSemaphores {
    VkSemaphore graphics = VK_NULL_HANDLE;
    VkSemaphore transfer = VK_NULL_HANDLE;
};

/// @brief Timeline semaphore values
struct SwvkTimelineSemaphoreValues {
    uint64t graphics = 0U;
    uint64t transfer = 0U;
};

/// @brief The command buffers of a command list
///
/// The order matters: everything from @c kSdmaBuffer on goes to the transfer queue.
enum class SwvkCmdBuffer : uint8t {
  kExecBuffer   = 0U, ///< Regular commands, in the order they are recorded
  kInitBuffer   = 1U, ///< Initialization, executed before the regular commands
  kInitBarriers = 2U, ///< Barriers that are executed before the initialization
  kSdmaBuffer   = 3U, ///< Uploads on the transfer queue, executed first
  kSdmaBarriers = 4U, ///< Barriers that are executed before the uploads
};

/// @brief Number of @ref SwvkCmdBuffer values
inline constexpr usize kCmdBufferCount = 5U;

/// @brief Queue command submission
///
/// Convenience class that holds data for a single command submission, which can then easily be
/// executed.
class SwvkCommandSubmission {

  public:
    /// @brief Adds a semaphore to wait on
    /// @param semaphore The semaphore
    /// @param value Semaphore value
    /// @param stageMask Stages to block
    void waitSemaphore(VkSemaphore semaphore, uint64t value, VkPipelineStageFlags2 stageMask);

    /// @brief Adds a semaphore to signal
    /// @param semaphore The semaphore
    /// @param value Semaphore value
    /// @param stageMask Stages to signal on
    void signalSemaphore(VkSemaphore semaphore, uint64t value, VkPipelineStageFlags2 stageMask);

    /// @brief Adds a command buffer to execute
    /// @param commandBuffer The command buffer
    void executeCommandBuffer(VkCommandBuffer commandBuffer);

    /// @brief Executes submission and resets object
    ///
    /// Does nothing if the submission is empty. The caller has to lock the queue.
    /// @param device The device
    /// @param queue Queue to submit to
    /// @returns Submission return value
    [[nodiscard]] auto submit(const SwvkDevice* device, VkQueue queue) -> VkResult;

    /// @brief Resets object
    void reset() noexcept;

    /// @brief Checks whether the submission is empty
    /// @returns @c true if there are no command buffers or semaphores.
    [[nodiscard]] auto isEmpty() const noexcept -> bool;

  private:
    /// Number of entries of each kind stored without a heap allocation
    static constexpr usize                                   kEmbeddedEntries = 4U;

    SmallVector<VkSemaphoreSubmitInfo, kEmbeddedEntries>     m_semaphore_waits;
    SmallVector<VkSemaphoreSubmitInfo, kEmbeddedEntries>     m_semaphore_signals;
    SmallVector<VkCommandBufferSubmitInfo, kEmbeddedEntries> m_command_buffers;
};

/// @brief Command submission info
///
/// Stores a set of command buffers, and whether those that always exist were actually used.
struct SwvkCommandSubmissionInfo {
    /// Whether the execution command buffer has any commands
    bool execCommands                                        = false;
    /// Whether the transfer queue has to wait for this submission
    bool syncSdma                                            = false;

    /// Indexed by @ref SwvkCmdBuffer. Null if a command buffer is not used.
    dakt::array<VkCommandBuffer, kCmdBufferCount> cmdBuffers = {};
};

/// @brief Command pool
///
/// Simple command pool abstraction that allows us to easily obtain command buffers.
class SwvkCommandPool : public RcObject {

  public:
    /// @param device The device
    /// @param queueFamily Target queue family
    /// @throws SwvkError if the pool cannot be created
    SwvkCommandPool(SwvkDevice* device, uint32t queueFamily);

    ~SwvkCommandPool();

    SwvkCommandPool(const SwvkCommandPool&)                    = delete;
    SwvkCommandPool(SwvkCommandPool&&)                         = delete;
    auto operator=(const SwvkCommandPool&) -> SwvkCommandPool& = delete;
    auto operator=(SwvkCommandPool&&) -> SwvkCommandPool&      = delete;

    /// @brief Retrieves or allocates a command buffer
    /// @param type Command buffer type
    /// @returns New command buffer in begun state
    /// @throws SwvkError if there is none
    [[nodiscard]] auto getCommandBuffer(SwvkCmdBuffer type) -> VkCommandBuffer;

    /// @brief Retrieves or allocates secondary command buffer
    /// @param inheritanceInfo Inheritance info
    /// @returns New command buffer in begun state
    /// @throws SwvkError if there is none
    [[nodiscard]] auto
    getSecondaryCommandBuffer(const VkCommandBufferInheritanceInfo& inheritanceInfo)
      -> VkCommandBuffer;

    /// @brief Resets command pool and all command buffers
    /// @throws SwvkError if the pool cannot be reset
    void reset();

  private:
    /// Command buffers of one level. Those before @c next are in use.
    struct BufferList {
        dakt::vector<VkCommandBuffer> buffers;
        usize                         next = 0U;
    };

    SwvkDevice*   m_device       = nullptr;

    VkCommandPool m_command_pool = VK_NULL_HANDLE;

    BufferList    m_primary;
    BufferList    m_secondary;

    /// @returns The next free command buffer of a list. Allocates one if there is none.
    [[nodiscard]] auto nextBuffer(BufferList& list, VkCommandBufferLevel level) -> VkCommandBuffer;
};

/// @brief Command list
///
/// Stores a command buffer that a context can use to record Vulkan commands. The command list
/// shall also reference the resources used by the recorded commands for automatic lifetime
/// tracking. When the command list has completed execution, resources that are no longer used may
/// get destroyed.
///
/// The life of a list: @ref init, @ref setTrackingId and @ref setDescriptorPool or
/// @ref setDescriptorHeap, commands, @ref finalize, @ref submit, and once the GPU is done
/// @ref notifyObjects and @ref reset. Then it can be used again. Only one thread at a time may
/// use it.
///
/// Commands that take a @ref SwvkCmdBuffer go into that command buffer, all others into the
/// execution command buffer.
class SwvkCommandList : public RcObject {

  public:
    /// @throws SwvkError if a command pool cannot be created
    explicit SwvkCommandList(SwvkDevice* device);

    ~SwvkCommandList();

    SwvkCommandList(const SwvkCommandList&)                    = delete;
    SwvkCommandList(SwvkCommandList&&)                         = delete;
    auto operator=(const SwvkCommandList&) -> SwvkCommandList& = delete;
    auto operator=(SwvkCommandList&&) -> SwvkCommandList&      = delete;

    /// @brief Submits command list
    ///
    /// The caller has to lock the device queues, and must not call this again after an error.
    /// @param semaphores Timeline semaphore pair
    /// @param timelines Timeline semaphore values, which are those of the last submission. Set to
    ///        the values that are reached once the GPU has completed the command list.
    /// @returns Submission status
    [[nodiscard]] auto submit(const SwvkTimelineSemaphores& semaphores,
                              SwvkTimelineSemaphoreValues&  timelines) -> VkResult;

    /// @brief Stat counters
    ///
    /// Retrieves some info about per-command list statistics, such as the number of draw calls or
    /// the number of pipelines compiled.
    /// @returns Reference to stat counters
    [[nodiscard]] auto statCounters() noexcept -> SwvkStatCounters& { return m_stat_counters; }

    /// @brief Increments a stat counter value
    /// @param ctr The counter to increment
    /// @param val The value to add
    void addStatCtr(SwvkStatCounter ctr, uint64t val) noexcept { m_stat_counters.addCtr(ctr, val); }

    /// @brief Initializes command buffers
    ///
    /// Prepares command list for command recording.
    void init();

    /// @brief Ends recording
    ///
    /// Ends command buffer recording, making the command list ready for submission.
    void finalize();

    /// @brief Interrupts recording
    ///
    /// Begins a new set of command buffers while adding the current set to the submission list.
    /// This can be useful to split the command list into multiple submissions. Does nothing if
    /// there are no commands yet.
    void next();

    /// @brief Tracks an object
    ///
    /// Keeps the object alive until the command list finishes execution on the GPU.
    /// @param object Object to track
    template <typename T>
      requires(!dakt::same_as<T, SwvkSampler>)
    void track(Rc<T> object) {
      m_object_tracker.track(dakt::move(object));
    }

    /// @brief Tracks a sampler object
    ///
    /// Special code path that uses the tracking ID to ensure samplers only get tracked once per
    /// submission. This is useful since sampler objects are processed much the same way as
    /// resources.
    /// @param sampler Sampler object
    void track(const Rc<SwvkSampler>& sampler) {
      if (sampler->trackId(m_tracking_id)) {
        m_object_tracker.track(Rc<SwvkSampler>(sampler));
      }
    }

    /// @copydoc track(const Rc<SwvkSampler>&)
    void track(Rc<SwvkSampler>&& sampler) {
      if (sampler->trackId(m_tracking_id)) {
        m_object_tracker.track(dakt::move(sampler));
      }
    }

    /// @brief Tracks a resource with access mode
    ///
    /// Keeps the object alive and tracks resource access for the purpose of CPU access
    /// synchronization. The different overloads try to reduce atomic operations.
    /// @tparam T Resource type derived from @ref SwvkPagedResource
    /// @param object Object to track
    /// @param access Resource access mode
    template <typename T> void track(Rc<T>&& object, SwvkAccess access) {
      if (object->trackId(m_tracking_id, access)) {
        trackResource(m_object_tracker, dakt::move(object), access);
      }
    }

    /// @copydoc track(Rc<T>&&, SwvkAccess)
    template <typename T> void track(const Rc<T>& object, SwvkAccess access) {
      track(object.ptr(), access);
    }

    /// @copydoc track(Rc<T>&&, SwvkAccess)
    template <typename T> void track(T* object, SwvkAccess access) {
      if (object->trackId(m_tracking_id, access)) {
        trackResource(m_object_tracker, object, access);
      }
    }

    /// @brief Tracks a graphics pipeline
    ///
    /// Acquires the pipeline now and releases it when the command list is reset.
    /// @param pipeline Pipeline
    void trackGraphicsPipeline(SwvkGraphicsPipeline* pipeline) {
      pipeline->acquirePipeline();
      m_pipelines.push_back(pipeline);
    }

    /// @brief Queues signal
    ///
    /// The signal will be notified once the command buffer has finished executing on the GPU.
    /// @param signal The signal
    /// @param value Signal value
    void queueSignal(const Rc<sync::Signal>& signal, uint64t value) {
      m_signal_tracker.add(signal, value);
    }

    /// @brief Notifies resources and signals
    void notifyObjects() {
      m_object_tracker.clear();
      m_signal_tracker.notify();
    }

    /// @brief Waits for fence
    /// @param fence Fence to wait on
    /// @param value Value to wait for
    void waitFence(const Rc<SwvkFence>& fence, uint64t value) {
      if (fence->getValue() < value) {
        m_wait_semaphores.emplace_back(fence, value);
      }
    }

    /// @brief Signals fence
    /// @param fence Fence to signal
    /// @param value Value to signal to
    void signalFence(const Rc<SwvkFence>& fence, uint64t value) {
      m_signal_semaphores.emplace_back(fence, value);
    }

    /// @brief Sets WSI semaphores to synchronize with
    ///
    /// The given semaphores must be binary semaphores. The fence is not used.
    /// @param wsiSemaphores Pair of WSI semaphores
    void setWsiSemaphores(const PresenterSync& wsiSemaphores) noexcept {
      m_wsi_semaphores = wsiSemaphores;
    }

    /// @brief Sets flag to stall transfer queue
    ///
    /// If set, the current submission will submit a semaphore wait to the transfer queue in order
    /// to stall subsequent submissions. Necessary in case of resource relocations.
    void setSubmissionBarrier() noexcept { m_cmd.syncSdma = true; }

    /// @brief Resets the command list
    ///
    /// Resets the internal command buffer of the command list and marks all tracked resources as
    /// unused. When submitting the command list to the device, this method will be called once the
    /// command list completes execution.
    void reset();

    /// @brief Tries to allocate and bind an empty descriptor range
    ///
    /// This will fail if the base address of the allocated range changes while a secondary command
    /// buffer is currently active. In that case, the secondary command buffer @e must be ended
    /// first.
    /// @returns @c true if a new range was successfully allocated and bound.
    auto createDescriptorRange() -> bool;

    /// @brief Checks whether current descriptor range can service an allocation
    /// @param layout The pipeline layout
    /// @returns @c true if the current descriptor range has enough space to allocate all descriptor
    ///          sets in the given pipeline layout.
    [[nodiscard]] auto canAllocateDescriptors(const SwvkPipelineLayout* layout) const noexcept
      -> bool {
      return m_descriptor_range
             != nullptr
             && m_descriptor_range->testAllocation(layout->getDescriptorMemorySize());
    }

    /// @brief Allocates descriptor memory for a given layout
    ///
    /// The caller @e must ensure that enough space is available in the current descriptor range by
    /// calling @ref canAllocateDescriptors, and allocate a new descriptor range if necessary.
    /// @param layout Descriptor set layout
    /// @returns Allocated descriptor heap range
    [[nodiscard]] auto allocateDescriptors(const SwvkDescriptorSetLayout* layout) const noexcept
      -> SwvkResourceBufferInfo {
      return m_descriptor_range->alloc(layout->getMemorySize());
    }

    /// @brief Allocates storage for spec constant data
    ///
    /// The same restrictions as for @ref allocateDescriptors apply.
    /// @param layout Pipeline layout
    /// @returns Allocated descriptor heap range
    [[nodiscard]] auto allocateSpecData(const SwvkPipelineLayout* layout) const noexcept
      -> SwvkResourceBufferInfo {
      return m_descriptor_range->alloc(layout->getSpecDataMemorySize());
    }

    /// @brief Sets resources and push constants
    ///
    /// Allocates and writes a descriptor set and sets push constant data all in one go. This
    /// method is primarily intended to be used with meta pipelines and external rendering.
    ///
    /// If @p descriptors is empty, no descriptors will be updated, and the currently bound set must
    /// be layout-compatible with the pipeline. Similarly, when @p pushData is empty, no push
    /// constant data will be updated. This behavior is useful when doing back-to-back draws with
    /// the same pipeline.
    /// @param cmdBuffer Target command buffer
    /// @param layout Pipeline layout. Must only have one single non-empty descriptor set at
    ///        index 0.
    /// @param descriptors One entry for each descriptor of the set
    /// @param pushData Push constant data
    void bindResources(SwvkCmdBuffer                         cmdBuffer,
                       const SwvkPipelineLayout*             layout,
                       dakt::span<const SwvkDescriptorWrite> descriptors,
                       dakt::span<const dakt::byte>          pushData);

    /// @brief Begins a secondary command buffer
    ///
    /// All subsequent commands targeted at the execution command buffer will be recorded into a
    /// secondary command buffer instead until @ref endSecondaryCommandBuffer is called.
    /// @param inheritanceInfo Command buffer inheritance info
    void beginSecondaryCommandBuffer(VkCommandBufferInheritanceInfo inheritanceInfo);

    /// @brief Ends secondary command buffer
    ///
    /// Ends current secondary command buffer so that subsequent execution commands will be recorded
    /// into the primary command buffer again. The secondary command buffer can be executed manually
    /// with @ref cmdExecuteCommands.
    /// @returns Command buffer handle
    [[nodiscard]] auto endSecondaryCommandBuffer() -> VkCommandBuffer;

    /// @brief Records secondary command buffers into primary
    /// @param commandBuffers Command buffer handles
    void cmdExecuteCommands(dakt::span<const VkCommandBuffer> commandBuffers);

    void updateDescriptorSets(dakt::span<const VkWriteDescriptorSet> writes) {
      m_vkd->vkUpdateDescriptorSets(
        m_vkd->device(), static_cast<uint32t>(writes.size()), writes.data(), 0U, nullptr);
    }

    void updateDescriptorSetWithTemplate(VkDescriptorSet            descriptorSet,
                                         VkDescriptorUpdateTemplate descriptorTemplate,
                                         const void*                data) {
      m_vkd->vkUpdateDescriptorSetWithTemplate(
        m_vkd->device(), descriptorSet, descriptorTemplate, data);
    }

    void cmdBeginQuery(VkQueryPool queryPool, uint32t query, VkQueryControlFlags flags) {
      m_cmd.execCommands = true;
      m_vkd->vkCmdBeginQuery(getCmdBuffer(), queryPool, query, flags);
    }

    void cmdBeginRendering(SwvkCmdBuffer cmdBuffer, const VkRenderingInfo& renderingInfo) {
      debugMarker(cmdBuffer, "BeginRendering");
      markUsed(cmdBuffer);
      m_vkd->vkCmdBeginRendering(getCmdBuffer(cmdBuffer), &renderingInfo);
    }

    void cmdBindDescriptorSets(SwvkCmdBuffer cmdBuffer, const VkBindDescriptorSetsInfo& info) {
      m_vkd->vkCmdBindDescriptorSets2KHR(getCmdBuffer(cmdBuffer), &info);
    }

    void cmdSetDescriptorBufferOffsetsEXT(SwvkCmdBuffer                              cmdBuffer,
                                          const VkSetDescriptorBufferOffsetsInfoEXT& info) {
      m_vkd->vkCmdSetDescriptorBufferOffsets2EXT(getCmdBuffer(cmdBuffer), &info);
    }

    void cmdBindIndexBuffer2(VkBuffer     buffer,
                             VkDeviceSize offset,
                             VkDeviceSize size,
                             VkIndexType  indexType) {
      m_vkd->vkCmdBindIndexBuffer2KHR(getCmdBuffer(), buffer, offset, size, indexType);
    }

    void cmdBindPipeline(SwvkCmdBuffer       cmdBuffer,
                         VkPipelineBindPoint pipelineBindPoint,
                         VkPipeline          pipeline) {
      m_vkd->vkCmdBindPipeline(getCmdBuffer(cmdBuffer), pipelineBindPoint, pipeline);
    }

    /// @param firstBinding Index of the first binding
    /// @param buffers Vertex buffers
    /// @param offsets Offset into each buffer, as many as there are buffers
    /// @param sizes Size of each bound range, or empty to bind up to the end of each buffer
    /// @param strides Stride of each binding, or empty if strides are not dynamic
    void cmdBindVertexBuffers(uint32t                        firstBinding,
                              dakt::span<const VkBuffer>     buffers,
                              dakt::span<const VkDeviceSize> offsets,
                              dakt::span<const VkDeviceSize> sizes,
                              dakt::span<const VkDeviceSize> strides) {
      m_vkd->vkCmdBindVertexBuffers2(getCmdBuffer(),
                                     firstBinding,
                                     static_cast<uint32t>(buffers.size()),
                                     buffers.data(),
                                     offsets.data(),
                                     sizes.empty() ? nullptr : sizes.data(),
                                     strides.empty() ? nullptr : strides.data());
    }

    void cmdBlitImage(const VkBlitImageInfo2& blitInfo) {
      debugMarker(SwvkCmdBuffer::kExecBuffer, "BlitImage");
      m_cmd.execCommands = true;
      m_vkd->vkCmdBlitImage2(getCmdBuffer(), &blitInfo);
    }

    void cmdClearAttachments(SwvkCmdBuffer                       cmdBuffer,
                             dakt::span<const VkClearAttachment> attachments,
                             dakt::span<const VkClearRect>       rects) {
      debugMarker(cmdBuffer, "ClearAttachments");
      m_vkd->vkCmdClearAttachments(getCmdBuffer(cmdBuffer),
                                   static_cast<uint32t>(attachments.size()),
                                   attachments.data(),
                                   static_cast<uint32t>(rects.size()),
                                   rects.data());
    }

    void cmdClearColorImage(SwvkCmdBuffer                             cmdBuffer,
                            VkImage                                   image,
                            VkImageLayout                             imageLayout,
                            const VkClearColorValue&                  color,
                            dakt::span<const VkImageSubresourceRange> ranges) {
      debugMarker(cmdBuffer, "ClearColorImage");
      markUsed(cmdBuffer);
      m_vkd->vkCmdClearColorImage(getCmdBuffer(cmdBuffer),
                                  image,
                                  imageLayout,
                                  &color,
                                  static_cast<uint32t>(ranges.size()),
                                  ranges.data());
    }

    void cmdClearDepthStencilImage(SwvkCmdBuffer                             cmdBuffer,
                                   VkImage                                   image,
                                   VkImageLayout                             imageLayout,
                                   const VkClearDepthStencilValue&           depthStencil,
                                   dakt::span<const VkImageSubresourceRange> ranges) {
      debugMarker(cmdBuffer, "ClearDepthStencilImage");
      markUsed(cmdBuffer);
      m_vkd->vkCmdClearDepthStencilImage(getCmdBuffer(cmdBuffer),
                                         image,
                                         imageLayout,
                                         &depthStencil,
                                         static_cast<uint32t>(ranges.size()),
                                         ranges.data());
    }

    void cmdCopyBuffer(SwvkCmdBuffer cmdBuffer, const VkCopyBufferInfo2& copyInfo) {
      debugMarker(cmdBuffer, "CopyBuffer");
      markUsed(cmdBuffer);
      m_vkd->vkCmdCopyBuffer2(getCmdBuffer(cmdBuffer), &copyInfo);
    }

    void cmdCopyBufferToImage(SwvkCmdBuffer cmdBuffer, const VkCopyBufferToImageInfo2& copyInfo) {
      debugMarker(cmdBuffer, "CopyBufferToImage");
      markUsed(cmdBuffer);
      m_vkd->vkCmdCopyBufferToImage2(getCmdBuffer(cmdBuffer), &copyInfo);
    }

    void cmdCopyImage(SwvkCmdBuffer cmdBuffer, const VkCopyImageInfo2& copyInfo) {
      debugMarker(cmdBuffer, "CopyImage");
      markUsed(cmdBuffer);
      m_vkd->vkCmdCopyImage2(getCmdBuffer(cmdBuffer), &copyInfo);
    }

    void cmdCopyImageToBuffer(SwvkCmdBuffer cmdBuffer, const VkCopyImageToBufferInfo2& copyInfo) {
      debugMarker(cmdBuffer, "CopyImageToBuffer");
      markUsed(cmdBuffer);
      m_vkd->vkCmdCopyImageToBuffer2(getCmdBuffer(cmdBuffer), &copyInfo);
    }

    void cmdCopyQueryPoolResults(SwvkCmdBuffer      cmdBuffer,
                                 VkQueryPool        queryPool,
                                 uint32t            firstQuery,
                                 uint32t            queryCount,
                                 VkBuffer           dstBuffer,
                                 VkDeviceSize       dstOffset,
                                 VkDeviceSize       stride,
                                 VkQueryResultFlags flags) {
      markUsed(cmdBuffer);
      m_vkd->vkCmdCopyQueryPoolResults(getCmdBuffer(cmdBuffer),
                                       queryPool,
                                       firstQuery,
                                       queryCount,
                                       dstBuffer,
                                       dstOffset,
                                       stride,
                                       flags);
    }

    void cmdDispatch(SwvkCmdBuffer cmdBuffer, uint32t x, uint32t y, uint32t z) {
      if (m_checkpoints != nullptr) [[unlikely]] {
        debugDispatch(cmdBuffer, "Dispatch", {.width = x, .height = y, .depth = z});
      }

      markUsed(cmdBuffer);
      m_vkd->vkCmdDispatch(getCmdBuffer(cmdBuffer), x, y, z);
    }

    void cmdDispatchIndirect(SwvkCmdBuffer cmdBuffer, VkBuffer buffer, VkDeviceSize offset) {
      debugMarker(cmdBuffer, "DispatchIndirect");
      markUsed(cmdBuffer);
      m_vkd->vkCmdDispatchIndirect(getCmdBuffer(cmdBuffer), buffer, offset);
    }

    void cmdDraw(uint32t vertexCount,
                 uint32t instanceCount,
                 uint32t firstVertex,
                 uint32t firstInstance) {
      if (m_checkpoints != nullptr) [[unlikely]] {
        debugDraw(SwvkCmdBuffer::kExecBuffer, "Draw", vertexCount, instanceCount);
      }

      m_vkd->vkCmdDraw(getCmdBuffer(), vertexCount, instanceCount, firstVertex, firstInstance);
    }

    void cmdDrawMulti(dakt::span<const VkMultiDrawInfoEXT> drawInfos,
                      uint32t                              instanceCount,
                      uint32t                              firstInstance) {
      const auto DrawCount = static_cast<uint32t>(drawInfos.size());

      if (m_checkpoints != nullptr) [[unlikely]] {
        debugDrawMulti(SwvkCmdBuffer::kExecBuffer, "DrawMulti", DrawCount);
      }

      m_vkd->vkCmdDrawMultiEXT(getCmdBuffer(),
                               DrawCount,
                               drawInfos.data(),
                               instanceCount,
                               firstInstance,
                               sizeof(VkMultiDrawInfoEXT));
    }

    void cmdDrawIndirect(VkBuffer buffer, VkDeviceSize offset, uint32t drawCount, uint32t stride) {
      if (m_checkpoints != nullptr) [[unlikely]] {
        debugDraw(SwvkCmdBuffer::kExecBuffer, "DrawIndirect", drawCount, stride);
      }

      m_vkd->vkCmdDrawIndirect(getCmdBuffer(), buffer, offset, drawCount, stride);
    }

    void cmdDrawIndirectCount(VkBuffer     buffer,
                              VkDeviceSize offset,
                              VkBuffer     countBuffer,
                              VkDeviceSize countOffset,
                              uint32t      maxDrawCount,
                              uint32t      stride) {
      if (m_checkpoints != nullptr) [[unlikely]] {
        debugDraw(SwvkCmdBuffer::kExecBuffer, "DrawIndirectCount", maxDrawCount, stride);
      }

      m_vkd->vkCmdDrawIndirectCount(
        getCmdBuffer(), buffer, offset, countBuffer, countOffset, maxDrawCount, stride);
    }

    void cmdDrawIndexed(uint32t indexCount,
                        uint32t instanceCount,
                        uint32t firstIndex,
                        int32t  vertexOffset,
                        uint32t firstInstance) {
      if (m_checkpoints != nullptr) [[unlikely]] {
        debugDraw(SwvkCmdBuffer::kExecBuffer, "DrawIndexed", indexCount, instanceCount);
      }

      m_vkd->vkCmdDrawIndexed(
        getCmdBuffer(), indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
    }

    void cmdDrawMultiIndexed(dakt::span<const VkMultiDrawIndexedInfoEXT> drawInfos,
                             uint32t                                     instanceCount,
                             uint32t                                     firstInstance) {
      const auto DrawCount = static_cast<uint32t>(drawInfos.size());

      if (m_checkpoints != nullptr) [[unlikely]] {
        debugDrawMulti(SwvkCmdBuffer::kExecBuffer, "DrawMultiIndexed", DrawCount);
      }

      m_vkd->vkCmdDrawMultiIndexedEXT(getCmdBuffer(),
                                      DrawCount,
                                      drawInfos.data(),
                                      instanceCount,
                                      firstInstance,
                                      sizeof(VkMultiDrawIndexedInfoEXT),
                                      nullptr);
    }

    void cmdDrawIndexedIndirect(VkBuffer     buffer,
                                VkDeviceSize offset,
                                uint32t      drawCount,
                                uint32t      stride) {
      if (m_checkpoints != nullptr) [[unlikely]] {
        debugDraw(SwvkCmdBuffer::kExecBuffer, "DrawIndexedIndirect", drawCount, stride);
      }

      m_vkd->vkCmdDrawIndexedIndirect(getCmdBuffer(), buffer, offset, drawCount, stride);
    }

    void cmdDrawIndexedIndirectCount(VkBuffer     buffer,
                                     VkDeviceSize offset,
                                     VkBuffer     countBuffer,
                                     VkDeviceSize countOffset,
                                     uint32t      maxDrawCount,
                                     uint32t      stride) {
      if (m_checkpoints != nullptr) [[unlikely]] {
        debugDraw(SwvkCmdBuffer::kExecBuffer, "DrawIndexedIndirectCount", maxDrawCount, stride);
      }

      m_vkd->vkCmdDrawIndexedIndirectCount(
        getCmdBuffer(), buffer, offset, countBuffer, countOffset, maxDrawCount, stride);
    }

    void cmdEndQuery(VkQueryPool queryPool, uint32t query) {
      m_vkd->vkCmdEndQuery(getCmdBuffer(), queryPool, query);
    }

    void cmdEndRendering(SwvkCmdBuffer cmdBuffer) {
      debugMarker(cmdBuffer, "EndRendering");
      m_vkd->vkCmdEndRendering(getCmdBuffer(cmdBuffer));
    }

    void cmdFillBuffer(SwvkCmdBuffer cmdBuffer,
                       VkBuffer      dstBuffer,
                       VkDeviceSize  dstOffset,
                       VkDeviceSize  size,
                       uint32t       data) {
      debugMarker(cmdBuffer, "FillBuffer");
      markUsed(cmdBuffer);
      m_vkd->vkCmdFillBuffer(getCmdBuffer(cmdBuffer), dstBuffer, dstOffset, size, data);
    }

    void cmdPipelineBarrier(SwvkCmdBuffer cmdBuffer, const VkDependencyInfo& dependencyInfo) {
      if (m_checkpoints != nullptr) [[unlikely]] {
        debugBarrier(cmdBuffer, dependencyInfo);
      }

      markUsed(cmdBuffer);
      m_stat_counters.addCtr(SwvkStatCounter::kCmdBarrierCount, 1U);
      m_vkd->vkCmdPipelineBarrier2(getCmdBuffer(cmdBuffer), &dependencyInfo);
    }

    void cmdPushConstants(SwvkCmdBuffer cmdBuffer, const VkPushConstantsInfo& info) {
      m_vkd->vkCmdPushConstants2KHR(getCmdBuffer(cmdBuffer), &info);
    }

    void cmdPushData(SwvkCmdBuffer cmdBuffer, const VkPushDataInfoEXT& info) {
      m_vkd->vkCmdPushDataEXT(getCmdBuffer(cmdBuffer), &info);
    }

    void cmdResetQueryPool(SwvkCmdBuffer cmdBuffer,
                           VkQueryPool   queryPool,
                           uint32t       firstQuery,
                           uint32t       queryCount) {
      markUsed(cmdBuffer);
      m_vkd->vkCmdResetQueryPool(getCmdBuffer(cmdBuffer), queryPool, firstQuery, queryCount);
    }

    void cmdResolveImage(const VkResolveImageInfo2& resolveInfo) {
      debugMarker(SwvkCmdBuffer::kExecBuffer, "ResolveImage");
      m_cmd.execCommands = true;
      m_vkd->vkCmdResolveImage2(getCmdBuffer(), &resolveInfo);
    }

    void cmdUpdateBuffer(SwvkCmdBuffer                cmdBuffer,
                         VkBuffer                     dstBuffer,
                         VkDeviceSize                 dstOffset,
                         dakt::span<const dakt::byte> data) {
      debugMarker(cmdBuffer, "UpdateBuffer");
      markUsed(cmdBuffer);
      m_vkd->vkCmdUpdateBuffer(
        getCmdBuffer(cmdBuffer), dstBuffer, dstOffset, data.size(), data.data());
    }

    void cmdSetAlphaToCoverageState(VkBool32 alphaToCoverageEnable) {
      m_vkd->vkCmdSetAlphaToCoverageEnableEXT(getCmdBuffer(), alphaToCoverageEnable);
    }

    void cmdSetBlendConstants(dakt::span<const float, 4U> blendConstants) {
      m_vkd->vkCmdSetBlendConstants(getCmdBuffer(), blendConstants.data());
    }

    void cmdSetDepthClipState(VkBool32 depthClipEnable) {
      m_vkd->vkCmdSetDepthClipEnableEXT(getCmdBuffer(), depthClipEnable);
    }

    /// @brief Sets the depth bias, and enables it unless both factors are zero
    void cmdSetDepthBias(float depthBiasConstantFactor,
                         float depthBiasClamp,
                         float depthBiasSlopeFactor) {
      const VkCommandBuffer Commands = getCmdBuffer();

      m_vkd->vkCmdSetDepthBiasEnable(Commands,
                                     needsDepthBias(depthBiasConstantFactor, depthBiasSlopeFactor));
      m_vkd->vkCmdSetDepthBias(
        Commands, depthBiasConstantFactor, depthBiasClamp, depthBiasSlopeFactor);
    }

    /// @brief Sets the depth bias, and enables it unless both factors are zero
    void cmdSetDepthBias2(const VkDepthBiasInfoEXT& depthBiasInfo) {
      const VkCommandBuffer Commands = getCmdBuffer();

      m_vkd->vkCmdSetDepthBiasEnable(
        Commands,
        needsDepthBias(depthBiasInfo.depthBiasConstantFactor, depthBiasInfo.depthBiasSlopeFactor));
      m_vkd->vkCmdSetDepthBias2EXT(Commands, &depthBiasInfo);
    }

    /// @brief Sets the depth bounds, and enables the test unless they include everything
    void cmdSetDepthBounds(float minDepthBounds, float maxDepthBounds) {
      const VkCommandBuffer Commands = getCmdBuffer();
      const bool            bEnable  = minDepthBounds > 0.0F || maxDepthBounds < 1.0F;

      m_vkd->vkCmdSetDepthBoundsTestEnable(Commands, bEnable ? VK_TRUE : VK_FALSE);
      m_vkd->vkCmdSetDepthBounds(Commands, minDepthBounds, maxDepthBounds);
    }

    void cmdSetDepthTest(VkBool32 depthTestEnable) {
      m_vkd->vkCmdSetDepthTestEnable(getCmdBuffer(), depthTestEnable);
    }

    void cmdSetDepthWrite(VkBool32 depthWriteEnable) {
      m_vkd->vkCmdSetDepthWriteEnable(getCmdBuffer(), depthWriteEnable);
    }

    void cmdSetDepthCompareOp(VkCompareOp depthCompareOp) {
      m_vkd->vkCmdSetDepthCompareOp(getCmdBuffer(), depthCompareOp);
    }

    void cmdSetEvent(VkEvent event, const VkDependencyInfo& dependencyInfo) {
      m_cmd.execCommands = true;
      m_vkd->vkCmdSetEvent2(getCmdBuffer(), event, &dependencyInfo);
    }

    void cmdSetMultisampleState(VkSampleCountFlagBits sampleCount, VkSampleMask sampleMask) {
      const VkCommandBuffer Commands = getCmdBuffer();

      m_vkd->vkCmdSetRasterizationSamplesEXT(Commands, sampleCount);
      m_vkd->vkCmdSetSampleMaskEXT(Commands, sampleCount, &sampleMask);
    }

    void cmdSetRasterizerState(VkCullModeFlags cullMode, VkFrontFace frontFace) {
      const VkCommandBuffer Commands = getCmdBuffer();

      m_vkd->vkCmdSetCullMode(Commands, cullMode);
      m_vkd->vkCmdSetFrontFace(Commands, frontFace);
    }

    /// @param enable Whether to use custom sample locations
    /// @param sampleLocations The locations. Only used if they are enabled.
    void cmdSetSampleLocations(VkBool32 enable, const VkSampleLocationsInfoEXT& sampleLocations) {
      const VkCommandBuffer Commands = getCmdBuffer();

      m_vkd->vkCmdSetSampleLocationsEnableEXT(Commands, enable);

      if (enable != VK_FALSE) {
        m_vkd->vkCmdSetSampleLocationsEXT(Commands, &sampleLocations);
      }
    }

    void cmdSetScissor(dakt::span<const VkRect2D> scissors) {
      m_vkd->vkCmdSetScissorWithCount(
        getCmdBuffer(), static_cast<uint32t>(scissors.size()), scissors.data());
    }

    void cmdSetStencilTest(VkBool32 enableStencilTest) {
      m_vkd->vkCmdSetStencilTestEnable(getCmdBuffer(), enableStencilTest);
    }

    /// @param faceMask Faces to change
    /// @param op Stencil state, of which only the operations are used
    void cmdSetStencilOp(VkStencilFaceFlags faceMask, const VkStencilOpState& op) {
      m_vkd->vkCmdSetStencilOp(
        getCmdBuffer(), faceMask, op.failOp, op.passOp, op.depthFailOp, op.compareOp);
    }

    void cmdSetStencilCompareMask(VkStencilFaceFlags faceMask, uint32t compareMask) {
      m_vkd->vkCmdSetStencilCompareMask(getCmdBuffer(), faceMask, compareMask);
    }

    void cmdSetStencilReference(VkStencilFaceFlags faceMask, uint32t reference) {
      m_vkd->vkCmdSetStencilReference(getCmdBuffer(), faceMask, reference);
    }

    void cmdSetStencilWriteMask(VkStencilFaceFlags faceMask, uint32t writeMask) {
      m_vkd->vkCmdSetStencilWriteMask(getCmdBuffer(), faceMask, writeMask);
    }

    void cmdSetViewport(dakt::span<const VkViewport> viewports) {
      m_vkd->vkCmdSetViewportWithCount(
        getCmdBuffer(), static_cast<uint32t>(viewports.size()), viewports.data());
    }

    void cmdWriteTimestamp(SwvkCmdBuffer         cmdBuffer,
                           VkPipelineStageFlags2 pipelineStage,
                           VkQueryPool           queryPool,
                           uint32t               query) {
      markUsed(cmdBuffer);
      m_vkd->vkCmdWriteTimestamp2(getCmdBuffer(cmdBuffer), pipelineStage, queryPool, query);
    }

    // The debug label functions only exist if debug utils are enabled on the instance

    void cmdBeginDebugUtilsLabel(SwvkCmdBuffer cmdBuffer, const VkDebugUtilsLabelEXT& labelInfo) {
      debugMarker(cmdBuffer, labelInfo.pLabelName);
      markUsed(cmdBuffer);
      m_vki->vkCmdBeginDebugUtilsLabelEXT(getCmdBuffer(cmdBuffer), &labelInfo);
    }

    void cmdEndDebugUtilsLabel(SwvkCmdBuffer cmdBuffer) {
      markUsed(cmdBuffer);
      m_vki->vkCmdEndDebugUtilsLabelEXT(getCmdBuffer(cmdBuffer));
    }

    void cmdInsertDebugUtilsLabel(SwvkCmdBuffer cmdBuffer, const VkDebugUtilsLabelEXT& labelInfo) {
      debugMarker(cmdBuffer, labelInfo.pLabelName);
      markUsed(cmdBuffer);
      m_vki->vkCmdInsertDebugUtilsLabelEXT(getCmdBuffer(cmdBuffer), &labelInfo);
    }

    /// @brief Resets a query on the host, right away
    void resetQuery(VkQueryPool queryPool, uint32t queryId) {
      m_vkd->vkResetQueryPool(m_vkd->device(), queryPool, queryId, 1U);
    }

    /// @brief Sets the pool that descriptor sets are allocated from. Legacy binding model only.
    void setDescriptorPool(Rc<SwvkDescriptorPool> pool) noexcept {
      m_descriptor_pool = dakt::move(pool);
    }

    /// @brief Sets the heap that descriptor memory is allocated from, and binds it
    ///
    /// Only for descriptor heaps and descriptor buffers. Does nothing if the heap is set already.
    void setDescriptorHeap(Rc<SwvkResourceDescriptorHeap> heap);

    /// @brief Sets the ID of the submission, which has to be larger than that of the previous one
    void setTrackingId(uint64t id) noexcept { m_tracking_id = id; }

    /// @brief Sets what to wait for before submitting, until all descriptors are written
    void setDescriptorSyncHandle(sync::SyncPoint syncHandle) noexcept {
      m_descriptor_sync = dakt::move(syncHandle);
    }

    /// @brief Binds the descriptor heaps again if external rendering may have changed them
    /// @returns @c false if they have to be bound again but cannot, because a secondary command
    ///          buffer is active
    auto ensureDescriptorHeapBinding() -> bool {
      if (!m_descriptor_heap_invalidated) [[likely]] {
        return true;
      }

      // Can't rebind inside secondaries
      if (m_exec_buffer != VK_NULL_HANDLE) [[unlikely]] {
        return false;
      }

      rebindSamplerHeap();
      rebindResourceHeap();

      m_descriptor_heap_invalidated = false;
      return true;
    }

    /// @brief Has the descriptor heaps bound again on the next draw or dispatch
    void invalidateDescriptorHeapBinding() noexcept { m_descriptor_heap_invalidated = true; }

    /// @brief Lets code that is not ours record into the execution command buffer
    ///
    /// Use it right after @ref SwvkContext::beginExternalRendering, which makes the context set up
    /// all other state again. Nothing is known about what is recorded, so the descriptor heaps or
    /// descriptor buffers are bound again, and the caller has to record barriers for it.
    /// @param fn Called with the command buffer. It may neither end nor submit it.
    /// @returns What @p fn returns
    template <dakt::invocable<VkCommandBuffer> Fn> auto recordExternal(const Fn& fn) {
      markUsed(SwvkCmdBuffer::kExecBuffer);
      auto result = fn(getCmdBuffer());
      restoreDescriptorBindings();
      return result;
    }

  private:
    /// Number of fences and submissions stored without a heap allocation
    static constexpr usize kEmbeddedEntries = 4U;

    SwvkDevice*            m_device         = nullptr;
    Rc<vk::DeviceFn>       m_vkd;
    Rc<vk::InstanceFn>     m_vki;

    /// Null unless hang debugging is enabled
    SwvkCheckpointBuffer* m_checkpoints = nullptr;

    Rc<SwvkCommandPool>   m_graphics_pool;
    /// The same as the graphics pool if the queues are of the same family
    Rc<SwvkCommandPool>       m_transfer_pool;

    SwvkCommandSubmissionInfo m_cmd;
    /// The primary command buffer while a secondary one takes its place, null otherwise
    VkCommandBuffer                                          m_exec_buffer = VK_NULL_HANDLE;

    PresenterSync                                            m_wsi_semaphores;
    uint64t                                                  m_tracking_id = 0U;

    SwvkObjectTracker                                        m_object_tracker;
    SwvkSignalTracker                                        m_signal_tracker;
    SwvkStatCounters                                         m_stat_counters;

    SwvkCommandSubmission                                    m_command_submission;

    SmallVector<SwvkFenceValuePair, kEmbeddedEntries>        m_wait_semaphores;
    SmallVector<SwvkFenceValuePair, kEmbeddedEntries>        m_signal_semaphores;

    SmallVector<SwvkCommandSubmissionInfo, kEmbeddedEntries> m_cmd_submissions;

    Rc<SwvkDescriptorPool>                                   m_descriptor_pool;
    sync::SyncPoint                                          m_descriptor_sync;

    Rc<SwvkResourceDescriptorHeap>                           m_descriptor_heap;
    Rc<SwvkResourceDescriptorRange>                          m_descriptor_range;
    /// Allocation offset of the range when it was bound, for the statistics
    VkDeviceSize                        m_descriptor_offset = 0U;

    dakt::vector<SwvkGraphicsPipeline*> m_pipelines;

    bool                                m_descriptor_heap_invalidated = false;

    /// Last checkpoint in each command buffer, -1 if there is none
    dakt::array<int32t, kCmdBufferCount> m_checkpoint_ids             = {};

    /// @returns The execution command buffer, which always exists while recording
    [[nodiscard]] DAKTLIB_ALWAYS_INLINE auto getCmdBuffer() const noexcept -> VkCommandBuffer {
      return m_cmd.cmdBuffers[static_cast<usize>(SwvkCmdBuffer::kExecBuffer)];
    }

    /// @returns A command buffer. Allocates it on first use.
    [[nodiscard]] DAKTLIB_ALWAYS_INLINE auto getCmdBuffer(SwvkCmdBuffer cmdBuffer)
      -> VkCommandBuffer {
      const VkCommandBuffer Commands = m_cmd.cmdBuffers[static_cast<usize>(cmdBuffer)];

      if (cmdBuffer == SwvkCmdBuffer::kExecBuffer || Commands != VK_NULL_HANDLE) [[likely]] {
        return Commands;
      }

      return addCommandBuffer(cmdBuffer);
    }

    /// @brief Notes that the execution command buffer has commands, if @p cmdBuffer is that one
    DAKTLIB_ALWAYS_INLINE void markUsed(SwvkCmdBuffer cmdBuffer) noexcept {
      m_cmd.execCommands = m_cmd.execCommands || cmdBuffer == SwvkCmdBuffer::kExecBuffer;
    }

    [[nodiscard]] static auto needsDepthBias(float constantFactor, float slopeFactor) noexcept
      -> VkBool32 {
      return constantFactor != 0.0F || slopeFactor != 0.0F ? VK_TRUE : VK_FALSE;
    }

    /// @brief Allocates a command buffer and makes it the current one of its type
    auto addCommandBuffer(SwvkCmdBuffer type) -> VkCommandBuffer;

    /// @brief Adds those of the given command buffers that exist to the submission
    void executeCommandBuffers(const SwvkCommandSubmissionInfo& info,
                               dakt::span<const SwvkCmdBuffer>  types);

    /// @brief Submits the commands for the transfer queue
    ///
    /// Without a transfer queue, they become part of the submission to the graphics queue.
    [[nodiscard]] auto submitTransfer(const SwvkCommandSubmissionInfo& info,
                                      const SwvkTimelineSemaphores&    semaphores,
                                      SwvkTimelineSemaphoreValues&     timelines) -> VkResult;

    /// @brief Submits the commands for the graphics queue
    [[nodiscard]] auto submitGraphics(const SwvkCommandSubmissionInfo& info,
                                      const SwvkTimelineSemaphores&    semaphores,
                                      SwvkTimelineSemaphoreValues&     timelines,
                                      bool                             isLast) -> VkResult;

    void               bindResourcesLegacy(SwvkCmdBuffer                         cmdBuffer,
                                           const SwvkPipelineLayout*             layout,
                                           dakt::span<const SwvkDescriptorWrite> descriptors,
                                           dakt::span<const dakt::byte>          pushData);

    void bindResourcesDescriptorHeap(SwvkCmdBuffer                         cmdBuffer,
                                     const SwvkPipelineLayout*             layout,
                                     dakt::span<const SwvkDescriptorWrite> descriptors,
                                     dakt::span<const dakt::byte>          pushData);

    void bindResourcesDescriptorBuffer(SwvkCmdBuffer                         cmdBuffer,
                                       const SwvkPipelineLayout*             layout,
                                       dakt::span<const SwvkDescriptorWrite> descriptors,
                                       dakt::span<const dakt::byte>          pushData);

    /// @brief Sets the push constants of a layout, unless there are none
    void bindPushConstants(SwvkCmdBuffer                cmdBuffer,
                           const SwvkPipelineLayout*    layout,
                           dakt::span<const dakt::byte> pushData);

    /// @returns The descriptor of a view, or the null descriptor of its type
    [[nodiscard]] auto viewDescriptor(const SwvkDescriptorWrite& write) const noexcept
      -> const SwvkDescriptor*;

    void rebindSamplerHeap();

    void rebindResourceHeap();

    void rebindDescriptorBuffers();

    /// @brief Binds the descriptor heaps or buffers of the execution command buffer again
    void restoreDescriptorBindings();

    void bindSamplerHeap(VkCommandBuffer cmdBuffer);

    void bindResourceHeap(VkCommandBuffer cmdBuffer);

    void bindDescriptorBuffers(VkCommandBuffer cmdBuffer);

    void endCommandBuffer(VkCommandBuffer cmdBuffer);

    void countDescriptorStats();

    void resetCheckpoints() noexcept;

    /// @brief Adds a checkpoint if hang debugging is enabled
    DAKTLIB_ALWAYS_INLINE void debugMarker(SwvkCmdBuffer cmdBuffer, const char* text) {
      if (m_checkpoints != nullptr) [[unlikely]] {
        addCheckpoint(cmdBuffer, text);
      }
    }

    void addCheckpoint(SwvkCmdBuffer cmdBuffer, dakt::string_view text);

    void debugDispatch(SwvkCmdBuffer cmdBuffer, dakt::string_view text, VkExtent3D groups);

    /// @brief Adds a checkpoint for a draw with two numbers: vertices and instances of a direct
    ///        one, draw count and stride of an indirect one
    void debugDraw(SwvkCmdBuffer cmdBuffer, dakt::string_view text, uint32t first, uint32t second);

    void debugDrawMulti(SwvkCmdBuffer cmdBuffer, dakt::string_view text, uint32t count);

    void debugBarrier(SwvkCmdBuffer cmdBuffer, const VkDependencyInfo& depInfo);
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_CMDLIST_HXX
