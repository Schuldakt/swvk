/// @file context.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Turns the state and the draws of the client API into command lists
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_CONTEXT_HXX
#define SWVK_SWTOR_VK_CONTEXT_HXX

#include <core/config>

#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/descriptor_worker.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/implicit_resolve.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/motion_vectors.hxx>
#include <swtor-vk/object_motion.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/stats.hxx>
#include <swtor-vk/util.hxx>
#include <sync/signal.hxx>
#include <util/small_vector.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
class SwvkObjects;

/// @brief Context
///
/// Tracks pipeline state and records command lists. This is where the actual rendering commands
/// are recorded. Only one thread may use a context.
///
/// Between @ref beginRecording and @ref endRecording there is always a command list. No other
/// method may be called without one, except those that only change state.
///
/// The methods are defined in several source files, each named above its private helpers. What is
/// left out of upstream's class, and why, is listed in docs/CONTEXT_PORT.md.
class SwvkContext : public RcObject {

  public:
    explicit SwvkContext(Rc<SwvkDevice> device);

    ~SwvkContext();

    SwvkContext(const SwvkContext&)                    = delete;
    SwvkContext(SwvkContext&&)                         = delete;
    auto operator=(const SwvkContext&) -> SwvkContext& = delete;
    auto operator=(SwvkContext&&) -> SwvkContext&      = delete;

    // Recording: context.cxx

    /// @brief Begins command buffer recording
    ///
    /// Begins recording a command list. This does not alter any context state other than the active
    /// command list.
    /// @param cmdList Target command list
    void beginRecording(const Rc<SwvkCommandList>& cmdList);

    /// @brief Begins the command buffer of the command list after the current one
    ///
    /// Call this before a present. While Nvidia's driver hands a present to the system, which takes
    /// up to three milliseconds, it has a lock that beginning a command buffer often needs as well.
    /// A thread that flushes in that time would spin and wait. Upstream does.
    void prepareCommandList();

    /// @brief Ends command buffer recording
    ///
    /// Finishes recording the active command list. The command list can then be submitted to the
    /// device. This will not change any context state other than the active command list.
    /// @param reason Debug label describing the reason, may be null
    /// @returns Active command list
    [[nodiscard]] auto endRecording(const VkDebugUtilsLabelEXT* reason) -> Rc<SwvkCommandList>;

    /// @brief Ends frame
    ///
    /// Must be called once per frame before the final call to @ref endRecording.
    void endFrame();

    /// @brief Flushes command buffer
    ///
    /// Transparently submits the current command buffer and allocates a new one.
    /// @param reason Debug label describing the reason, may be null
    /// @param submissionId Value to signal on the submission timeline, or 0
    void flushCommandList(const VkDebugUtilsLabelEXT* reason, uint64t submissionId);

    /// @brief Synchronizes command list with WSI
    ///
    /// The next submission can be used to render to the swap chain image and present after.
    void synchronizeWsi(const PresenterSync& sync) { m_cmd->setWsiSemaphores(sync); }

    /// @brief Begins external rendering
    ///
    /// Invalidates all state and provides the caller with the objects necessary to start drawing.
    /// @returns Current command list object
    [[nodiscard]] auto beginExternalRendering() -> Rc<SwvkCommandList>;

    /// @brief Begins generating query data
    /// @param query The occlusion query to begin
    void beginQuery(const Rc<SwvkQuery>& query);

    /// @brief Ends generating query data
    /// @param query The occlusion query to end
    void endQuery(const Rc<SwvkQuery>& query);

    /// @brief Writes to a timestamp query
    /// @param query The timestamp query
    void writeTimestamp(const Rc<SwvkQuery>& query);

    /// @brief Signals a GPU event
    /// @param event The event
    void signalGpuEvent(const Rc<SwvkEvent>& event);

    /// @brief Queues a signal
    ///
    /// The signal will be notified after all previously submitted commands have finished execution
    /// on the GPU.
    /// @param signal The signal
    /// @param value Signal value
    void signal(const Rc<sync::Signal>& signal, uint64t value);

    /// @brief Begins a debug label region
    ///
    /// Marks the start of a debug label region. Used by debugging/profiling tools to mark different
    /// workloads within a frame.
    /// @param label The debug label
    void beginDebugLabel(const VkDebugUtilsLabelEXT& label);

    /// @brief Ends a debug label region
    void endDebugLabel();

    /// @brief Inserts an instantaneous debug label
    /// @param label The debug label
    void insertDebugLabel(const VkDebugUtilsLabelEXT& label);

    /// @brief Increments a given stat counter
    ///
    /// The stat counters will be merged into the global stat counters upon execution of the command
    /// list.
    /// @param counter Stat counter to increment
    /// @param value Increment value
    void addStatCtr(SwvkStatCounter counter, uint64t value) noexcept {
      if (m_cmd != nullptr) {
        m_cmd->addStatCtr(counter, value);
      }
    }

    // Binding: defined here

    /// @brief Sets render targets
    ///
    /// The framebuffer is updated by the next draw.
    /// @param targets Render targets to bind
    /// @param feedbackLoop Aspects of the render targets that shaders read at the same time
    void bindRenderTargets(SwvkRenderTargets&& targets, VkImageAspectFlags feedbackLoop) {
      if (m_state.om.renderTargets != targets) [[likely]] {
        m_state.om.renderTargets = dakt::move(targets);
        m_flags.set(SwvkContextFlag::kGpDirtyRenderTargets);
      }

      if (m_state.gp.state.om.feedbackLoop() != feedbackLoop) [[unlikely]] {
        m_state.gp.state.om.setFeedbackLoop(feedbackLoop);
        m_flags.set(SwvkContextFlag::kGpDirtyRenderTargets, SwvkContextFlag::kGpDirtyPipelineState);
      }
    }

    /// @brief Binds index buffer
    /// @param buffer New index buffer
    /// @param indexType Index type
    void bindIndexBuffer(SwvkBufferSlice&& buffer, VkIndexType indexType) noexcept {
      m_state.vi.indexBuffer = dakt::move(buffer);
      m_state.vi.indexType   = indexType;

      m_flags.set(SwvkContextFlag::kGpDirtyIndexBuffer);
    }

    /// @brief Binds buffer to the UBO set
    /// @param stages Shader stages that access the binding
    /// @param slot Resource binding slot
    /// @param buffer Buffer to bind
    void
    bindUniformBuffer(VkShaderStageFlags stages, uint32t slot, SwvkBufferSlice&& buffer) noexcept {
      m_uniform_buffers[slot] = dakt::move(buffer);
      m_descriptor_state.dirtyBuffers(stages);
    }

    /// @brief Changes bound range of a uniform buffer
    ///
    /// Can be used to quickly bind a new sub-range of a buffer rather than re-binding the entire
    /// buffer.
    /// @param stages Shader stages that access the binding
    /// @param slot Resource binding slot
    /// @param offset Offset in the buffer
    /// @param length Size of the range
    void bindUniformBufferRange(VkShaderStageFlags stages,
                                uint32t            slot,
                                VkDeviceSize       offset,
                                VkDeviceSize       length) noexcept {
      m_uniform_buffers[slot].setRange(offset, length);
      m_descriptor_state.dirtyBuffers(stages);
    }

    /// @brief Binds image view
    /// @param stages Shader stages that access the binding
    /// @param slot Resource binding slot
    /// @param view Image view to bind, or null
    void bindResourceImageView(VkShaderStageFlags stages, uint32t slot, Rc<SwvkImageView>&& view) {
      SwvkViewPair& resource = m_resources[slot];

      if (resource.imageView != view || resource.bufferView != nullptr) [[likely]] {
        resource.bufferView = nullptr;
        resource.imageView  = dakt::move(view);

        m_descriptor_state.dirtyViews(stages);
      }
    }

