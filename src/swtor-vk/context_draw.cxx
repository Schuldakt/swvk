/// @file context_draw.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws of the context, and everything that has to be in place before one
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <type_traits>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/implicit_resolve.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/stats.hxx>
#include <util/bit.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Checks whether a command has to wait for earlier ones that use the same resource
/// @param hasPendingAccess Called with the kind of access to look for
/// @param access What the command does
template <typename Pred>
[[nodiscard]] auto checkResourceBarrier(const Pred& hasPendingAccess, VkAccessFlags access)
  -> bool {
  // If we're only reading the resource, only pending writes matter for synchronization purposes
  if (hasPendingAccess(SwvkAccess::kWrite)) {
    return true;
  }

  // Check if there are any pending reads to avoid write-after-read issues
  return (access & vk::kAccessWriteMask) != 0U && hasPendingAccess(SwvkAccess::kRead);
}

[[nodiscard]] auto makeMultiDraw(const VkDrawIndirectCommand& draw) noexcept -> VkMultiDrawInfoEXT {
  return {.firstVertex = draw.firstVertex, .vertexCount = draw.vertexCount};
}

[[nodiscard]] auto makeMultiDraw(const VkDrawIndexedIndirectCommand& draw) noexcept
  -> VkMultiDrawIndexedInfoEXT {
  return {
   .firstIndex   = draw.firstIndex,
   .indexCount   = draw.indexCount,
   .vertexOffset = draw.vertexOffset,
  };
}

} // namespace

struct SwvkContext::DrawHelpers {
    /// @brief What is bound for each binding of the input layout, in its order
    struct VertexBuffers {
        dakt::array<VkBuffer, kMaxNumVertexBindings>     buffers = {};
        dakt::array<VkDeviceSize, kMaxNumVertexBindings> offsets = {};
        dakt::array<VkDeviceSize, kMaxNumVertexBindings> lengths = {};
        dakt::array<VkDeviceSize, kMaxNumVertexBindings> strides = {};
    };

    static void drawSingle(SwvkCommandList& list, const VkDrawIndirectCommand& draw) {
      list.cmdDraw(draw.vertexCount, draw.instanceCount, draw.firstVertex, draw.firstInstance);
    }

    static void drawSingle(SwvkCommandList& list, const VkDrawIndexedIndirectCommand& draw) {
      list.cmdDrawIndexed(draw.indexCount,
                          draw.instanceCount,
                          draw.firstIndex,
                          draw.vertexOffset,
                          draw.firstInstance);
    }

    static void drawMulti(SwvkCommandList&                     list,
                          dakt::span<const VkMultiDrawInfoEXT> batch,
                          uint32t                              instanceCount,
                          uint32t                              firstInstance) {
      list.cmdDrawMulti(batch, instanceCount, firstInstance);
    }

    static void drawMulti(SwvkCommandList&                            list,
                          dakt::span<const VkMultiDrawIndexedInfoEXT> batch,
                          uint32t                                     instanceCount,
                          uint32t                                     firstInstance) {
      list.cmdDrawMultiIndexed(batch, instanceCount, firstInstance);
    }

