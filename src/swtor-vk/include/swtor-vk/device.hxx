/// @file device.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The logical Vulkan device and everything that exists once per device
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_DEVICE_HXX
#define SWVK_SWTOR_VK_DEVICE_HXX

#include <core/config>

#include <mutex>
#include <optional>
#include <span>
#include <string>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/hang.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/objects.hxx>
#include <swtor-vk/options.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/queue.hxx>
#include <swtor-vk/recycler.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/stats.hxx>
#include <swtor-vk/util.hxx>
#include <sync/signal.hxx>
#include <sync/spinlock.hxx>
#include <util/sleep.hxx>
#include <vulkan/loader.hxx>

// This header grows with the port: it includes the header of every subsystem the device uses,
// so the header of a subsystem must not include this one. It forward-declares SwvkDevice, and
// its source file includes this header.

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkBuffer;
class SwvkContext;
class SwvkImage;
struct SwvkBufferCreateInfo;
struct SwvkImageCreateInfo;

// Only declared, so that not every file that uses the device includes the shader translator
class SwvkIrShaderConverter;
class SwvkShaderCache;
struct SwvkIrShaderCreateInfo;

/// @brief Device performance hints
struct SwvkDevicePerfHints {
    bool preferFbDepthStencilCopy    = false;
    bool renderPassClearFormatBug    = false;
    bool renderPassResolveFormatBug  = false;
    /// Like the above, for sRGB views of images in the corresponding linear format
    bool renderPassResolveSrgbBug    = false;
    /// Whether clearing an image that cannot be an attachment writes to its memory once more later
    bool clearImageBug               = false;
    bool preferRenderPassOps         = false;
    bool preferComputeMipGen         = false;
    bool preferDescriptorByteOffsets = false;
    bool preferCachedMemory          = false;
};

/// @brief Device queue
///
/// Stores a Vulkan queue and the queue family that it belongs to.
struct SwvkDeviceQueue {
    VkQueue             queueHandle = VK_NULL_HANDLE;
    uint32t             queueFamily = 0U;
    uint32t             queueIndex  = 0U;

    SwvkDeviceQueueInfo properties;
};

/// @brief The queues of a device
///
/// Both are the same queue if the device has no separate one for transfers.
struct SwvkDeviceQueueSet {
    SwvkDeviceQueue graphics;
    SwvkDeviceQueue transfer;
};

/// @brief Device
///
/// Responsible for resource creation, memory allocation, command submission and state tracking.
/// Create one with @ref SwvkAdapter::createDevice.
class SwvkDevice : public RcObject {

  public:
    /// @param instance The instance
    /// @param adapter Physical device that @p vkd was created for
    /// @param vkd Functions of the Vulkan device
    /// @param caps The capabilities that the Vulkan device was created with
    /// @param queues The queues to use
    /// @param queueCallback Called around accesses to the Vulkan queue. May be empty.
    SwvkDevice(Rc<SwvkInstance>              instance,
               Rc<SwvkAdapter>               adapter,
               Rc<vk::DeviceFn>              vkd,
               const SwvkDeviceCapabilities& caps,
               const SwvkDeviceQueueSet&     queues,
               SwvkQueueCallback             queueCallback);

    /// @brief Waits for the device to become idle and stops the compiler threads, then destroys it
    ~SwvkDevice();

    SwvkDevice(const SwvkDevice&)                    = delete;
    SwvkDevice(SwvkDevice&&)                         = delete;
    auto operator=(const SwvkDevice&) -> SwvkDevice& = delete;
    auto operator=(SwvkDevice&&) -> SwvkDevice&      = delete;

    /// @returns The Vulkan device functions
    [[nodiscard]] auto vkd() const noexcept -> const Rc<vk::DeviceFn>& { return m_vkd; }

    /// @returns The Vulkan instance functions
    [[nodiscard]] auto vki() const noexcept -> const Rc<vk::InstanceFn>& {
      return m_instance->vki();
    }

    [[nodiscard]] auto handle() const noexcept -> VkDevice { return m_vkd->device(); }

    /// @returns The enabled debug functionality
    [[nodiscard]] auto debugFlags() const noexcept -> SwvkDebugFlags { return m_debug_flags; }

    [[nodiscard]] auto config() const noexcept -> const SwvkOptions& { return m_options; }

    /// @returns Handles and family indices of the device queues
    [[nodiscard]] auto queues() const noexcept -> const SwvkDeviceQueueSet& { return m_queues; }