    /// @brief Binds buffer view
    /// @param stages Shader stages that access the binding
    /// @param slot Resource binding slot
    /// @param view Buffer view to bind, or null
    void
    bindResourceBufferView(VkShaderStageFlags stages, uint32t slot, Rc<SwvkBufferView>&& view) {
      SwvkViewPair& resource = m_resources[slot];

      if (resource.bufferView != view || resource.imageView != nullptr) [[likely]] {
        resource.imageView  = nullptr;
        resource.bufferView = dakt::move(view);

        m_descriptor_state.dirtyViews(stages);
      }
    }

    /// @brief Binds image sampler
    ///
    /// Binds a sampler that can be used together with an image in order to read from a texture.
    /// @param stages Shader stages that access the binding
    /// @param slot Resource binding slot
    /// @param sampler Sampler to bind, or null
    void bindResourceSampler(VkShaderStageFlags stages, uint32t slot, Rc<SwvkSampler>&& sampler) {
      if (m_samplers[slot] != sampler) [[likely]] {
        m_samplers[slot] = dakt::move(sampler);
        m_descriptor_state.dirtySamplers(stages);
      }
    }

    /// @brief Binds a shader to a given stage
    /// @tparam Stage Target shader stage, vertex or fragment
    /// @param shader The shader to bind, or null
    template <VkShaderStageFlagBits Stage>
      requires(Stage == VK_SHADER_STAGE_VERTEX_BIT || Stage == VK_SHADER_STAGE_FRAGMENT_BIT)
    void bindShader(Rc<SwvkShader>&& shader) {
      if constexpr (Stage == VK_SHADER_STAGE_VERTEX_BIT) {
        m_state.gp.shaders.vs = dakt::move(shader);
      } else {
        m_state.gp.shaders.fs = dakt::move(shader);
        m_flags.set(SwvkContextFlag::kGpDirtyMultisampleState);
      }

      m_flags.set(SwvkContextFlag::kGpDirtyPipeline, SwvkContextFlag::kGpDirtyPipelineState);
    }

    /// @brief Binds vertex buffer
    /// @param binding Vertex buffer binding
    /// @param buffer New vertex buffer
    /// @param stride Stride between vertices
    void bindVertexBuffer(uint32t binding, SwvkBufferSlice&& buffer, uint32t stride) noexcept {
      m_state.vi.vertexBuffers[binding] = dakt::move(buffer);
      m_state.vi.vertexStrides[binding] = stride;
      m_flags.set(SwvkContextFlag::kGpDirtyVertexBuffers);
    }

    /// @brief Binds vertex buffer range
    ///
    /// Only changes offsets of a bound vertex buffer.
    /// @param binding Vertex buffer binding
    /// @param offset Vertex buffer offset
    /// @param length Vertex buffer size
    /// @param stride Stride between vertices
    void bindVertexBufferRange(uint32t      binding,
                               VkDeviceSize offset,
                               VkDeviceSize length,
                               uint32t      stride) noexcept {
      m_state.vi.vertexBuffers[binding].setRange(offset, length);
      m_state.vi.vertexStrides[binding] = stride;
      m_flags.set(SwvkContextFlag::kGpDirtyVertexBuffers);
    }

    /// @brief Updates push data
    /// @param stages Stage to set data for. If multiple stages are set, this will push to the
    /// shared
    ///               block.
    /// @param offset Byte offset of data to update
    /// @param data New data
    void pushData(VkShaderStageFlags           stages,
                  uint32t                      offset,
                  dakt::span<const dakt::byte> data) noexcept {
      const uint32t BaseOffset = SwvkPushDataBlock::computeBlockOffsetForStage(stages);
      const auto    Destination =
        dakt::span(m_state.pc.constantData).subspan(BaseOffset + offset, data.size());

      dakt::memcpy(Destination.data(), data.data(), data.size());
      m_flags.set(SwvkContextFlag::kDirtyPushData);
    }

    /// @brief Sets specialization constant data
    /// @param index Constant index
    /// @param data Specialization data
    void setSpecConstants(uint32t index, dakt::span<const uint32t> data) noexcept {
      if (m_state.gp.constants.update(index, data)) {
        m_flags.set(SwvkContextFlag::kGpDirtySpecConstants);
      }
    }

    // Pipeline state: context_pipeline.cxx

    /// @brief Sets viewports
    /// @param viewports The viewports and scissors
    void setViewports(dakt::span<const SwvkViewport> viewports);

    /// @brief Sets blend constants
    /// @param blendConstants Color that may be used as an input for blending operations
    void setBlendConstants(const SwvkBlendConstants& blendConstants);

    /// @brief Sets depth bias
    ///
    /// A bias of 0 disables it.
    /// @param depthBias Depth bias values
    void setDepthBias(const SwvkDepthBias& depthBias);

    /// @brief Sets depth bias representation
    /// @param depthBiasRepresentation Depth bias representation
    void setDepthBiasRepresentation(const SwvkDepthBiasRepresentation& depthBiasRepresentation);

    /// @brief Sets depth bounds
    ///
    /// Bounds of 0 and 1 disable the depth bounds test.
    /// @param depthBounds Depth bounds
    void setDepthBounds(const SwvkDepthBounds& depthBounds);

    /// @brief Sets stencil reference
    /// @param reference Reference value for stencil compare operations
    void setStencilReference(uint32t reference);

    /// @brief Sets input assembly state
    /// @param state New state object
    void setInputAssemblyState(const SwvkInputAssemblyState& state);

    /// @brief Sets input layout
    /// @param attributes Vertex attributes
    /// @param bindings Buffer bindings
    void setInputLayout(dakt::span<const SwvkVertexInput> attributes,
                        dakt::span<const SwvkVertexInput> bindings);

    /// @brief Sets rasterizer state
    /// @param state New state object
    void setRasterizerState(const SwvkRasterizerState& state);

    /// @brief Sets multisample state
    /// @param state New state object
    void setMultisampleState(const SwvkMultisampleState& state);

    /// @brief Sets depth stencil state
    /// @param state New state object, normalized
    void setDepthStencilState(const SwvkDepthStencilState& state);

    /// @brief Sets logic op state
    /// @param state New state object
    void setLogicOpState(const SwvkLogicOpState& state);

    /// @brief Sets blend mode for an attachment
    /// @param attachment The attachment index
    /// @param blendMode The blend mode, normalized
    void setBlendMode(uint32t attachment, const SwvkBlendMode& blendMode);

    // Draws: context_draw.cxx

    /// @brief Draws primitives without using an index buffer
    /// @param draws Draw parameters
    void draw(dakt::span<const VkDrawIndirectCommand> draws);

    /// @brief Draws primitives using an index buffer
    /// @param draws Draw parameters
    void drawIndexed(dakt::span<const VkDrawIndexedIndirectCommand> draws);

    // Synchronization and buffers: context.cxx

    /// @brief Emits graphics barrier
    ///
    /// Needs to be used when the fragment shader reads a bound render target, or when subsequent
    /// draw calls access any given resource for writing. It is assumed that no hazards can happen
    /// between storage descriptors and other resources.
    /// @param srcStages Source pipeline stages
    /// @param srcAccess Source access
    /// @param dstStages Destination pipeline stages
    /// @param dstAccess Destination access
    void emitGraphicsBarrier(VkPipelineStageFlags srcStages,
                             VkAccessFlags        srcAccess,
                             VkPipelineStageFlags dstStages,
                             VkAccessFlags        dstAccess);

    /// @brief Transforms image subresource layouts
    /// @param dstImage Image to transform
    /// @param dstSubresources Subresources
    /// @param srcLayout Current layout
    /// @param dstLayout Desired layout
    void transformImage(const Rc<SwvkImage>&           dstImage,
                        const VkImageSubresourceRange& dstSubresources,
                        VkImageLayout                  srcLayout,
                        VkImageLayout                  dstLayout);