    /// @brief Records draws that have the same instances
    template <typename T> static void drawBatch(SwvkContext& context, dakt::span<const T> draws) {
      using MultiDraw       = decltype(makeMultiDraw(draws.front()));

      SwvkCommandList& list = *context.m_cmd;

      if (context.m_features.test(SwvkContextFeature::kDirectMultiDraw)) {
        // Upstream leaves this uninitialized. Setting it to zero takes about 10 ns.
        dakt::array<MultiDraw, kDirectMultiDrawBatchSize> batch = {};
        dakt::ranges::transform(
          draws, batch.begin(), [](const T& draw) -> MultiDraw { return makeMultiDraw(draw); });

        drawMulti(list,
                  dakt::span<const MultiDraw>(batch).first(draws.size()),
                  draws.front().instanceCount,
                  draws.front().firstInstance);
      } else {
        // This path only really exists for consistency reasons; all drivers we care about support
        // MultiDraw natively, but debug tools may not.
        const bool bLabel = context.m_features.test(SwvkContextFeature::kDebugUtils);

        if (bLabel) [[unlikely]] {
          constexpr bool     kIndexed = dakt::is_same_v<T, VkDrawIndexedIndirectCommand>;
          const dakt::string Label    = str::format(
            kIndexed ? "vkCmdDrawMultiIndexedEXT" : "vkCmdDrawMultiEXT", "(", draws.size(), ")");
          list.cmdBeginDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer,
                                       vk::makeLabel(0U, Label.c_str()));
        }

        for (const T& draw : draws) {
          drawSingle(list, draw);
        }

        if (bLabel) [[unlikely]] {
          list.cmdEndDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer);
        }
      }

      list.addStatCtr(SwvkStatCounter::kCmdDrawCalls, 1U);
      list.addStatCtr(SwvkStatCounter::kCmdDrawsMerged, draws.size() - 1U);
    }

    /// @returns Number of draws at the front that can be merged
    template <typename T>
    [[nodiscard]] static auto countMergeable(dakt::span<const T> draws) noexcept -> usize {
      const usize Limit = dakt::min<usize>(draws.size(), kDirectMultiDrawBatchSize);
      usize       count = 1U;

      while (count
             < Limit
             && draws[count].instanceCount
             == draws.front().instanceCount
             && draws[count].firstInstance
             == draws.front().firstInstance) {
        count += 1U;
      }

      return count;
    }

    /// @brief Makes sure that the depth image can be used with centered sample locations
    static void ensureSampleLocations(SwvkContext& context) {
      const auto& view = context.m_state.om.framebufferInfo.attachments().depth.view;

      if (view == nullptr) {
        return;
      }

      const Rc<SwvkImage>      Image(view->image());
      const VkImageCreateFlags Flags = VK_IMAGE_CREATE_SAMPLE_LOCATIONS_COMPATIBLE_DEPTH_BIT_EXT;

      if (context.m_device->canUseSampleLocations(Image->info().sampleCount)
          && (Image->info().flags & Flags)
          == 0U) {
        context.endRenderPass(true);

        SwvkImageUsageInfo usage;
        usage.flags = Flags;

        context.ensureImageCompatibility(Image, usage);
      }
    }

    /// @brief Decides about the synchronization of the next render pass
    static void prepareRenderPass(SwvkContext& context) {
      // Check whether we can actually start the render pass as unsynchronized
      if (context.renderPassStartUnsynchronized()) {
        context.m_flags.set(SwvkContextFlag::kGpRenderPassUnsynchronized);
        context.m_unsynchronized_draw_count = 0U;
      }

      // Dirty all relevant state and descriptor sets if there is no active render pass so that we
      // actually check all bound resources for hazards as necessary. Otherwise, descriptor state
      // will only be dirtied once we actually start the render pass, which may be too late.
      context.m_descriptor_state.dirtyStages(VK_SHADER_STAGE_ALL_GRAPHICS);

      context.m_flags.set(SwvkContextFlag::kGpDirtyIndexBuffer,
                          SwvkContextFlag::kGpDirtyVertexBuffers);
    }

    /// @brief Flushes barriers if the draw has to wait for earlier commands
    template <bool Indexed> static void flushHazards(SwvkContext& context) {
      const bool bHasStorage =
        context.m_state.gp.flags.test(SwvkGraphicsPipelineFlag::kHasStorageDescriptors);

      if (!bHasStorage
          && !context.m_flags.any(SwvkContextFlag::kGpRenderPassSideEffects,
                                  SwvkContextFlag::kGpRenderPassUnsynchronized)) {
        return;
      }

      // If either the current pipeline has side effects or if there are pending writes from
      // previous draws, check for hazards. This also tracks any resources written for the first
      // time, but does not emit any barriers on its own so calling this outside a render pass is
      // safe. This also implicitly dirties all state for which we need to track resource access.
      //
      // If the render pass is currently unsynchronized, we need to manually flush barriers
      // afterwards. We will have done full resource tracking, so skipping the global barrier is
      // still fine in that case.
      if (context.checkGraphicsHazards<Indexed>()) {
        context.endRenderPass(true);
        context.flushBarriers();
      }

      // The render pass flag gets reset when the render pass ends, so set it late
      if (bHasStorage) {
        context.m_flags.set(SwvkContextFlag::kGpRenderPassSideEffects);
      }

      if (context.m_flags.test(SwvkContextFlag::kGpRenderPassUnsynchronized)) {
        context.m_unsynchronized_draw_count += 1U;

        // In case we entered an unsynchronized render pass with no pending writes, i.e. if we
        // issued a barrier before the pass, we can trivially revert the pass to the regularly
        // synchronized mode if the render pass happens to be big. This isn't common, but Ashes of
        // the Singularity hits this case.
        //
        // Doing this is safe even in case shader writes are used, because we keep the actual
        // tracking info intact. On the other hand, we cannot safely do this if there are any
        // pending writes without issuing a barrier.
        if (context.m_unsynchronized_draw_count
            == kMaxUnsynchronizedDraws
            && !context.m_exec_barriers.hasPendingAccess(vk::kAccessWriteMask)) {
          context.m_flags.clr(SwvkContextFlag::kGpRenderPassUnsynchronized);
        }
      }
    }

    /// @brief Makes sure that resources can be bound after that has failed
    ///
    /// Ends the render pass, so all state has to be set up again.
    static void makeDescriptorSpace(SwvkContext& context) {
      if (context.m_features.any(SwvkContextFeature::kDescriptorHeap,
                                 SwvkContextFeature::kDescriptorBuffer)) {
        // This can only happen if we were inside a secondary command buffer. Technically it would
        // be sufficient to only restart the secondary command buffer, but this should almost never
        // happen in practice anyway so avoid the complexity and just suspend the render pass.
        context.endRenderPass(true);

        context.m_cmd->createDescriptorRange();
        context.m_cmd->ensureDescriptorHeapBinding();
      } else {
        // There is no memory for specialization data while earlier draws use what there is. Once
        // they are done, the buffer can be written again.
        context.flushCommandList(nullptr, 0U);
        context.m_device->waitForResource(*context.m_spec_buffer, SwvkAccess::kRead);
      }
    }

    /// @brief Makes sure that a render pass for the bound render targets is active
    template <bool Indexed> static void commitRenderPass(SwvkContext& context) {
      // End render pass if there are pending resolves
      if (context.m_flags.any(SwvkContextFlag::kGpDirtyRenderTargets,
                              SwvkContextFlag::kGpRenderPassNeedsFlush)) {
        context.updateRenderTargets();
      }

      // If a depth-stencil image is bound used with non-default sample locations, make sure that
      // the image actually has the compat flag set.
      if (context.m_state.gp.state.useSampleLocations()) [[unlikely]] {
        ensureSampleLocations(context);
      }

      if (!context.m_flags.test(SwvkContextFlag::kGpRenderPassActive)) {
        prepareRenderPass(context);
      }

      flushHazards<Indexed>(context);

      // Start the render pass. This must happen before any render state is set up so that we can
      // safely use secondary command buffers.
      if (!context.m_flags.test(SwvkContextFlag::kGpRenderPassActive)) {
        context.beginRenderPass();
      }

      // If there are any pending clears, record them now
      if (!context.m_deferred_clears.empty()) [[unlikely]] {
        context.flushClearsInline();
      }
    }

    /// @brief Tracks a buffer that the vertex input stage reads
    static void
    trackInputBuffer(SwvkContext& context, const SwvkBufferSlice& slice, VkAccessFlags2 access) {
      if (context.m_flags.test(SwvkContextFlag::kGpRenderPassUnsynchronized)
          || slice.buffer()->hasGfxStores()) {
        context.accessBuffer(SwvkCmdBuffer::kExecBuffer,
                             slice,
                             VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                             access,
                             SwvkAccessOp());
      }

      context.m_cmd->track(slice.buffer(), SwvkAccess::kRead);
    }

    /// @returns Whether an index or vertex buffer that is about to be bound has pending writes
    [[nodiscard]] static auto checkInputBuffer(const SwvkContext&     context,
                                               const SwvkBufferSlice& slice,
                                               VkAccessFlags          access) -> bool {
      return slice.length()
             != 0U
             && (context.m_flags.test(SwvkContextFlag::kGpRenderPassUnsynchronized)
                 || slice.buffer()->hasGfxStores())
             && context.checkBufferBarrier(slice, access, SwvkAccessOp());
    }

    /// @brief Puts vertex strides into the pipeline state if they cannot be dynamic
    static void applyVertexStrides(SwvkContext& context, const VertexBuffers& vbos, bool dynamic) {
      SwvkGraphicsPipelineStateInfo& state = context.m_state.gp.state;

      for (uint32t i = 0U; i < state.il.bindingCount(); i++) {
        const uint32t Stride = dynamic ? 0U : static_cast<uint32t>(vbos.strides[i]);

        if (state.ilBindings[i].stride() != Stride) {
          state.ilBindings[i].setStride(Stride);
          context.m_flags.set(SwvkContextFlag::kGpDirtyPipelineState);
        }
      }

      if (dynamic) {
        context.m_flags.set(SwvkContextFlag::kGpDynamicVertexStrides);
      } else {
        context.m_flags.clr(SwvkContextFlag::kGpDynamicVertexStrides);
      }
    }

    /// @brief Checks a resource that the pipeline writes, and marks it as written by shaders
    /// @param checkEverything Whether resources are tracked that no graphics shader has written
    [[nodiscard]] static auto checkWrittenResource(const SwvkContext&          context,
                                                   const SwvkShaderDescriptor& binding,
                                                   bool checkEverything) -> bool {
      const SwvkViewPair& slot = context.m_resources[binding.getResourceIndex()];

      switch (binding.getDescriptorType()) {
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
          if (slot.bufferView == nullptr) {
            return false;
          }

          if (checkEverything || slot.bufferView->buffer()->hasGfxStores()) {
            return context.checkBufferViewBarrier(
              *slot.bufferView, binding.getAccess(), binding.getAccessOp());
          }

          return !slot.bufferView->buffer()->trackGfxStores();

        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
          if (slot.imageView == nullptr) {
            return false;
          }

          if (checkEverything || slot.imageView->hasGfxStores()) {
            return context.checkImageViewBarrier(
              *slot.imageView, binding.getAccess(), binding.getAccessOp());
          }

          return !slot.imageView->image()->trackGfxStores();

        default: return false;
      }
    }

    /// @brief Checks a resource that the pipeline only reads
    /// @param checkEverything Whether resources are tracked that no graphics shader has written
    [[nodiscard]] static auto checkReadResource(const SwvkContext&          context,
                                                const SwvkShaderDescriptor& binding,
                                                bool checkEverything) -> bool {
      if (binding.isUniformBuffer()) {
        const SwvkBufferSlice& slice = context.m_uniform_buffers[binding.getResourceIndex()];

        return slice.length()
               != 0U
               && (checkEverything || slice.buffer()->hasGfxStores())
               && context.checkBufferBarrier(slice, binding.getAccess(), SwvkAccessOp());
      }

      const SwvkViewPair& slot = context.m_resources[binding.getResourceIndex()];

      switch (binding.getDescriptorType()) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
          return slot.bufferView
                 != nullptr
                 && (checkEverything || slot.bufferView->buffer()->hasGfxStores())
                 && context.checkBufferViewBarrier(
                   *slot.bufferView, binding.getAccess(), SwvkAccessOp());

        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
          return slot.imageView
                 != nullptr
                 && (checkEverything || slot.imageView->hasGfxStores())
                 && context.checkImageViewBarrier(
                   *slot.imageView, binding.getAccess(), SwvkAccessOp());

        default: return false;
      }
    }
};