    /// @returns Whether transfers have a queue of their own
    [[nodiscard]] auto hasDedicatedTransferQueue() const noexcept -> bool {
      return m_queues.transfer.queueHandle != m_queues.graphics.queueHandle;
    }

    /// @returns The queue families that resources are shared between
    [[nodiscard]] auto getSharingMode() const noexcept -> SwvkSharingModeInfo {
      return {
       .queueFamilies = {m_queues.graphics.queueFamily, m_queues.transfer.queueFamily},
      };
    }

    /// @brief Get device status
    ///
    /// This may return @c VK_ERROR_DEVICE_LOST or another error in case a submission failed.
    /// Nothing is submitted or presented anymore after that.
    /// @returns Device status
    [[nodiscard]] auto getDeviceStatus() const noexcept -> VkResult {
      return m_submission_queue.getLastError();
    }

    [[nodiscard]] auto instance() const noexcept -> const Rc<SwvkInstance>& { return m_instance; }

    [[nodiscard]] auto adapter() const noexcept -> const Rc<SwvkAdapter>& { return m_adapter; }

    /// @returns The enabled features. Do not follow the @c pNext pointers: they lead into the
    ///          capabilities the device was created with, which are gone.
    [[nodiscard]] auto features() const noexcept -> const SwvkDeviceFeatures& { return m_features; }

    /// @returns The device properties. As with @ref features, do not follow the @c pNext pointers.
    [[nodiscard]] auto properties() const noexcept -> const SwvkDeviceInfo& { return m_properties; }

    /// @brief Queries format feature support
    [[nodiscard]] auto getFormatFeatures(VkFormat format) const -> SwvkFormatFeatures {
      return m_adapter->getFormatFeatures(format);
    }

    /// @brief Queries format limits
    /// @returns The limits, or nothing if the combination in @p query is not supported
    [[nodiscard]] auto getFormatLimits(const SwvkFormatQuery& query) const
      -> dakt::optional<SwvkFormatLimits> {
      return m_adapter->getFormatLimits(query);
    }

    /// @returns Whether all memory heaps are device-local
    [[nodiscard]] auto isUnifiedMemoryArchitecture() const noexcept -> bool {
      return m_adapter->isUnifiedMemoryArchitecture();
    }

    /// @returns Whether graphics pipeline libraries are supported and not disabled
    [[nodiscard]] auto canUseGraphicsPipelineLibrary() const noexcept -> bool;

    /// @returns Whether custom sample locations are supported for all of the given sample counts
    [[nodiscard]] auto canUseSampleLocations(VkSampleCountFlags samples) const noexcept -> bool;

    /// @brief Checks whether to use mixed sample counts for a pipeline
    /// @param shader Fragment shader, may be null
    /// @returns Whether the sample counts of rasterizer and render targets may differ
    [[nodiscard]] auto canUseMixedSamples(const Rc<SwvkShader>& shader) const -> bool;

    /// @returns Whether pipelines need to be tracked, so that unused ones can be destroyed
    [[nodiscard]] auto mustTrackPipelineLifetime() const noexcept -> bool;

    [[nodiscard]] auto canUseDescriptorHeap() const noexcept -> bool {
      return m_features.extDescriptorHeap.descriptorHeap != VK_FALSE;
    }

    /// @returns Whether to use descriptor buffers. Descriptor heaps are preferred over them.
    [[nodiscard]] auto canUseDescriptorBuffer() const noexcept -> bool {
      return m_features.extDescriptorBuffer.descriptorBuffer != VK_FALSE && !canUseDescriptorHeap();
    }

    /// @brief Checks whether CUDA interop is enabled
    ///
    /// Relevant for descriptor heap usage, since CUDA interop still needs legacy image view and
    /// sampler handles.
    /// The extension alone does not say so: @ref SwvkNgx uses it as well, but only with views of
    /// its own.
    [[nodiscard]] auto hasCudaInterop() const noexcept -> bool {
      return m_features.nvxImageViewHandle != VK_FALSE && !hasNgxExtensions();
    }

    /// @returns Whether the device was created for DLAA with NVIDIA's NGX
    [[nodiscard]] auto hasNgxExtensions() const noexcept -> bool {
      return m_features.hasNgxExtensions();
    }