    /// @brief Copies data from one buffer to another
    /// @param dstBuffer Destination buffer
    /// @param dstOffset Destination data offset
    /// @param srcBuffer Source buffer
    /// @param srcOffset Source data offset
    /// @param numBytes Number of bytes to copy
    void copyBuffer(const Rc<SwvkBuffer>& dstBuffer,
                    VkDeviceSize          dstOffset,
                    const Rc<SwvkBuffer>& srcBuffer,
                    VkDeviceSize          srcOffset,
                    VkDeviceSize          numBytes);

    /// @brief Uses transfer queue to initialize buffer
    ///
    /// Must only be used if the given buffer region is not currently in use by the GPU. The source
    /// is read when the command list is submitted, so it must not change until then.
    /// @param buffer The buffer to initialize
    /// @param bufferOffset Buffer offset
    /// @param source Staging buffer containing data
    /// @param sourceOffset Offset into staging buffer
    /// @param size Number of bytes to copy
    void uploadBuffer(const Rc<SwvkBuffer>& buffer,
                      VkDeviceSize          bufferOffset,
                      const Rc<SwvkBuffer>& source,
                      VkDeviceSize          sourceOffset,
                      VkDeviceSize          size);

    /// @brief Invalidates a buffer's contents
    ///
    /// Discards a buffer's contents by replacing the backing resource. This allows the host to
    /// access the buffer while the GPU is still accessing the original backing resource.
    /// @param buffer The buffer to invalidate
    /// @param slice New backing storage
    void invalidateBuffer(const Rc<SwvkBuffer>& buffer, Rc<SwvkResourceAllocation>&& slice);

    // Backing storage of resources: context_storage.cxx

    /// @brief Initializes a buffer
    ///
    /// Clears the given buffer to zero. Only safe to call if the buffer is not currently in use by
    /// the GPU.
    /// @param buffer Buffer to clear
    void initBuffer(const Rc<SwvkBuffer>& buffer);

    /// @brief Initializes an image
    ///
    /// Transitions the image into its default layout, and clears it to black unless the initial
    /// layout is preinitialized. Only safe to call if the image is not in use by the GPU.
    /// @param image The image to initialize
    /// @param initialLayout Initial image layout
    void initImage(const Rc<SwvkImage>& image, VkImageLayout initialLayout);

    /// @brief Ensures that an image supports the given usage
    ///
    /// No-op if the image already supports the requested properties. Otherwise, this will allocate
    /// a new backing resource with the requested properties and copy the current contents to it.
    /// @param image Image resource
    /// @param usageInfo Usage info to add
    /// @returns @c true if the image can support the given usage
    auto ensureImageCompatibility(const Rc<SwvkImage>& image, const SwvkImageUsageInfo& usageInfo)
      -> bool;

    // Clears: context_clear.cxx

    /// @brief Clears an active render target
    /// @param attachment Render target to clear
    /// @param clearAspects Image aspects to clear
    /// @param clearValue The clear value
    /// @param discardAspects Image aspects to discard
    void clearRenderTarget(const SwvkAttachment& attachment,
                           VkImageAspectFlags    clearAspects,
                           VkClearValue          clearValue,
                           VkImageAspectFlags    discardAspects);

    /// @brief Clears an image view
    ///
    /// Can be used to clear sub-regions of images. Implicit format conversion will be applied.
    /// @param imageView The image view
    /// @param offset Offset of the rect to clear
    /// @param extent Extent of the rect to clear
    /// @param aspect Aspect mask to clear
    /// @param value The clear value
    void clearImageView(const Rc<SwvkImageView>& imageView,
                        VkOffset3D               offset,
                        VkExtent3D               extent,
                        VkImageAspectFlags       aspect,
                        VkClearValue             value);

    // Copies between buffers and images: context_copy_buffer.cxx

    /// @brief Copies data from a buffer to an image
    ///
    /// Source data must be packed, except for the row alignment.
    /// @param dstImage Destination image
    /// @param dstSubresource Destination subresource
    /// @param dstOffset Destination area offset
    /// @param dstExtent Destination area size
    /// @param srcBuffer Source buffer
    /// @param srcOffset Source offset, in bytes
    /// @param rowAlignment Row alignment, in bytes
    /// @param sliceAlignment Slice alignment, in bytes
    /// @param srcFormat Buffer data format. May be @c VK_FORMAT_UNDEFINED to use the image format.
    void copyBufferToImage(const Rc<SwvkImage>&            dstImage,
                           const VkImageSubresourceLayers& dstSubresource,
                           VkOffset3D                      dstOffset,
                           VkExtent3D                      dstExtent,
                           const Rc<SwvkBuffer>&           srcBuffer,
                           VkDeviceSize                    srcOffset,
                           VkDeviceSize                    rowAlignment,
                           VkDeviceSize                    sliceAlignment,
                           VkFormat                        srcFormat);

    /// @brief Copies data from an image into a buffer
    /// @param dstBuffer Destination buffer
    /// @param dstOffset Destination offset, in bytes
    /// @param rowAlignment Row alignment, in bytes
    /// @param sliceAlignment Slice alignment, in bytes
    /// @param dstFormat Buffer data format. May be @c VK_FORMAT_UNDEFINED to use the image format.
    /// @param srcImage Source image
    /// @param srcSubresource Source subresource
    /// @param srcOffset Source area offset
    /// @param srcExtent Source area size
    void copyImageToBuffer(const Rc<SwvkBuffer>&           dstBuffer,
                           VkDeviceSize                    dstOffset,
                           VkDeviceSize                    rowAlignment,
                           VkDeviceSize                    sliceAlignment,
                           VkFormat                        dstFormat,
                           const Rc<SwvkImage>&            srcImage,
                           const VkImageSubresourceLayers& srcSubresource,
                           VkOffset3D                      srcOffset,
                           VkExtent3D                      srcExtent);

    // Copies between images: context_copy_image.cxx

    /// @brief Copies data from one image to another
    /// @param dstImage Destination image
    /// @param dstSubresource Destination subresource
    /// @param dstOffset Destination area offset
    /// @param srcImage Source image
    /// @param srcSubresource Source subresource
    /// @param srcOffset Source area offset
    /// @param extent Size of the area to copy
    void copyImage(const Rc<SwvkImage>&            dstImage,
                   const VkImageSubresourceLayers& dstSubresource,
                   VkOffset3D                      dstOffset,
                   const Rc<SwvkImage>&            srcImage,
                   const VkImageSubresourceLayers& srcSubresource,
                   VkOffset3D                      srcOffset,
                   VkExtent3D                      extent);

    // Blits and mip maps: context_blit.cxx

    /// @brief Blits an image
    /// @param dstView Destination image view
    /// @param dstOffsets Two pixel coordinates in the destination image
    /// @param srcView Source image view
    /// @param srcOffsets Two pixel coordinates in the source image
    /// @param filter Texture filter
    void blitImageView(const Rc<SwvkImageView>&         dstView,
                       dakt::span<const VkOffset3D, 2U> dstOffsets,
                       const Rc<SwvkImageView>&         srcView,
                       dakt::span<const VkOffset3D, 2U> srcOffsets,
                       VkFilter                         filter);

    /// @brief Generates mip maps
    ///
    /// Generates lower mip levels from the top-most mip level passed to this method.
    /// @param imageView The image to generate mips for
    /// @param filter The filter to use for generation
    void generateMipmaps(const Rc<SwvkImageView>& imageView, VkFilter filter);

    // Resolves: context_resolve.cxx