void SwvkContext::draw(dakt::span<const VkDrawIndirectCommand> draws) {
  drawGeneric<false>(draws);
}

void SwvkContext::drawIndexed(dakt::span<const VkDrawIndexedIndirectCommand> draws) {
  drawGeneric<true>(draws);
}

template <bool Indexed, typename T> void SwvkContext::drawGeneric(dakt::span<const T> draws) {
  if (!commitGraphicsState<Indexed>()) {
    return;
  }

  if (draws.size() == 1U) {
    // Most common case, just emit a single draw
    DrawHelpers::drawSingle(*m_cmd, draws.front());
    m_cmd->addStatCtr(SwvkStatCounter::kCmdDrawCalls, 1U);
  } else if (needsDrawBarriers()) [[unlikely]] {
    // If the current pipeline has storage resource hazards, unroll draws and insert a barrier after
    // each one.
    for (usize i = 0U; i < draws.size(); i++) {
      if (i == 0U || commitGraphicsState<Indexed>()) {
        DrawHelpers::drawSingle(*m_cmd, draws[i]);
      }
    }

    m_cmd->addStatCtr(SwvkStatCounter::kCmdDrawCalls, draws.size());
  } else {
    while (!draws.empty()) {
      const usize Count = DrawHelpers::countMergeable(draws);
      DrawHelpers::drawBatch(*this, draws.first(Count));
      draws = draws.subspan(Count);
    }
  }
}