    /// @brief Queries descriptor properties
    ///
    /// Only meaningful with descriptor heaps or descriptor buffers.
    /// @returns Descriptor sizes and alignments, and null descriptors
    [[nodiscard]] auto getDescriptorProperties() const noexcept -> const SwvkDescriptorProperties& {
      return m_objects.descriptors();
    }

    /// @brief Queries default shader compile options
    ///
    /// Can be overridden by the client API. Only applies to shaders using internal IR rather than
    /// SPIR-V binaries.
    /// @returns Device-global shader compile options
    [[nodiscard]] auto getShaderCompileOptions() const noexcept -> const SwvkShaderOptions& {
      return m_shader_options;
    }

    /// @returns The pipeline stages of all supported shader stages
    [[nodiscard]] auto getShaderPipelineStages() const noexcept -> VkPipelineStageFlags;

    /// @brief Retrieves the checkpoint buffer for GPU hang diagnostics
    /// @returns The buffer, or @c nullptr unless hang debugging is enabled
    [[nodiscard]] auto getCheckpointBuffer() noexcept -> SwvkCheckpointBuffer* {
      return m_debug_flags.test(SwvkDebugFlag::kHang) ? &m_checkpoints : nullptr;
    }

    /// @brief Writes to the log what is known about the loss of the device
    ///
    /// Must only be called when @c VK_ERROR_DEVICE_LOST was detected. Does nothing without hang
    /// debugging, unless the driver reports faults, see @ref SwvkCheckpointBuffer.
    void logDeviceLoss();

    /// @returns The allocator of all memory of the device
    [[nodiscard]] auto memoryAllocator() noexcept -> SwvkMemoryAllocator& {
      return m_objects.memoryManager();
    }

    /// @brief Queries default framebuffer size
    /// @returns The largest framebuffer size and layer count the device supports
    [[nodiscard]] auto getDefaultFramebufferSize() const noexcept -> SwvkFramebufferSize;

    /// @brief Creates a buffer object
    /// @param createInfo Buffer create info
    /// @param memoryType Memory type flags
    /// @returns The buffer object
    [[nodiscard]] auto createBuffer(const SwvkBufferCreateInfo& createInfo,
                                    VkMemoryPropertyFlags       memoryType) -> Rc<SwvkBuffer>;

    /// @brief Creates an image object
    /// @param createInfo Image create info
    /// @param memoryType Memory type flags
    /// @returns The image object
    [[nodiscard]] auto createImage(const SwvkImageCreateInfo& createInfo,
                                   VkMemoryPropertyFlags      memoryType) -> Rc<SwvkImage>;

    /// @brief Imports an image
    ///
    /// The image is not destroyed with the image object. The presenter uses this for swap chain
    /// images.
    /// @param createInfo Image create info
    /// @param image Vulkan image to wrap
    /// @param memoryType Memory type flags
    /// @returns The image object
    [[nodiscard]] auto importImage(const SwvkImageCreateInfo& createInfo,
                                   VkImage                    image,
                                   VkMemoryPropertyFlags      memoryType) -> Rc<SwvkImage>;

    /// @brief Creates a fence
    /// @param info Fence create info
    /// @returns The fence
    [[nodiscard]] auto createFence(const SwvkFenceCreateInfo& info) -> Rc<SwvkFence>;

    /// @brief Creates a context
    ///
    /// Include `<swtor-vk/context.hxx>` to use it. It keeps the device alive.
    /// @returns A context that is not recording yet
    [[nodiscard]] auto createContext() -> Rc<SwvkContext>;

    /// @brief Creates a GPU event
    /// @returns New GPU event
    [[nodiscard]] auto createGpuEvent() -> Rc<SwvkEvent>;

    /// @brief Creates a query
    /// @param type Query type: occlusion or timestamp
    /// @param flags Query control flags
    /// @returns New query
    [[nodiscard]] auto createGpuQuery(VkQueryType type, VkQueryControlFlags flags) -> Rc<SwvkQuery>;

    /// @brief Allocates a single Vulkan query
    ///
    /// The caller has to reset it on the GPU before it is used, and to keep it until the GPU is
    /// done with it.
    /// @param type Query type: occlusion or timestamp
    /// @returns The query, or null if there is none
    [[nodiscard]] auto createRawQuery(VkQueryType type) -> Rc<SwvkGpuQuery>;

    /// @brief Creates a command list
    /// @returns A command list in its initial state, which may have been used before
    /// @throws SwvkError if a command pool cannot be created
    [[nodiscard]] auto createCommandList() -> Rc<SwvkCommandList>;