    /// @brief Resolves a multisampled image resource
    ///
    /// Resolves a multisampled image into a non-multisampled image. The subresources of both images
    /// must have the same size and compatible formats.
    /// @param dstImage Destination image
    /// @param srcImage Source image
    /// @param region Region to resolve
    /// @param format Format for the resolve operation
    /// @param mode Image resolve mode, for the color or depth aspect
    /// @param stencilMode Stencil resolve mode
    /// @param sample Sample that @c SAMPLE_ZERO takes. Any but the first needs a shader.
    /// @param stencilBits Bits that can be set in the stencil values of the source. A shader takes
    ///        one draw of the whole region for each, unless the device can export stencil.
    void resolveImage(const Rc<SwvkImage>&  dstImage,
                      const Rc<SwvkImage>&  srcImage,
                      const VkImageResolve& region,
                      VkFormat              format,
                      VkResolveModeFlagBits mode,
                      VkResolveModeFlagBits stencilMode,
                      uint32t               sample      = 0U,
                      uint32t               stencilBits = ~0U);

    // DLAA: context_motion.cxx

    /// @brief Calculates the motion vectors of all pixels that only move with the camera
    ///
    /// Each is the position in the previous frame minus that in the current one, in pixels, x to
    /// the right and y down, without jitter. Both images get the usage they need.
    /// @param motion Receives the vectors. A view of an @c R16G16_SFLOAT image.
    /// @param depth Depth of the scene, with one sample per pixel. Keeps its contents.
    /// @param info From @ref makeMotionVectorInfo
    void computeMotionVectors(const Rc<SwvkImageView>&    motion,
                              const Rc<SwvkImageView>&    depth,
                              const SwvkMotionVectorInfo& info);

    /// @brief Draws objects that move on their own over the vectors of @ref computeMotionVectors
    ///
    /// Only pixels that show an object change: those whose depth is that of the object.
    /// @param motion The vectors
    /// @param depth Depth of the scene, with one sample per pixel. Keeps its contents.
    /// @param info The objects. Without any, nothing happens.
    void drawObjectMotion(const Rc<SwvkImageView>&    motion,
                          const Rc<SwvkImageView>&    depth,
                          const SwvkObjectMotionInfo& info);

    /// @brief Creates the pipelines for @ref drawObjectMotion, which does nothing without them
    /// @throws SwvkError if the driver fails
    void prepareObjectMotion() const;

    /// @brief Writes an image to a file, to look at while debugging
    ///
    /// Submits the command list and waits for the GPU. The file has the first level and layer of
    /// the view, only the depth of images that have one, in little-endian: @c SWVKIMG1, then
    /// width, height, the @c VkFormat of the image and the bytes per texel with 32 bits each, then
    /// the rows from top to bottom without gaps.
    /// @param view The image, with one sample per pixel and a format that is not compressed
    /// @param path File in UTF-8. Missing folders are created.
    void dumpImage(const Rc<SwvkImageView>& view, const dakt::string& path);

  private:
    using AccessBatch                                        = dakt::span<const SwvkResourceAccess>;

    /// Largest buffer that gets new storage to avoid ending a render pass
    static constexpr VkDeviceSize kMaxDiscardSizeInRp        = 256ULL << 10U;
    /// Largest buffer that gets new storage to avoid a barrier
    static constexpr VkDeviceSize kMaxDiscardSize            = 16ULL << 10U;

    static constexpr uint32t      kDirectMultiDrawBatchSize  = 256U;

    static constexpr uint32t      kMaxUnsynchronizedDraws    = 64U;

    static constexpr usize        kGraphicsPipelineCacheSize = 4'096U;

    /// All color attachments and the depth-stencil attachment
    static constexpr usize kMaxNumAttachments                = kMaxNumRenderTargets + 1U;

    /// State that commands set, and that is lost with the command buffer or a foreign pipeline
    static constexpr SwvkContextFlags kGpDirtyCommandState =
      SwvkContextFlags(SwvkContextFlag::kGpDirtyPipelineState,
                       SwvkContextFlag::kGpDirtyVertexBuffers,
                       SwvkContextFlag::kGpDirtyIndexBuffer,
                       SwvkContextFlag::kGpDirtyBlendConstants,
                       SwvkContextFlag::kGpDirtyDepthBias,
                       SwvkContextFlag::kGpDirtyDepthBounds,
                       SwvkContextFlag::kGpDirtyDepthClip,
                       SwvkContextFlag::kGpDirtyDepthTest,
                       SwvkContextFlag::kGpDirtyStencilTest,
                       SwvkContextFlag::kGpDirtyStencilRef,
                       SwvkContextFlag::kGpDirtyMultisampleState,
                       SwvkContextFlag::kGpDirtyRasterizerState,
                       SwvkContextFlag::kGpDirtySampleLocations,
                       SwvkContextFlag::kGpDirtyViewport);

    // Each source file may define the one named after it, with static functions that take the
    // context. They can use everything private, so splitting up a long method does not take a
    // change of this header.
    struct BlitHelpers;
    struct ClearHelpers;
    struct CopyBufferHelpers;
    struct CopyImageHelpers;
    struct DrawHelpers;
    struct PipelineHelpers;
    struct RenderPassHelpers;
    struct ResolveHelpers;
    struct ResourceHelpers;
    /// What several of them need, in the private header <swtor-vk/context_helpers.hxx>
    struct SharedHelpers;
    struct StorageHelpers;

    /// Write and info arrays for descriptor sets that are written without a template
    struct LegacyDescriptors {
        dakt::vector<VkWriteDescriptorSet> writes;
        dakt::vector<SwvkLegacyDescriptor> infos;
    };

    /// @brief A copy of @ref uploadBuffer that is not recorded yet
    struct PendingUpload {
        /// For the barrier after the copy
        Rc<SwvkBuffer> buffer;
        // The memory that the buffers had when the copy was asked for
        VkBuffer     dstBuffer = VK_NULL_HANDLE;
        VkBuffer     srcBuffer = VK_NULL_HANDLE;
        VkDeviceSize dstOffset = 0U;
        VkDeviceSize srcOffset = 0U;
        VkDeviceSize size      = 0U;
    };

    /// Frame numbers to capture, from the first up to but not including the last
    struct FrameRange {
        uint64t first = 0U;
        uint64t last  = 0U;
    };

    Rc<SwvkDevice> m_device;
    SwvkObjects*   m_common               = nullptr;

    uint64t        m_frame_count          = 0U;
    bool           m_frame_capture_active = false;
    FrameRange     m_frames_to_capture;

    /// ID of the current command list
    uint64t m_tracking_id                = 0U;
    /// ID of the submission that the transfers of the current list have to wait for, or 0
    uint64t m_submit_wait_id             = 0U;
    /// ID of the last list that was submitted
    uint64t             m_submit_last_id = 0U;
    Rc<SwvkFence>       m_tracking_fence;

    uint32t             m_render_pass_index         = 0U;
    uint32t             m_unsynchronized_draw_count = 0U;

    Rc<SwvkCommandList> m_cmd;
    /// The next one, if @ref prepareCommandList was called since the last
    Rc<SwvkCommandList> m_prepared_cmd;
    Rc<SwvkBuffer>      m_zero_buffer;
    Rc<SwvkBuffer>      m_spec_buffer;

    Rc<SwvkBuffer>      m_scratch_buffer;
    VkDeviceSize        m_scratch_offset = 0U;

    SwvkContextFlags    m_flags;
    SwvkContextState    m_state;
    SwvkContextFeatures m_features;
    SwvkDescriptorState m_descriptor_state;

    /// Only in the legacy descriptor model
    Rc<SwvkDescriptorPool> m_descriptor_pool;
    /// Only with descriptor heaps or descriptor buffers
    Rc<SwvkResourceDescriptorHeap> m_descriptor_heap;

    SwvkBarrierBatch               m_sdma_acquires;
    SwvkBarrierBatch               m_sdma_barriers;
    SwvkBarrierBatch               m_init_acquires;
    SwvkBarrierBatch               m_init_barriers;
    SwvkBarrierBatch               m_exec_barriers;
    /// Accesses that the batch for the execution command buffer has barriers for
    SwvkBarrierTracker m_barrier_tracker;

    /// Attachments of the current render pass
    SmallVector<SwvkResourceAccess, kMaxNumAttachments> m_rt_access;