auto SwvkContext::renderPassStartUnsynchronized() const -> bool {
  // Don't even try if there is a depth buffer bound, this is most likely either a shadow pass or an
  // otherwise expensive main render pass.
  //
  // This will create some false positives, but that is okay.
  if (m_state.om.framebufferInfo.getDepthTarget().view != nullptr) {
    return false;
  }

  // Same for MSAA. This is actually necessary for correctness as well since handling render pass
  // resolves gets all sorts of problematic, and those cases are currently not handled.
  //
  // Otherwise, we are probably good. Post-processing and UI passes don't typically have a lot of
  // draws, or a lot of resources per draw.
  return m_state.gp.state.ms.sampleCount() <= VK_SAMPLE_COUNT_1_BIT;
}

void SwvkContext::updateIndexBufferBinding() {
  m_flags.clr(SwvkContextFlag::kGpDirtyIndexBuffer);

  const SwvkBufferSlice& indexBuffer = m_state.vi.indexBuffer;

  if (indexBuffer.length() == 0U) [[unlikely]] {
    // Bind null index buffer to read all zeroes, not too useful but well-defined
    m_cmd->cmdBindIndexBuffer2(VK_NULL_HANDLE, 0U, VK_WHOLE_SIZE, m_state.vi.indexType);
    return;
  }

  const SwvkResourceBufferInfo BufferInfo = indexBuffer.getSliceInfo();
  const VkDeviceSize           IndexSize =
    m_state.vi.indexType == VK_INDEX_TYPE_UINT16 ? sizeof(uint16t) : sizeof(uint32t);

  m_cmd->cmdBindIndexBuffer2(BufferInfo.buffer,
                             BufferInfo.offset,
                             BufferInfo.size & ~(IndexSize - 1U),
                             m_state.vi.indexType);

  DrawHelpers::trackInputBuffer(*this, indexBuffer, VK_ACCESS_INDEX_READ_BIT);

  m_render_pass_barrier_src.stages |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
  m_render_pass_barrier_src.access |= VK_ACCESS_INDEX_READ_BIT;
}