    /// @brief Keeps a command list for @ref createCommandList
    ///
    /// For the submission queue. Everybody else just releases a list.
    /// @param cmdList A list that the GPU is done with, and that has been reset
    void recycleCommandList(const Rc<SwvkCommandList>& cmdList) {
      m_recycled_command_lists.returnObject(cmdList);
    }

    /// @brief Creates a sampler object
    /// @param key Sampler parameters
    /// @returns The sampler. Equal keys share one, and a default one is returned if there are too
    ///          many in use.
    [[nodiscard]] auto createSampler(const SwvkSamplerKey& key) -> Rc<SwvkSampler>;

    /// @brief Creates local allocation cache
    /// @param bufferUsage Allowed buffer usage flags
    /// @param propertyFlags Allowed memory property flags
    /// @returns Allocation cache object
    [[nodiscard]] auto createAllocationCache(VkBufferUsageFlags    bufferUsage,
                                             VkMemoryPropertyFlags propertyFlags)
      -> SwvkLocalAllocationCache;

    /// @brief Retrieves memory statistics
    /// @param heap Memory heap index
    /// @returns Memory stats for this heap
    [[nodiscard]] auto getMemoryStats(uint32t heap) -> SwvkMemoryStats;

    /// @brief Retrieves detailed memory statistics
    ///
    /// Queries statistics for each memory type and each allocated chunk.
    /// @param stats Memory statistics, filled in
    /// @returns Shared allocation cache stats
    auto getMemoryAllocationStats(SwvkMemoryAllocationStats& stats)
      -> SwvkSharedAllocationCacheStats;

    /// @brief Queries sampler statistics
    /// @returns Sampler counts, which may be out of date immediately
    [[nodiscard]] auto getSamplerStats() noexcept -> SwvkSamplerStats {
      return m_objects.samplerPool().getStats();
    }

    /// @brief Queries the global sampler descriptor set
    /// @returns Set and layout. There is no set with descriptor buffers, and neither with
    ///          descriptor heaps.
    [[nodiscard]] auto getSamplerDescriptorSet() noexcept -> SwvkSamplerDescriptorSet {
      return m_objects.samplerPool().getDescriptorSetInfo();
    }

    /// @brief Queries the global sampler heap
    /// @returns Address and size, empty in the legacy model
    [[nodiscard]] auto getSamplerDescriptorHeap() noexcept -> SwvkDescriptorHeapBindingInfo {
      return m_objects.samplerPool().getDescriptorHeapInfo();
    }

    /// @brief Queries the descriptor set layout for specialization data
    /// @returns The layout of the set that passes specialization constants to pipelines that are
    ///          not optimized yet. Null with descriptor heaps.
    [[nodiscard]] auto getSpecDataSetLayout() noexcept -> VkDescriptorSetLayout {
      return m_objects.pipelineManager().getSpecDataSetLayout();
    }

    /// @brief Creates a pipeline layout for built-in pipelines
    /// @param flags Pipeline layout flags
    /// @param pushDataStages Shader stages that use push data. Ignored if there is none.
    /// @param pushDataSize Size of the push data in bytes, may be 0
    /// @param bindings Bindings of the only descriptor set. Without any, there is no set.
    /// @returns The layout, which belongs to the device. Equal parameters return the same one.
    /// @throws SwvkError if a Vulkan object cannot be created
    [[nodiscard]] auto
    createBuiltInPipelineLayout(SwvkPipelineLayoutFlags                          flags,
                                VkShaderStageFlags                               pushDataStages,
                                uint32t                                          pushDataSize,
                                dakt::span<const SwvkDescriptorSetLayoutBinding> bindings)
      -> const SwvkPipelineLayout*;

    /// @brief Creates a built-in compute pipeline
    /// @param layout Pipeline layout
    /// @param stage The compute shader
    /// @returns The pipeline, which the caller has to destroy
    /// @throws SwvkError if the pipeline cannot be created
    [[nodiscard]] auto createBuiltInComputePipeline(const SwvkPipelineLayout*           layout,
                                                    const util::SwvkBuiltInShaderStage& stage)
      -> VkPipeline;