    SwvkGpuQueryManager                                 m_query_manager;

    /// What the draws of the current render pass do, for the barrier after it
    SwvkGlobalPipelineBarrier       m_render_pass_barrier_src;
    SwvkGlobalPipelineBarrier       m_render_pass_barrier_dst;

    dakt::vector<SwvkDeferredClear> m_deferred_clears;
    /// Indexed like the attachments of the framebuffer
    dakt::array<SwvkDeferredResolve, kMaxNumAttachments>           m_deferred_resolves;

    LegacyDescriptors                                              m_legacy_descriptors;

    dakt::array<Rc<SwvkSampler>, kMaxNumSamplerSlots>              m_samplers;
    dakt::array<SwvkBufferSlice, kMaxNumUniformBufferSlots>        m_uniform_buffers;
    dakt::array<SwvkViewPair, kMaxNumResourceSlots>                m_resources;

    dakt::array<SwvkGraphicsPipeline*, kGraphicsPipelineCacheSize> m_gp_lookup_cache = {};

    /// Copies that @ref flushUploads will record
    dakt::vector<PendingUpload> m_pending_uploads;

    /// Transitions that @ref flushImageLayoutTransitions will emit
    dakt::vector<VkImageMemoryBarrier2> m_image_layout_transitions;

    dakt::vector<util::SwvkDebugLabel>  m_debug_label_stack;

    dakt::vector<Rc<SwvkImage>>         m_non_default_layout_images;

    SwvkDescriptorCopyWorker            m_descriptor_worker;

    SwvkImplicitResolveTracker          m_implicit_resolves;

    // Recording: context.cxx

    /// @brief Marks all state as dirty and prepares the command list for recording
    void beginCurrentCommands();

    /// @brief Ends the current render pass and records all pending barriers
    void endCurrentCommands();

    /// @brief Records the copies of @ref uploadBuffer
    void flushUploads();

    /// @brief Gets rid of the zero buffer if it has not been used in a while
    void freeZeroBuffer();

    void beginFrameCapture();
    void endFrameCapture();

    /// @brief Begins a debug region that is continued in later command lists until it is popped
    void pushDebugRegion(const VkDebugUtilsLabelEXT& label, util::SwvkDebugLabelType type);

    /// @brief Ends the innermost debug region of a given type
    ///
    /// Regions of other types inside of it go on. Does nothing if there is none.
    void popDebugRegion(util::SwvkDebugLabelType type);

    void beginActiveDebugRegions();
    void endActiveDebugRegions();

    /// @brief Unbinds the pipeline and marks all state dirty that commands may have changed
    ///
    /// Upstream has this twice, the other one being @c invalidateState for compute as well.
    void               unbindGraphicsPipeline();

    [[nodiscard]] auto makeFramebufferInfo(const SwvkRenderTargets& renderTargets) const
      -> SwvkFramebufferInfo;

    // Deferred operations and bound render targets: context.cxx

    /// @brief Executes the pending clears of an image that overlap the given subresources
    /// @returns Whether there were any
    auto flushDeferredClear(const SwvkImage& image, const VkImageSubresourceRange& subresources)
      -> bool;

    /// @returns A pending clear of all given subresources and aspects, or null
    [[nodiscard]] auto findDeferredClear(const SwvkImage&               image,
                                         const VkImageSubresourceRange& subresources)
      -> SwvkDeferredClear*;

    /// @returns A pending clear or discard that overlaps the given subresources, or null
    [[nodiscard]] auto findOverlappingDeferredClear(const SwvkImage&               image,
                                                    const VkImageSubresourceRange& subresources)
      -> SwvkDeferredClear*;

    /// @returns A pending resolve into the given subresources, or null
    [[nodiscard]] auto findOverlappingDeferredResolve(const SwvkImage&               image,
                                                      const VkImageSubresourceRange& subresources)
      -> SwvkDeferredResolve*;

    /// @returns Whether an attachment of the framebuffer overlaps the given subresources
    [[nodiscard]] auto isBoundAsRenderTarget(const SwvkImage&               image,
                                             const VkImageSubresourceRange& subresources) const
      -> bool;

    /// @returns Index of the color attachment that covers the given subresources, or -1
    [[nodiscard]] auto findColorAttachmentIndex(const SwvkImage&               image,
                                                const VkImageSubresourceRange& subresources) const
      -> int32t;

    // Synchronization: context.cxx

    /// @brief Emits the layout transitions that were added
    /// @param cmdBuffer Command buffer that needs the new layouts. Transitions for one that is
    ///                  executed out of order are batched for the barriers before it.
    void flushImageLayoutTransitions(SwvkCmdBuffer cmdBuffer);

    void addImageLayoutTransition(const SwvkImage&               image,
                                  const VkImageSubresourceRange& subresources,
                                  VkImageLayout                  srcLayout,
                                  VkPipelineStageFlags2          srcStages,
                                  VkAccessFlags2                 srcAccess,
                                  VkImageLayout                  dstLayout,
                                  VkPipelineStageFlags2          dstStages,
                                  VkAccessFlags2                 dstAccess);

    /// @brief Adds a transition from the undefined layout
    void               addImageInitTransition(const SwvkImage&               image,
                                              const VkImageSubresourceRange& subresources,
                                              VkImageLayout                  dstLayout,
                                              VkPipelineStageFlags2          dstStages,
                                              VkAccessFlags2                 dstAccess);

    void               trackNonDefaultImageLayout(SwvkImage& image);

    [[nodiscard]] auto overlapsRenderTarget(const SwvkImage&               image,
                                            const VkImageSubresourceRange& subresources) const
      -> bool;

    /// @brief Adds the transitions of an image to its default layout, without flushing them
    /// @param image The image
    /// @param subresources Subresources to transition
    /// @param keepAttachments Whether to leave out subresources that are bound for rendering
    /// @returns Whether all of the subresources are in the default layout
    auto restoreImageLayout(SwvkImage&                     image,
                            const VkImageSubresourceRange& subresources,
                            bool                           keepAttachments) -> bool;

    /// @brief Transitions the images for which the predicate holds to their default layout
    template <typename Pred> void restoreImageLayouts(const Pred& pred, bool keepAttachments);

    /// @brief Executes deferred clears, and makes all images ready to be read by shaders
    /// @param renderPass Whether a render pass is about to start, which can execute the clears
    void prepareShaderReadableImages(bool renderPass);

    /// @brief Makes swap chain images ready for whoever uses them after this command list
    void prepareSharedImages();

    /// @brief Adds the transition to a given layout, unless the image is already in it
    /// @param cmdBuffer Command buffer that needs the new layout
    /// @param image The image, whose layout is tracked
    /// @param subresources Subresources to transition
    /// @param srcStages Stages to wait for
    /// @param srcAccess Accesses to wait for
    /// @param dstLayout The new layout
    /// @param dstStages Stages that use the image afterwards
    /// @param dstAccess Accesses in the new layout
    /// @param discard Whether the contents are not needed
    /// @returns Whether a transition was added. The caller has to flush it.
    auto transitionImageLayout(SwvkCmdBuffer                  cmdBuffer,
                               SwvkImage&                     image,
                               const VkImageSubresourceRange& subresources,
                               VkPipelineStageFlags2          srcStages,
                               VkAccessFlags2                 srcAccess,
                               VkImageLayout                  dstLayout,
                               VkPipelineStageFlags2          dstStages,
                               VkAccessFlags2                 dstAccess,
                               bool                           discard) -> bool;

    /// @returns Whether a command has to wait for earlier ones in the execution command buffer
    [[nodiscard]] auto hasPendingAccess(const SwvkResourceAccess& access) const -> bool;