void SwvkContext::updateVertexBufferBindings() {
  m_flags.clr(SwvkContextFlag::kGpDirtyVertexBuffers);

  const uint32t BindingCount = m_state.gp.state.il.bindingCount();

  if (BindingCount == 0U) [[unlikely]] {
    return;
  }

  DrawHelpers::VertexBuffers vbos;
  bool                       dynamicStrides = true;

  // Set buffer handles and offsets for active bindings
  for (uint32t i = 0U; i < BindingCount; i++) {
    const uint32t          Binding = m_state.gp.state.ilBindings[i].binding();
    const SwvkBufferSlice& slice   = m_state.vi.vertexBuffers[Binding];

    if (slice.length() == 0U) [[unlikely]] {
      continue;
    }

    const SwvkResourceBufferInfo BufferInfo = slice.getSliceInfo();
    const uint32t                Stride     = m_state.vi.vertexStrides[Binding];

    vbos.buffers[i]                         = BufferInfo.buffer;
    vbos.offsets[i]                         = BufferInfo.offset;
    vbos.lengths[i]                         = BufferInfo.size;
    vbos.strides[i]                         = Stride;

    // Dynamic strides are only allowed if the stride is not smaller than highest attribute offset +
    // format size for given binding
    dynamicStrides = dynamicStrides && (Stride == 0U || Stride >= m_state.vi.vertexExtents[i]);

    DrawHelpers::trackInputBuffer(*this, slice, VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT);
  }

  // If vertex strides are static or if we are switching between static or dynamic strides, we'll
  // have to apply them to the pipeline state and also sort out our state flags
  if (!dynamicStrides || !m_flags.test(SwvkContextFlag::kGpDynamicVertexStrides)) [[unlikely]] {
    DrawHelpers::applyVertexStrides(*this, vbos, dynamicStrides);
  }

  // Vertex bindings get remapped when compiling the pipeline, so this actually does the right thing
  m_cmd->cmdBindVertexBuffers(0U,
                              dakt::span(vbos.buffers).first(BindingCount),
                              dakt::span(vbos.offsets).first(BindingCount),
                              dakt::span(vbos.lengths).first(BindingCount),
                              dakt::span(vbos.strides).first(dynamicStrides ? BindingCount : 0U));
}