    /// @brief Creates a built-in graphics pipeline
    ///
    /// Viewports and scissors are always dynamic. A state in @p state that is null gets a default:
    /// a triangle list without vertex buffers or culling, whose output replaces color, depth and
    /// stencil.
    /// @param layout Pipeline layout
    /// @param state Shaders, formats and pipeline state. Without a depth format, its depth-stencil
    ///              state is ignored. Its blend attachments have to cover all color formats up to
    ///              the last one that is defined.
    /// @returns The pipeline, which the caller has to destroy
    /// @throws SwvkError if the pipeline cannot be created
    [[nodiscard]] auto createBuiltInGraphicsPipeline(const SwvkPipelineLayout*             layout,
                                                     const util::SwvkBuiltInGraphicsState& state)
      -> VkPipeline;

    /// @brief Creates an IR shader, or looks for it in the shader cache
    /// @param name Name of the shader in the cache. Only used without a converter.
    /// @param createInfo Shader create info
    /// @param converter Source of the shader, or null to look for the shader in the cache. The
    ///                  new shader is added to the cache under the name of the converter.
    /// @returns The shader. Null if there is no converter and the shader is not cached.
    [[nodiscard]] auto createCachedShader(const dakt::string&              name,
                                          const SwvkIrShaderCreateInfo&    createInfo,
                                          const Rc<SwvkIrShaderConverter>& converter)
      -> Rc<SwvkShader>;

    /// @brief Registers a shader
    ///
    /// Makes the shader available to pipeline compilation, and starts to compile it in the
    /// background.
    /// @param shader Newly created shader
    void registerShader(const Rc<SwvkShader>& shader) {
      m_objects.pipelineManager().registerShader(shader);
    }

    /// @brief Adds pipelines that the application is known to use
    /// @param text List of pipelines, see @ref SwvkPipelineDatabase::parseText
    void addKnownPipelines(dakt::string_view text) {
      m_objects.pipelineManager().addKnownPipelines(text);
    }

    /// @copydoc SwvkPipelineManager::setSingleSampled
    void setSingleSampled(bool isSingleSampled) {
      m_objects.pipelineManager().setSingleSampled(isSingleSampled);
    }

    /// @brief Prioritizes compilation of a shader
    ///
    /// Does nothing if its compilation has been requested or started before.
    /// @param shader Shader to start compiling
    void requestCompileShader(const Rc<SwvkShader>& shader) {
      m_objects.pipelineManager().requestCompileShader(shader);
    }

    [[nodiscard]] auto perfHints() const noexcept -> SwvkDevicePerfHints { return m_perf_hints; }

    /// @brief Accesses the device-wide subsystems
    ///
    /// For the backend itself. Client APIs use the methods of the device.
    [[nodiscard]] auto objects() noexcept -> SwvkObjects& { return m_objects; }

    /// @brief Retrieves stat counters
    ///
    /// Can be used by the HUD to display some internal information, such as memory usage, draw
    /// calls, etc.
    [[nodiscard]] auto getStatCounters() -> SwvkStatCounters;

    /// @brief Retrieves current frame ID
    /// @returns The number of images that were passed to @ref presentImage
    [[nodiscard]] auto getCurrentFrameId() const -> uint32t;

    /// @brief Notifies the adapter about memory allocation changes
    /// @param heap Memory heap index
    /// @param allocated Allocated size delta
    /// @param used Used size delta
    void notifyMemoryStats(uint32t heap, int64t allocated, int64t used) noexcept {
      m_adapter->notifyMemoryStats(heap, allocated, used);
    }

    /// @brief Adds @p value to a stat counter
    void addStatCtr(SwvkStatCounter counter, uint64t value) {
      const dakt::scoped_lock Lock(m_stat_lock);
      m_stat_counters.addCtr(counter, value);
    }

    /// @brief Presents a swap chain image
    ///
    /// Invokes @ref Presenter::presentImage on the submission thread, after everything that was
    /// submitted before. The presenter gets the status on the next acquire.
    /// @param presenter The presenter. Call @ref Presenter::destroyResources before the last
    ///        reference to it is released, or else a thread of the queue may have to do that work.
    /// @param frameId Frame ID. Has to increase with every frame of the presenter, starting at 1.
    /// @param record What is known about the frame so far, for the log
    void presentImage(const Rc<Presenter>&   presenter,
                      uint64t                frameId,
                      const SwvkFrameRecord& record = {});

    /// @brief Accesses the log of the frames
    [[nodiscard]] auto frameLog() noexcept -> SwvkFrameLog& { return m_frame_log; }

    /// @returns What records hitches, or null, unless somebody has asked for it
    [[nodiscard]] auto diagnostics() const noexcept -> SwvkFrameDiagnostics* {
      return m_diagnostics.get();
    }