    /// @brief Makes resources ready for a command: flushes barriers and transitions layouts
    /// @param cmdBuffer Command buffer that the command is recorded into
    /// @param batch What the command does. All resources are tracked.
    /// @param flushClears Whether to execute deferred clears of the images first
    void acquireResources(SwvkCmdBuffer cmdBuffer, AccessBatch batch, bool flushClears = true);

    /// @brief Adds the barriers after a command, for the regular use of the resources
    void releaseResources(SwvkCmdBuffer cmdBuffer, AccessBatch batch);

    /// @brief Does both, for a single command that follows. The barriers are only batched.
    void syncResources(SwvkCmdBuffer cmdBuffer, AccessBatch batch, bool flushClears = true);

    /// @brief Waits for everything that @ref drawObjectMotion reads and writes
    void
    syncObjectMotion(SwvkImageView& motion, SwvkImageView& depth, const SwvkObjectMotionInfo& info);

    /// @brief Draws all objects, within a render pass
    void recordObjectMotion(SwvkImageView& depth, const SwvkObjectMotionInfo& info) const;

    void accessMemory(SwvkCmdBuffer         cmdBuffer,
                      VkPipelineStageFlags2 srcStages,
                      VkAccessFlags2        srcAccess,
                      VkPipelineStageFlags2 dstStages,
                      VkAccessFlags2        dstAccess);

    /// @brief Adds the barrier after an access to an image, for its regular use
    void accessImage(SwvkCmdBuffer                  cmdBuffer,
                     const SwvkImage&               image,
                     const VkImageSubresourceRange& subresources,
                     VkImageLayout                  srcLayout,
                     VkPipelineStageFlags2          srcStages,
                     VkAccessFlags2                 srcAccess,
                     SwvkAccessOp                   accessOp);

    void accessImage(SwvkCmdBuffer         cmdBuffer,
                     const SwvkImageView&  imageView,
                     VkPipelineStageFlags2 srcStages,
                     VkAccessFlags2        srcAccess,
                     SwvkAccessOp          accessOp);

    void accessImage(SwvkCmdBuffer                  cmdBuffer,
                     const SwvkImage&               image,
                     const VkImageSubresourceRange& subresources,
                     VkImageLayout                  srcLayout,
                     VkPipelineStageFlags2          srcStages,
                     VkAccessFlags2                 srcAccess,
                     VkImageLayout                  dstLayout,
                     VkPipelineStageFlags2          dstStages,
                     VkAccessFlags2                 dstAccess,
                     SwvkAccessOp                   accessOp);

    void accessImageRegion(SwvkCmdBuffer                   cmdBuffer,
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
                           SwvkAccessOp                    accessOp);

    /// @brief Adds the barriers after an upload to an image, and gives it to the graphics queue
    void accessImageTransfer(const SwvkImage&               image,
                             const VkImageSubresourceRange& subresources,
                             VkImageLayout                  srcLayout,
                             VkPipelineStageFlags2          srcStages,
                             VkAccessFlags2                 srcAccess);

    /// @brief Adds the barrier after an access to a range of a buffer, for its regular use
    void accessBuffer(SwvkCmdBuffer         cmdBuffer,
                      const SwvkBuffer&     buffer,
                      VkDeviceSize          offset,
                      VkDeviceSize          size,
                      VkPipelineStageFlags2 srcStages,
                      VkAccessFlags2        srcAccess,
                      SwvkAccessOp          accessOp);

    void accessBuffer(SwvkCmdBuffer          cmdBuffer,
                      const SwvkBufferSlice& bufferSlice,
                      VkPipelineStageFlags2  srcStages,
                      VkAccessFlags2         srcAccess,
                      SwvkAccessOp           accessOp);

    void accessBuffer(SwvkCmdBuffer         cmdBuffer,
                      const SwvkBufferView& bufferView,
                      VkPipelineStageFlags2 srcStages,
                      VkAccessFlags2        srcAccess,
                      SwvkAccessOp          accessOp);

    /// @brief Adds the barriers after an upload to a buffer
    void accessBufferTransfer(const SwvkBuffer&     buffer,
                              VkPipelineStageFlags2 srcStages,
                              VkAccessFlags2        srcAccess);

    /// @brief Records the barriers for the execution command buffer
    ///
    /// Not while a render pass is active, unless it is unsynchronized and about to end.
    void               flushBarriers();

    [[nodiscard]] auto resourceHasAccess(const SwvkBuffer& buffer,
                                         VkDeviceSize      offset,
                                         VkDeviceSize      size,
                                         SwvkAccess        access,
                                         SwvkAccessOp      accessOp) const -> bool;

    [[nodiscard]] auto resourceHasAccess(const SwvkBufferView& bufferView,
                                         SwvkAccess            access,
                                         SwvkAccessOp          accessOp) const -> bool;

    [[nodiscard]] auto resourceHasAccess(const SwvkImage&               image,
                                         const VkImageSubresourceRange& subresources,
                                         SwvkAccess                     access,
                                         SwvkAccessOp                   accessOp) const -> bool;

    [[nodiscard]] auto resourceHasAccess(const SwvkImage&                image,
                                         const VkImageSubresourceLayers& subresources,
                                         VkOffset3D                      offset,
                                         VkExtent3D                      extent,
                                         SwvkAccess                      access,
                                         SwvkAccessOp                    accessOp) const -> bool;

    [[nodiscard]] auto resourceHasAccess(const SwvkImageView& imageView,
                                         SwvkAccess           access,
                                         SwvkAccessOp         accessOp) const -> bool;

    [[nodiscard]] auto getBarrierBatch(SwvkCmdBuffer cmdBuffer) noexcept -> SwvkBarrierBatch&;

    /// @brief Finds the earliest command buffer that a transfer can be recorded into
    ///
    /// Avoids barriers and interrupted render passes. May replace the storage of a buffer that is
    /// going to be overwritten entirely.
    /// @param cmdBuffer Preferred command buffer
    /// @param batch What the transfer does. Resources that it reads come first if possible.
    /// @returns Command buffer to use. If it is the execution command buffer, the caller has to end
    ///          the render pass.
    [[nodiscard]] auto prepareOutOfOrderTransfer(SwvkCmdBuffer cmdBuffer, AccessBatch batch)
      -> SwvkCmdBuffer;

    [[nodiscard]] auto prepareOutOfOrderTransfer(SwvkCmdBuffer cmdBuffer,
                                                 SwvkBuffer&   buffer,
                                                 VkDeviceSize  offset,
                                                 VkDeviceSize  size,
                                                 SwvkAccess    access) -> SwvkCmdBuffer;

    [[nodiscard]] auto prepareOutOfOrderTransfer(SwvkCmdBuffer                  cmdBuffer,
                                                 const SwvkImage&               image,
                                                 const VkImageSubresourceRange& subresources,
                                                 bool                           discard,
                                                 SwvkAccess access) -> SwvkCmdBuffer;

    /// @returns Whether layout transitions of an image can go before all regular commands
    [[nodiscard]] auto prepareOutOfOrderTransition(const SwvkImage& image) const noexcept -> bool;

    // Backing storage of resources: context_storage.cxx

    /// @brief Replaces the storage of an image and adds usage
    /// @param image The image to invalidate
    /// @param slice New backing storage
    /// @param usageInfo Added usage info
    /// @param layout Initial layout of the new storage
    void invalidateImageWithUsage(const Rc<SwvkImage>&         image,
                                  Rc<SwvkResourceAllocation>&& slice,
                                  const SwvkImageUsageInfo&    usageInfo,
                                  VkImageLayout                layout);

    /// @returns A view like the given one that supports the usage, or null if the image cannot
    [[nodiscard]] auto ensureImageViewCompatibility(const Rc<SwvkImageView>& view,
                                                    VkImageUsageFlagBits     usage)
      -> Rc<SwvkImageView>;

    /// @brief Moves resources to new storage, including their contents
    ///
    /// Must not be called inside a render pass.
    void relocateResources(dakt::span<const SwvkRelocateBufferInfo> bufferInfos,
                           dakt::span<const SwvkRelocateImageInfo>  imageInfos);