template <bool Indexed, bool Resolve> auto SwvkContext::commitGraphicsState() -> bool {
  if (m_flags.test(SwvkContextFlag::kGpDirtyPipeline)) {
    if (!updateGraphicsPipeline()) [[unlikely]] {
      return false;
    }
  }

  DrawHelpers::commitRenderPass<Indexed>(*this);

  if (Indexed && m_flags.test(SwvkContextFlag::kGpDirtyIndexBuffer)) {
    updateIndexBufferBinding();
  }

  if (m_flags.test(SwvkContextFlag::kGpDirtyVertexBuffers)) {
    updateVertexBufferBindings();
  }

  if (m_flags.test(SwvkContextFlag::kGpDirtySpecConstants)) {
    updateSpecConstants();
  }

  if (m_flags.test(SwvkContextFlag::kGpDirtyPipelineState)) {
    if (!updateGraphicsPipelineState()) [[unlikely]] {
      return false;
    }
  }

  if (m_descriptor_state.hasDirtyResources(VK_SHADER_STAGE_ALL_GRAPHICS)
      || m_flags.all(SwvkContextFlag::kGpIndependentSets, SwvkContextFlag::kGpDirtySpecDataBlock)) {
    if (!updateGraphicsShaderResources()) [[unlikely]] {
      DrawHelpers::makeDescriptorSpace(*this);

      return commitGraphicsState<Indexed>();
    }

    if (Resolve && m_implicit_resolves.hasPendingResolves()) [[unlikely]] {
      // If implicit resolves are required for any of the shader bindings, we need to discard all
      // the state setup that we've done so far and try again
      endRenderPass(true);
      flushImplicitResolves();

      return commitGraphicsState<Indexed, false>();
    }
  }

  updateDynamicState();

  if (m_flags.all(SwvkContextFlag::kGpHasPushData, SwvkContextFlag::kDirtyPushData)) {
    updatePushData();
  }

  return true;
}

auto SwvkContext::checkResourceHazards(const SwvkPipelineBindings& layout) -> bool {
  constexpr VkAccessFlags2 kShaderReadAccess = VK_ACCESS_2_UNIFORM_READ_BIT
                                               | VK_ACCESS_2_SHADER_READ_BIT
                                               | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT
                                               | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;

  // For performance reasons, we generally want to skip tracking resources that are not written from
  // any graphics shaders, but in unsynchronized passes we have to check everything anyway.
  const bool bCheckEverything = m_flags.test(SwvkContextFlag::kGpRenderPassUnsynchronized);

  // Iterate over all resources that are actively being written by the shader pipeline. This must
  // not exit early unless everything is tracked, since extra resource tracking is required.
  //
  // If we ever transition an unsynchronized pass to a synchronized pass, we will have to issue a
  // barrier since we may have skipped per-resource store tracking.
  bool requiresBarrier        = false;

  for (const SwvkShaderDescriptor& binding : layout.getReadWriteResources()) {
    requiresBarrier =
      DrawHelpers::checkWrittenResource(*this, binding, bCheckEverything) || requiresBarrier;

    if (bCheckEverything && requiresBarrier) {
      return true;
    }
  }

  if (requiresBarrier) {
    return true;
  }

  // Only check read-only resources if there are any pending writes targeting them
  if (!m_exec_barriers.hasPendingAccess(vk::kAccessWriteMask)
      || !m_exec_barriers.hasTargetAccess(kShaderReadAccess)) {
    return false;
  }

  // For read-only resources, it is sufficient to check dirty bindings since any resource previously
  // bound as read-only cannot have been written by the same pipeline.
  const VkShaderStageFlags DirtyStages =
    layout.getNonemptyStageMask()
    & m_descriptor_state.getDirtyStageMask(
      SwvkDescriptorClass::kBuffer | SwvkDescriptorClass::kView | SwvkDescriptorClass::kVa);

  for (const uint32t StageIndex : bit::BitMask(DirtyStages)) {
    const auto Stage = static_cast<VkShaderStageFlagBits>(1U << StageIndex);

    // Check any view-based resource for hazards
    for (const SwvkShaderDescriptor& binding : layout.getReadOnlyResourcesForStage(Stage)) {
      if (DrawHelpers::checkReadResource(*this, binding, bCheckEverything)) {
        return true;
      }
    }
  }

  return false;
}