    /// @brief Submits a command list
    ///
    /// The list is submitted on the submission thread. It is recycled once the GPU is done with
    /// it, so it must not be used after this call. May block while too many lists are queued.
    /// @param commandList The command list to submit, which has been finalized
    /// @param submissionId Submission timeline value for @ref waitForSubmission. Has to increase
    ///        with every submission that has one. 0 for none.
    void submitCommandList(const Rc<SwvkCommandList>& commandList, uint64t submissionId);

    /// @brief Sets queue submission timeout
    /// @param timeout Timeout in nanoseconds, after which the device counts as lost. ~0 for none.
    void setSubmissionTimeout(uint64t timeout) { m_submission_queue.setSubmissionTimeout(timeout); }

    /// @brief Locks submission queue
    ///
    /// Since Vulkan queues are only meant to be accessed from one thread at a time, everybody else
    /// needs to lock the queue before submitting command buffers. Waits until everything that is
    /// queued has been submitted.
    void lockSubmission() {
      m_submission_queue.synchronize();
      m_submission_queue.lockDeviceQueue();
    }

    /// @brief Unlocks submission queue
    ///
    /// Releases the Vulkan queues again so that the backend itself can use them for submissions
    /// again.
    void unlockSubmission() { m_submission_queue.unlockDeviceQueue(); }

    /// @brief Waits for a given submission to be sent to the GPU
    /// @param submissionId Submission timeline value to wait for
    void waitForSubmission(uint64t submissionId) {
      m_submission_queue.synchronizeSubmission(submissionId);
    }

    /// @brief Waits for a fence to become signaled
    ///
    /// Treats the fence wait as a GPU sync point, which can be useful for device statistics.
    /// Should only be used if rendering is stalled because of this wait.
    /// @param fence Fence to wait on
    /// @param value Fence value
    void waitForFence(sync::Fence& fence, uint64t value);

    /// @brief Waits for resource to become idle
    ///
    /// Every command list that uses the resource must have been submitted already.
    /// @param resource Resource to wait for
    /// @param access Access mode to check
    void waitForResource(const SwvkPagedResource& resource, SwvkAccess access);

    /// @brief Waits until the device becomes idle
    ///
    /// Waits for the GPU to complete the execution of all previously submitted command buffers.
    /// This may be used to ensure that resources that were previously used by the GPU can be
    /// safely destroyed. Must not be called while the submission queue is locked, or by a thread of
    /// the queue.
    void waitForIdle();

  private:
    // Destroyed last to first: the subsystems before the Vulkan device, and that before the
    // adapter and the instance
    SwvkOptions         m_options;

    Rc<SwvkInstance>    m_instance;
    Rc<SwvkAdapter>     m_adapter;
    Rc<vk::DeviceFn>    m_vkd;

    SwvkDebugFlags      m_debug_flags;
    SwvkDeviceQueueSet  m_queues;

    SwvkDeviceFeatures  m_features;
    SwvkDeviceInfo      m_properties;

    SwvkDevicePerfHints m_perf_hints;

    FineTimer           m_fine_timer;

    /// Before everything that has something to report
    dakt::unique_ptr<SwvkFrameDiagnostics> m_diagnostics;

    SwvkObjects                            m_objects;
    SwvkCheckpointBuffer                   m_checkpoints;

    SwvkShaderOptions                      m_shader_options;

    mutable sync::Spinlock                 m_stat_lock;
    SwvkStatCounters                       m_stat_counters;
    /// Number of draws when the last frame was presented
    uint64t m_presented_draws      = 0U;
    /// Time that draws had waited for shaders by then, in nanoseconds
    int64t m_presented_shader_wait = 0;

    /// After the subsystems and the checkpoints, which a list uses when it is destroyed
    SwvkRecycler<SwvkCommandList, kMaxNumQueuedCommandBuffers> m_recycled_command_lists;

    /// Used by the threads of the submission queue
    SwvkFrameLog m_frame_log;

    /// After everything that its threads use
    SwvkSubmissionQueue m_submission_queue;

    /// Null if it is turned off
    Rc<SwvkShaderCache> m_shader_cache;

    [[nodiscard]] auto  getPerfHints() const noexcept -> SwvkDevicePerfHints;

    [[nodiscard]] auto  determineShaderOptions() const -> SwvkShaderOptions;

    void                logBindingModel() const;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_DEVICE_HXX