    /// @brief Moves some of the resources that the memory allocator wants to have moved
    void relocateQueuedResources();

    /// @returns A device-local buffer that has at least the given size and is filled with zeros
    [[nodiscard]] auto createZeroBuffer(VkDeviceSize size) -> Rc<SwvkBuffer>;

    // Clears: context_clear.cxx

    /// @brief Folds a clear into the next render pass if possible
    /// @param imageView The view to clear
    /// @param attachmentIndex Attachment of the framebuffer that is the same view, or -1
    /// @param discardAspects Aspects to discard
    /// @param clearAspects Aspects to clear
    /// @param clearValue The clear value
    /// @returns The clear, if it needs a render pass of its own
    [[nodiscard]] auto batchClear(const Rc<SwvkImageView>& imageView,
                                  int32t                   attachmentIndex,
                                  VkImageAspectFlags       discardAspects,
                                  VkImageAspectFlags       clearAspects,
                                  VkClearValue clearValue) -> dakt::optional<SwvkClearInfo>;

    void               performClears(const SwvkClearBatch& batch);

    void               deferClear(const Rc<SwvkImageView>& imageView,
                                  VkImageAspectFlags       clearAspects,
                                  VkClearValue             clearValue);

    void deferDiscard(const Rc<SwvkImageView>& imageView, VkImageAspectFlags discardAspects);

    /// @brief Executes deferred clears in the active render pass
    ///
    /// All of them have to be for attachments that are bound and writable.
    void flushClearsInline();

    /// @brief Executes deferred clears outside of render passes
    /// @param useRenderPass Whether the next render pass can take those that match its attachments
    void flushClears(bool useRenderPass);

    void clearImageViewFb(const Rc<SwvkImageView>& imageView,
                          VkOffset3D               offset,
                          VkExtent3D               extent,
                          VkImageAspectFlags       aspect,
                          VkClearValue             value);

    void clearImageViewCs(const Rc<SwvkImageView>& imageView,
                          VkOffset3D               offset,
                          VkExtent3D               extent,
                          VkClearValue             value);

    // Render passes: context_renderpass.cxx

    void beginRenderPass();

    /// @brief Ends the current render pass, if any
    ///
    /// Upstream's @c endCurrentPass, which also ended compute passes, is the same method here.
    /// @param suspend Whether rendering is likely to go on with the same render targets. If not,
    ///                deferred clears are executed and images return to their default layout, even
    ///                if no render pass is active.
    void endRenderPass(bool suspend);

    /// @brief Applies the bound render targets, and ends the render pass if that is necessary
    void updateRenderTargets();

    void acquireRenderTargets(const SwvkFramebufferInfo& framebufferInfo, SwvkRenderPassOps& ops);
    void releaseRenderTargets();

    void renderPassBindFramebuffer(const SwvkFramebufferInfo& framebufferInfo,
                                   SwvkRenderPassOps&         ops);
    void renderPassUnbindFramebuffer();

    void flushRenderPassDiscards();
    void flushRenderPassResolves();

    /// @brief Executes the deferred resolves that were not folded into the render pass
    void flushResolves();

    void finalizeLoadStoreOps();

    void beginRenderPassDebugRegion();

    // Pipeline state: context_pipeline.cxx

    /// @brief Looks up the pipeline for the bound shaders
    /// @returns Whether there is one
    [[nodiscard]] auto updateGraphicsPipeline() -> bool;

    /// @brief Binds the variant of the pipeline for the current state
    /// @returns Whether there is one
    [[nodiscard]] auto updateGraphicsPipelineState() -> bool;

    [[nodiscard]] auto lookupGraphicsPipeline(const SwvkGraphicsPipelineShaders& shaders)
      -> SwvkGraphicsPipeline*;

    /// @brief Changes the set of specialization constants that are in use
    void resetSpecConstants(uint32t newMask);

    void updateSpecConstants();

    void updateDynamicState();

    // Descriptors and push data: context_resources.cxx

    /// @brief Binds all resources that have changed
    /// @returns @c false if there is no memory for descriptors or specialization data until the
    ///          render pass has ended
    [[nodiscard]] auto updateGraphicsShaderResources() -> bool;

    /// @tparam AlwaysTrack Whether to add barriers for all resources, not only for those that
    ///                     graphics shaders write
    template <bool AlwaysTrack>
    [[nodiscard]] auto updateResourceBindings(const SwvkPipelineBindings& layout) -> bool;

    template <bool AlwaysTrack>
    void updateDescriptorSetsBindings(const SwvkPipelineBindings& layout);

    template <SwvkBindingModel Model, bool AlwaysTrack>
    [[nodiscard]] auto updateDescriptorHeapBindings(const SwvkPipelineBindings& layout) -> bool;

    template <bool AlwaysTrack> void updatePushDataBindings(const SwvkPipelineBindings& layout);

    /// @brief Gathers push data for the bound pipeline and records it
    void               updatePushData();

    void               updateSamplerSet(const SwvkPipelineLayout& layout);

    [[nodiscard]] auto allocateSpecDataBuffer(const SwvkPipelineLayout& layout)
      -> SwvkResourceBufferInfo;

    void resizeDescriptorArrays(uint32t bindingCount);

    template <bool AlwaysTrack>
    void trackUniformBufferBinding(const SwvkShaderDescriptor& binding,
                                   const SwvkBufferSlice&      slice);

    template <bool AlwaysTrack, bool IsWritable>
    void trackBufferViewBinding(const SwvkShaderDescriptor& binding, SwvkBufferView& view);

    template <bool AlwaysTrack, bool IsWritable>
    void trackImageViewBinding(const SwvkShaderDescriptor& binding, SwvkImageView& view);

    [[nodiscard]] auto getActivePipelineLayoutType() const noexcept -> SwvkPipelineLayoutType {
      return m_flags.test(SwvkContextFlag::kGpIndependentSets)
               ? SwvkPipelineLayoutType::kIndependent
               : SwvkPipelineLayoutType::kMerged;
    }

    // Draws: context_draw.cxx

    template <bool Indexed, typename T> void drawGeneric(dakt::span<const T> draws);

    /// @brief Applies all state and starts the render pass
    /// @tparam Indexed Whether the draw uses the index buffer
    /// @tparam Resolve Whether implicit resolves may still be necessary
    /// @returns Whether the draw can be recorded
    template <bool Indexed, bool Resolve = true> [[nodiscard]] auto commitGraphicsState() -> bool;

    /// @returns Whether the render pass can start without a barrier for untracked resources
    [[nodiscard]] auto renderPassStartUnsynchronized() const -> bool;

    /// @returns Whether draws that are merged need barriers in between
    [[nodiscard]] auto needsDrawBarriers() const noexcept -> bool {
      return m_state.gp.flags.test(SwvkGraphicsPipelineFlag::kUnrollMergedDraws);
    }

    /// @returns Whether the next draw has to wait for earlier commands
    template <bool Indexed> [[nodiscard]] auto checkGraphicsHazards() -> bool;

    [[nodiscard]] auto checkResourceHazards(const SwvkPipelineBindings& layout) -> bool;

    [[nodiscard]] auto checkBufferBarrier(const SwvkBufferSlice& bufferSlice,
                                          VkAccessFlags          access,
                                          SwvkAccessOp           accessOp) const -> bool;

    [[nodiscard]] auto checkBufferViewBarrier(const SwvkBufferView& bufferView,
                                              VkAccessFlags         access,
                                              SwvkAccessOp          accessOp) const -> bool;

    [[nodiscard]] auto checkImageViewBarrier(const SwvkImageView& imageView,
                                             VkAccessFlags        access,
                                             SwvkAccessOp         accessOp) const -> bool;

    void               updateIndexBufferBinding();
    void               updateVertexBufferBindings();