template <bool Indexed> auto SwvkContext::checkGraphicsHazards() -> bool {
  // If the current pipeline does not have any stores, we only need to iterate over all resources if
  // any stores are in the current barrier set. If the render pass has side effects, we know that
  // there are writes already.
  if (!m_flags.test(SwvkContextFlag::kGpRenderPassSideEffects)
      && !m_state.gp.flags.test(SwvkGraphicsPipelineFlag::kHasStorageDescriptors)
      && !m_exec_barriers.hasLayoutTransitions()
      && !m_exec_barriers.hasPendingAccess(vk::kAccessWriteMask)) {
    return false;
  }

  // Check shader resources on every draw to handle WAW hazards, and to make sure that writes are
  // handled properly.
  if (checkResourceHazards(*m_state.gp.pipeline->getLayout())) {
    return true;
  }

  // From now on, we only have read-only resources to check
  if (!m_exec_barriers.hasPendingAccess(vk::kAccessWriteMask)) {
    return false;
  }

  // Only checking index and vertex buffers when dirty works because client APIs prohibit binding
  // them for reading and writing at the same time.
  if (Indexed
      && m_flags.test(SwvkContextFlag::kGpDirtyIndexBuffer)
      && m_exec_barriers.hasTargetAccess(VK_ACCESS_2_INDEX_READ_BIT)
      && DrawHelpers::checkInputBuffer(*this, m_state.vi.indexBuffer, VK_ACCESS_INDEX_READ_BIT)) {
    return true;
  }

  if (m_flags.test(SwvkContextFlag::kGpDirtyVertexBuffers)
      && m_exec_barriers.hasTargetAccess(VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT)) {
    for (uint32t i = 0U; i < m_state.gp.state.il.bindingCount(); i++) {
      const uint32t Binding = m_state.gp.state.ilBindings[i].binding();

      if (DrawHelpers::checkInputBuffer(
            *this, m_state.vi.vertexBuffers[Binding], VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT)) {
        return true;
      }
    }
  }

  return false;
}

auto SwvkContext::checkBufferBarrier(const SwvkBufferSlice& bufferSlice,
                                     VkAccessFlags          access,
                                     SwvkAccessOp           accessOp) const -> bool {
  return checkResourceBarrier(
    [this, &bufferSlice, accessOp](SwvkAccess kind) -> bool {
      return resourceHasAccess(
        *bufferSlice.buffer(), bufferSlice.offset(), bufferSlice.length(), kind, accessOp);
    },
    access);
}

auto SwvkContext::checkBufferViewBarrier(const SwvkBufferView& bufferView,
                                         VkAccessFlags         access,
                                         SwvkAccessOp          accessOp) const -> bool {
  return checkResourceBarrier(
    [this, &bufferView, accessOp](SwvkAccess kind) -> bool {
      return resourceHasAccess(bufferView, kind, accessOp);
    },
    access);
}

auto SwvkContext::checkImageViewBarrier(const SwvkImageView& imageView,
                                        VkAccessFlags        access,
                                        SwvkAccessOp         accessOp) const -> bool {
  return checkResourceBarrier(
    [this, &imageView, accessOp](SwvkAccess kind) -> bool {
      return resourceHasAccess(imageView, kind, accessOp);
    },
    access);
}

DAKTLIB_END_NAMESPACE_SWVK