    // Copies between buffers and images: context_copy_buffer.cxx

    template <bool ToImage>
    void copyImageBufferData(SwvkCmdBuffer                   cmdBuffer,
                             const Rc<SwvkImage>&            image,
                             const VkImageSubresourceLayers& imageSubresource,
                             VkOffset3D                      imageOffset,
                             VkExtent3D                      imageExtent,
                             VkImageLayout                   imageLayout,
                             const SwvkResourceBufferInfo&   bufferSlice,
                             VkDeviceSize                    bufferRowAlignment,
                             VkDeviceSize                    bufferSliceAlignment);

    void copyBufferToImageHw(const Rc<SwvkImage>&            image,
                             const VkImageSubresourceLayers& imageSubresource,
                             VkOffset3D                      imageOffset,
                             VkExtent3D                      imageExtent,
                             const Rc<SwvkBuffer>&           buffer,
                             VkDeviceSize                    bufferOffset,
                             VkDeviceSize                    bufferRowAlignment,
                             VkDeviceSize                    bufferSliceAlignment);

    void copyBufferToImageFb(const Rc<SwvkImage>&            image,
                             const VkImageSubresourceLayers& imageSubresource,
                             VkOffset3D                      imageOffset,
                             VkExtent3D                      imageExtent,
                             const Rc<SwvkBuffer>&           buffer,
                             VkDeviceSize                    bufferOffset,
                             VkDeviceSize                    bufferRowAlignment,
                             VkDeviceSize                    bufferSliceAlignment,
                             VkFormat                        bufferFormat);

    void copyImageToBufferHw(const Rc<SwvkBuffer>&           buffer,
                             VkDeviceSize                    bufferOffset,
                             VkDeviceSize                    bufferRowAlignment,
                             VkDeviceSize                    bufferSliceAlignment,
                             const Rc<SwvkImage>&            image,
                             const VkImageSubresourceLayers& imageSubresource,
                             VkOffset3D                      imageOffset,
                             VkExtent3D                      imageExtent);

    void copyImageToBufferCs(const Rc<SwvkBuffer>&           buffer,
                             VkDeviceSize                    bufferOffset,
                             VkDeviceSize                    bufferRowAlignment,
                             VkDeviceSize                    bufferSliceAlignment,
                             VkFormat                        bufferFormat,
                             const Rc<SwvkImage>&            image,
                             const VkImageSubresourceLayers& imageSubresource,
                             VkOffset3D                      imageOffset,
                             VkExtent3D                      imageExtent);

    // Copies between images: context_copy_image.cxx

    void copyImageHw(const Rc<SwvkImage>&            dstImage,
                     const VkImageSubresourceLayers& dstSubresource,
                     VkOffset3D                      dstOffset,
                     const Rc<SwvkImage>&            srcImage,
                     const VkImageSubresourceLayers& srcSubresource,
                     VkOffset3D                      srcOffset,
                     VkExtent3D                      extent);

    void copyImageFb(const Rc<SwvkImage>&     dstImage,
                     VkImageSubresourceLayers dstSubresource,
                     VkOffset3D               dstOffset,
                     const Rc<SwvkImage>&     srcImage,
                     VkImageSubresourceLayers srcSubresource,
                     VkOffset3D               srcOffset,
                     VkExtent3D               extent);

    /// @brief Turns a copy of an image that is about to be cleared into a clear
    /// @returns Whether that was possible
    [[nodiscard]] auto copyImageClear(const Rc<SwvkImage>&            dstImage,
                                      const VkImageSubresourceLayers& dstSubresource,
                                      VkOffset3D                      dstOffset,
                                      VkExtent3D                      dstExtent,
                                      const Rc<SwvkImage>&            srcImage,
                                      const VkImageSubresourceLayers& srcSubresource) -> bool;

    /// @brief Copies from an attachment of the active render pass without ending it
    /// @returns Whether that was possible
    [[nodiscard]] auto copyImageInline(const Rc<SwvkImage>&            dstImage,
                                       const VkImageSubresourceLayers& dstSubresource,
                                       VkOffset3D                      dstOffset,
                                       const Rc<SwvkImage>&            srcImage,
                                       const VkImageSubresourceLayers& srcSubresource,
                                       VkOffset3D                      srcOffset,
                                       VkExtent3D                      extent) -> bool;

    // Blits and mip maps: context_blit.cxx

    void blitImageFb(Rc<SwvkImageView>                dstView,
                     dakt::span<const VkOffset3D, 2U> dstOffsets,
                     Rc<SwvkImageView>                srcView,
                     dakt::span<const VkOffset3D, 2U> srcOffsets,
                     VkFilter                         filter);

    void blitImageHw(const Rc<SwvkImageView>&         dstView,
                     dakt::span<const VkOffset3D, 2U> dstOffsets,
                     const Rc<SwvkImageView>&         srcView,
                     dakt::span<const VkOffset3D, 2U> srcOffsets,
                     VkFilter                         filter);

    void generateMipmapsHw(const Rc<SwvkImageView>& imageView, VkFilter filter);
    void generateMipmapsFb(const Rc<SwvkImageView>& imageView, VkFilter filter);
    void generateMipmapsCs(const Rc<SwvkImageView>& imageView);

    /// @returns A sampler that clamps to the edge and has no mip filter
    [[nodiscard]] auto createBlitSampler(VkFilter filter) -> Rc<SwvkSampler>;

    /// @brief Allocates device-local memory for the current command list
    ///
    /// If there is no memory left, this submits the command list and waits for earlier uses of the
    /// scratch buffer. Call it before anything of the operation is recorded.
    /// @returns The memory, which is tracked as written
    [[nodiscard]] auto allocateScratchMemory(VkDeviceSize alignment, VkDeviceSize size)
      -> SwvkResourceBufferInfo;

    // Resolves: context_resolve.cxx

    void resolveImageHw(const Rc<SwvkImage>&  dstImage,
                        const Rc<SwvkImage>&  srcImage,
                        const VkImageResolve& region);

    /// @param dstImage Destination image
    /// @param srcImage Source image
    /// @param region Region to resolve
    /// @param format Format for the resolve operation
    /// @param mode Image resolve mode, for the color or depth aspect
    /// @param stencilMode Stencil resolve mode
    /// @param flushClears Whether deferred clears belong before the resolve
    void resolveImageRp(const Rc<SwvkImage>&  dstImage,
                        const Rc<SwvkImage>&  srcImage,
                        const VkImageResolve& region,
                        VkFormat              format,
                        VkResolveModeFlagBits mode,
                        VkResolveModeFlagBits stencilMode,
                        bool                  flushClears);

    void resolveImageFb(const Rc<SwvkImage>&  dstImage,
                        const Rc<SwvkImage>&  srcImage,
                        const VkImageResolve& region,
                        VkFormat              format,
                        VkResolveModeFlagBits depthMode,
                        VkResolveModeFlagBits stencilMode,
                        uint32t               sample,
                        uint32t               stencilBits);

    /// @brief Turns a resolve of an image that is about to be cleared into a clear
    /// @returns Whether that was possible
    [[nodiscard]] auto resolveImageClear(const Rc<SwvkImage>&  dstImage,
                                         const Rc<SwvkImage>&  srcImage,
                                         const VkImageResolve& region,
                                         VkFormat              format) -> bool;

    /// @brief Leaves a resolve to the end of the render pass that the source is an attachment of
    /// @returns Whether that was possible
    [[nodiscard]] auto resolveImageInline(const Rc<SwvkImage>&  dstImage,
                                          const Rc<SwvkImage>&  srcImage,
                                          const VkImageResolve& region,
                                          VkFormat              format,
                                          VkResolveModeFlagBits depthMode,
                                          VkResolveModeFlagBits stencilMode) -> bool;

    /// @brief Resolves the multisampled images that shaders read as regular ones
    void flushImplicitResolves();
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_CONTEXT_HXX
