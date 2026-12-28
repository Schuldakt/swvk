/// @file context_resources.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptors and push data of the context, in all three binding models
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_state.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_worker.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/graphics.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Sets that a pipeline can have, and the specialization data of linked pipelines behind them
constexpr usize kSetSlots = SwvkDescriptorSets::kSetCount + 1U;

/// @brief Calls a function for each run of consecutive sets
/// @param setMask One bit per set
/// @param fn Called with the first set and the number of sets
template <typename Fn> void forEachSetRange(uint32t setMask, const Fn& fn) {
  while (setMask != 0U) {
    const uint32t First     = bit::bsf(setMask);

    // Add the lowest set bit to the mask and count the number of additional zeroes we created to
    // get the final set count
    const uint32t CountMask = setMask + (setMask & (~setMask + 1U));
    fn(First, bit::bsf(CountMask) - First);

    setMask &= CountMask;
  }
}

/// @returns What a legacy descriptor has if nothing is bound
[[nodiscard]] auto getNullLegacyDescriptor(VkDescriptorType type) noexcept -> SwvkLegacyDescriptor {
  switch (type) {
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
      return SwvkLegacyDescriptor(
        VkDescriptorBufferInfo{.buffer = VK_NULL_HANDLE, .offset = 0U, .range = VK_WHOLE_SIZE});

    default:
      // Images and buffer views are all zero
      return {};
  }
}

[[nodiscard]] constexpr auto isWritableType(VkDescriptorType type) noexcept -> bool {
  return type
         == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
         || type
         == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
         || type
         == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
}

[[nodiscard]] auto mappedBytes(const SwvkResourceBufferInfo& storage) noexcept
  -> dakt::span<dakt::byte> {
  return {static_cast<dakt::byte*>(storage.mapPtr), static_cast<usize>(storage.size)};
}

/// @brief Writes a value into a push data block
template <typename T>
void writeBlock(dakt::span<dakt::byte> block, uint32t offset, const T& value) noexcept {
  const auto Destination = block.subspan(offset, sizeof(value));
  dakt::memcpy(Destination.data(), &value, sizeof(value));
}

} // namespace

struct SwvkContext::ResourceHelpers {
    /// @returns Whether the specialization data of a linked pipeline has to be written
    [[nodiscard]] static auto needsSpecData(const SwvkContext& context) noexcept -> bool {
      return context.m_flags.all(SwvkContextFlag::kGpIndependentSets,
                                 SwvkContextFlag::kGpDirtySpecDataBlock);
    }

    /// @brief Finds and tracks the image view for a binding
    /// @returns The descriptor, or null if there is no view that the shader can use
    template <bool AlwaysTrack>
    [[nodiscard]] static auto getImageDescriptor(SwvkContext&                context,
                                                 const SwvkShaderDescriptor& binding)
      -> const SwvkDescriptor* {
      const Rc<SwvkImageView>& view = context.m_resources[binding.getResourceIndex()].imageView;
      const SwvkDescriptor*    pDescriptor = nullptr;

      if (view != nullptr) {
        pDescriptor = view->getDescriptor(binding.getViewType());
      }

      if (pDescriptor == nullptr) {
        return nullptr;
      }

      if (binding.getDescriptorType() == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
        context.trackImageViewBinding<AlwaysTrack, true>(binding, *view);
        return pDescriptor;
      }

      if (!view->isMultisampled() || binding.isMultisampled()) [[likely]] {
        context.trackImageViewBinding<AlwaysTrack, false>(binding, *view);
        return pDescriptor;
      }

      // The shader cannot read multisampled images
      if (!context.m_device->config().enableImplicitResolves) {
        return nullptr;
      }

      const Rc<SwvkImageView> ResolveView =
        context.m_implicit_resolves.getResolveView(*view, context.m_tracking_id);

      pDescriptor = ResolveView->getDescriptor(binding.getViewType());

      if (pDescriptor != nullptr) [[likely]] {
        context.m_cmd->track(ResolveView->image(), SwvkAccess::kRead);
      }

      return pDescriptor;
    }

    /// @brief Finds and tracks the buffer view for a binding
    /// @returns The descriptor, or null if there is no view that the shader can use
    template <bool AlwaysTrack>
    [[nodiscard]] static auto getBufferDescriptor(SwvkContext&                context,
                                                  const SwvkShaderDescriptor& binding)
      -> const SwvkDescriptor* {
      const Rc<SwvkBufferView>& view = context.m_resources[binding.getResourceIndex()].bufferView;

      if (view == nullptr) {
        return nullptr;
      }

      const VkDescriptorType Type = binding.getDescriptorType();
      const bool             bRaw =
        Type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || Type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;

      const SwvkDescriptor* pDescriptor = view->getDescriptor(bRaw);

      if (pDescriptor != nullptr) [[likely]] {
        if (isWritableType(Type)) {
          context.trackBufferViewBinding<AlwaysTrack, true>(binding, *view);
        } else {
          context.trackBufferViewBinding<AlwaysTrack, false>(binding, *view);
        }
      }

      return pDescriptor;
    }

    /// @brief Finds and tracks the view for a binding that is not a plain uniform buffer
    /// @returns The descriptor, or null if a null descriptor has to be used
    template <bool AlwaysTrack>
    [[nodiscard]] static auto getViewDescriptor(SwvkContext&                context,
                                                const SwvkShaderDescriptor& binding)
      -> const SwvkDescriptor* {
      switch (binding.getDescriptorType()) {
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
          return getImageDescriptor<AlwaysTrack>(context, binding);

        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
          return getBufferDescriptor<AlwaysTrack>(context, binding);

        default: return nullptr;
      }
    }

    template <bool AlwaysTrack>
    [[nodiscard]] static auto getLegacyDescriptor(SwvkContext&                context,
                                                  const SwvkShaderDescriptor& binding)
      -> SwvkLegacyDescriptor {
      if (binding.isUniformBuffer()) {
        const SwvkBufferSlice& slice = context.m_uniform_buffers[binding.getResourceIndex()];

        if (slice.length() != 0U) {
          context.trackUniformBufferBinding<AlwaysTrack>(binding, slice);
          return slice.getDescriptor();
        }
      } else if (const SwvkDescriptor* pDescriptor =
                   getViewDescriptor<AlwaysTrack>(context, binding);
                 pDescriptor != nullptr) {
        return pDescriptor->legacy;
      }

      return getNullLegacyDescriptor(binding.getDescriptorType());
    }

    /// @brief Binds sets of the legacy model
    /// @param firstSet Index of the first set in the pipeline layout
    static void bindSets(SwvkContext&                      context,
                         const SwvkPipelineLayout&         layout,
                         uint32t                           firstSet,
                         dakt::span<const VkDescriptorSet> sets) {
      auto info =
        vk::makeStruct<VkBindDescriptorSetsInfo>(VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO);
      info.stageFlags         = layout.getShaderStageMask();
      info.layout             = layout.getPipelineLayout();
      info.firstSet           = firstSet;
      info.descriptorSetCount = static_cast<uint32t>(sets.size());
      info.pDescriptorSets    = sets.data();

      context.m_cmd->cmdBindDescriptorSets(SwvkCmdBuffer::kExecBuffer, info);
    }

    /// @brief Writes and binds the specialization data of a linked pipeline in the legacy model
    ///
    /// Without memory for it, the data stays dirty.
    static void updateSpecDataSet(SwvkContext& context, const SwvkPipelineLayout& layout) {
      const SwvkResourceBufferInfo SpecData = context.allocateSpecDataBuffer(layout);

      if (SpecData.mapPtr == nullptr) [[unlikely]] {
        return;
      }

      layout.writeSpecData(mappedBytes(SpecData), context.m_state.gp.state.sc.specConstants);

      const VkDescriptorSet Set = context.m_descriptor_pool->alloc(
        context.m_tracking_id, context.m_device->getSpecDataSetLayout());

      const VkDescriptorBufferInfo BufferInfo = {
       .buffer = SpecData.buffer, .offset = SpecData.offset, .range = SpecData.size};

      auto write   = vk::makeStruct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
      write.dstSet = Set;
      write.descriptorCount = 1U;
      write.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      write.pBufferInfo     = &BufferInfo;

      context.m_cmd->updateDescriptorSets(dakt::span(&write, 1U));

      // The set follows those for resources
      const uint32t BaseSet = layout.usesSamplerHeap() ? 1U : 0U;
      bindSets(context,
               layout,
               BaseSet + SwvkDescriptorSets::kGpIndependentSetCount,
               dakt::span(&Set, 1U));

      context.m_flags.clr(SwvkContextFlag::kGpDirtySpecDataBlock);
    }

    /// @brief Allocates and fills a set in the descriptor heap
    /// @returns Offset of the set in the heap, in bytes
    template <bool AlwaysTrack>
    [[nodiscard]] static auto writeHeapSet(SwvkContext&                context,
                                           const SwvkPipelineBindings& layout,
                                           SwvkPipelineLayoutType      type,
                                           uint32t                     set) -> VkDeviceSize {
      const SwvkPipelineBindingRange Range = layout.getAllDescriptorsInSet(type, set);
      const SwvkDescriptorSetLayout* pSetLayout =
        layout.getLayout(type)->getDescriptorSetLayout(set);

      // Allocate descriptor set in memory and query heap offset
      const SwvkResourceBufferInfo Storage = context.m_cmd->allocateDescriptors(pSetLayout);

      // Allocate descriptor update entry to write descriptor pointers to
      const SwvkDescriptorCopy Copy        = context.m_descriptor_worker.allocEntry(
        pSetLayout,
        mappedBytes(Storage),
        static_cast<uint32t>(Range.size()),
        static_cast<uint32t>(layout.getUniformBuffersInSet(type, set).size()));

      usize bufferCount = 0U;

      for (usize i = 0U; i < Range.size(); i++) {
        const SwvkShaderDescriptor& binding = Range[i];

        if (binding.isUniformBuffer()) {
          const SwvkBufferSlice& slice     = context.m_uniform_buffers[binding.getResourceIndex()];
          const auto             SliceInfo = slice.getSliceInfo();

          Copy.buffers[bufferCount++]      = {
           .gpuAddress     = SliceInfo.gpuAddress,
           .size           = static_cast<uint32t>(SliceInfo.size),
           .indexInSet     = static_cast<uint16t>(i),
           .descriptorType = static_cast<uint16t>(binding.getDescriptorType()),
          };

          if (SliceInfo.size != 0U) [[likely]] {
            context.trackUniformBufferBinding<AlwaysTrack>(binding, slice);
          }
        } else {
          const SwvkDescriptor* pDescriptor = getViewDescriptor<AlwaysTrack>(context, binding);

          Copy.descriptors[i] = pDescriptor != nullptr
                                  ? pDescriptor
                                  : context.m_device->getDescriptorProperties().getNullDescriptor(
                                      binding.getDescriptorType());
        }
      }

      return Storage.offset;
    }

    /// @brief Binds sets in the descriptor heap
    /// @param firstSet Index of the first set, not counting that of the samplers
    /// @param offsets Offsets of the sets in the heap
    static void bindHeapSets(SwvkContext& context,
                             const SwvkPipelineLayout& /*layout*/,
                             uint32t                   firstSet,
                             dakt::span<const uint32t> offsets) {
      // Descriptor set offsets are stored in-order at offset 0
      auto info   = vk::makeStruct<VkPushDataInfoEXT>(VK_STRUCTURE_TYPE_PUSH_DATA_INFO_EXT);
      info.offset = static_cast<uint32t>(sizeof(uint32t)) * firstSet;
      info.data   = {.address = offsets.data(), .size = offsets.size_bytes()};

      context.m_cmd->cmdPushData(SwvkCmdBuffer::kExecBuffer, info);
    }

    /// @brief Binds sets in the descriptor buffer
    /// @copydetails bindHeapSets
    static void bindHeapSets(SwvkContext&                   context,
                             const SwvkPipelineLayout&      layout,
                             uint32t                        firstSet,
                             dakt::span<const VkDeviceSize> offsets) {
      // The resource heap is always bound at index 1
      constexpr dakt::array<uint32t, kSetSlots> kBufferIndices = {1U, 1U, 1U};

      auto info = vk::makeStruct<VkSetDescriptorBufferOffsetsInfoEXT>(
        VK_STRUCTURE_TYPE_SET_DESCRIPTOR_BUFFER_OFFSETS_INFO_EXT);
      info.stageFlags     = layout.getShaderStageMask();
      info.layout         = layout.getPipelineLayout();
      // Global sampler set will always be bound to index 0 if used
      info.firstSet       = firstSet + (layout.usesSamplerHeap() ? 1U : 0U);
      info.setCount       = static_cast<uint32t>(offsets.size());
      info.pBufferIndices = kBufferIndices.data();
      info.pOffsets       = offsets.data();

      context.m_cmd->cmdSetDescriptorBufferOffsetsEXT(SwvkCmdBuffer::kExecBuffer, info);
    }

    /// @brief Makes sure that there is a descriptor range with enough space for all sets
    ///
    /// If a new descriptor range is allocated and the heap is potentially bound again, all sets
    /// have to be allocated again too.
    /// @returns @c false if that is not possible in a secondary command buffer
    template <SwvkBindingModel Model>
    [[nodiscard]] static auto ensureDescriptorRange(SwvkContext&              context,
                                                    const SwvkPipelineLayout& layout) -> bool {
      if (context.m_cmd->canAllocateDescriptors(&layout)) [[likely]] {
        return true;
      }

      context.m_descriptor_state.dirtyStages(VK_SHADER_STAGE_ALL_GRAPHICS);
      context.m_flags.set(SwvkContextFlag::kGpDirtySpecDataBlock);

      if (!context.m_cmd->createDescriptorRange()) {
        return false;
      }

      if constexpr (Model != SwvkBindingModel::kDescriptorHeap) {
        if (layout.usesSamplerHeap()) {
          context.updateSamplerSet(layout);
        }
      }

      return true;
    }
};

void SwvkContext::updateSamplerSet(const SwvkPipelineLayout& layout) {
  if (!m_features.test(SwvkContextFeature::kDescriptorBuffer)) {
    const VkDescriptorSet Set = m_device->getSamplerDescriptorSet().set;
    ResourceHelpers::bindSets(*this, layout, 0U, dakt::span(&Set, 1U));
    return;
  }

  // The sampler heap is always bound at index 0
  constexpr uint32t      kBufferIndex  = 0U;
  constexpr VkDeviceSize kBufferOffset = 0U;

  auto                   info          = vk::makeStruct<VkSetDescriptorBufferOffsetsInfoEXT>(
    VK_STRUCTURE_TYPE_SET_DESCRIPTOR_BUFFER_OFFSETS_INFO_EXT);
  info.stageFlags     = layout.getShaderStageMask();
  info.layout         = layout.getPipelineLayout();
  info.firstSet       = 0U;
  info.setCount       = 1U;
  info.pBufferIndices = &kBufferIndex;
  info.pOffsets       = &kBufferOffset;

  m_cmd->cmdSetDescriptorBufferOffsetsEXT(SwvkCmdBuffer::kExecBuffer, info);
}

template <bool AlwaysTrack>
auto SwvkContext::updateResourceBindings(const SwvkPipelineBindings& layout) -> bool {
  if (m_features.test(SwvkContextFeature::kDescriptorHeap)) {
    if (!updateDescriptorHeapBindings<SwvkBindingModel::kDescriptorHeap, AlwaysTrack>(layout)) {
      return false;
    }
  } else if (m_features.test(SwvkContextFeature::kDescriptorBuffer)) {
    if (!updateDescriptorHeapBindings<SwvkBindingModel::kDescriptorBuffer, AlwaysTrack>(layout)) {
      return false;
    }
  } else {
    updateDescriptorSetsBindings<AlwaysTrack>(layout);

    // Only if there was no memory for the specialization data
    if (ResourceHelpers::needsSpecData(*this)) [[unlikely]] {
      return false;
    }
  }

  updatePushDataBindings<AlwaysTrack>(layout);
  return true;
}

template <bool AlwaysTrack>
void SwvkContext::updateDescriptorSetsBindings(const SwvkPipelineBindings& layout) {
  const SwvkPipelineLayoutType LayoutType     = getActivePipelineLayoutType();
  const SwvkPipelineLayout&    pipelineLayout = *layout.getLayout(LayoutType);
  const bool bTemplates = m_features.test(SwvkContextFeature::kDescriptorTemplates);

  // Ensure that the arrays we write descriptor info to are big enough
  if (layout.getDescriptorCount() > m_legacy_descriptors.infos.size()) [[unlikely]] {
    resizeDescriptorArrays(layout.getDescriptorCount());
  }

  // Find out which sets we actually need to update based on the pipeline layout. This may be an
  // empty mask if only unrelated resources were changed, but we have no way of knowing that
  // up-front.
  const uint32t DirtySetMask = layout.getDirtySetMask(LayoutType, m_descriptor_state);

  if (DirtySetMask != 0U) [[likely]] {
    dakt::array<VkDescriptorSet, SwvkDescriptorSets::kSetCount> sets = {};
    m_descriptor_pool->alloc(m_tracking_id, &pipelineLayout, DirtySetMask, sets);

    usize descriptorCount = 0U;

    for (const uint32t SetIndex : bit::BitMask(DirtySetMask)) {
      for (const SwvkShaderDescriptor& binding :
           layout.getAllDescriptorsInSet(LayoutType, SetIndex)) {
        if (!bTemplates) {
          VkWriteDescriptorSet& write = m_legacy_descriptors.writes[descriptorCount];
          write.dstSet                = sets[SetIndex];
          write.dstBinding            = binding.getBinding();
          write.dstArrayElement       = binding.getArrayIndex();
          write.descriptorType        = binding.getDescriptorType();
        }

        m_legacy_descriptors.infos[descriptorCount++] =
          ResourceHelpers::getLegacyDescriptor<AlwaysTrack>(*this, binding);
      }

      if (bTemplates) {
        m_cmd->updateDescriptorSetWithTemplate(
          sets[SetIndex],
          pipelineLayout.getDescriptorSetLayout(SetIndex)->getSetUpdateTemplate(),
          m_legacy_descriptors.infos.data());
        descriptorCount = 0U;
      }
    }

    // Update all descriptors in one go to avoid API call overhead
    if (!bTemplates) {
      m_cmd->updateDescriptorSets(dakt::span(m_legacy_descriptors.writes).first(descriptorCount));
    }

    // Similarly, bind consecutive descriptor set ranges at once. Global sampler set will always be
    // bound to index 0.
    const uint32t BaseSet = pipelineLayout.usesSamplerHeap() ? 1U : 0U;

    forEachSetRange(
      DirtySetMask, [this, &pipelineLayout, &sets, BaseSet](uint32t first, uint32t count) -> void {
        ResourceHelpers::bindSets(
          *this, pipelineLayout, BaseSet + first, dakt::span(sets).subspan(first, count));
      });
  }

  if (ResourceHelpers::needsSpecData(*this)) [[unlikely]] {
    ResourceHelpers::updateSpecDataSet(*this, pipelineLayout);
  }
}

template <SwvkBindingModel Model, bool AlwaysTrack>
auto SwvkContext::updateDescriptorHeapBindings(const SwvkPipelineBindings& layout) -> bool {
  constexpr bool kIsHeap                      = Model == SwvkBindingModel::kDescriptorHeap;
  using HeapOffset                            = dakt::conditional_t<kIsHeap, uint32t, VkDeviceSize>;

  const SwvkPipelineLayoutType LayoutType     = getActivePipelineLayoutType();
  const SwvkPipelineLayout&    pipelineLayout = *layout.getLayout(LayoutType);

  // Check if there's anything to do; the mask can be empty in case only unrelated bindings have
  // been updated.
  if (layout.getDirtySetMask(LayoutType, m_descriptor_state)
      == 0U
      && !ResourceHelpers::needsSpecData(*this)) [[unlikely]] {
    return true;
  }

  // Make sure we have enough space for the set. If this fails, the caller has to make sure that no
  // secondary command buffer is active.
  if (!ResourceHelpers::ensureDescriptorRange<Model>(*this, pipelineLayout)) {
    return false;
  }

  if constexpr (kIsHeap) {
    // Make sure the heaps are actually valid and usable
    if (!m_cmd->ensureDescriptorHeapBinding()) [[unlikely]] {
      return false;
    }
  }

  // Only look at what is dirty here, since a new range adds to it. Upstream decides about the
  // specialization data before that, and draws once with an offset into the old heap.
  uint32t dirtySetMask = layout.getDirtySetMask(LayoutType, m_descriptor_state);
  dakt::array<HeapOffset, kSetSlots> heapOffsets = {};

  for (const uint32t SetIndex : bit::BitMask(dirtySetMask)) {
    const VkDeviceSize Offset =
      ResourceHelpers::writeHeapSet<AlwaysTrack>(*this, layout, LayoutType, SetIndex);
    heapOffsets[SetIndex] =
      static_cast<HeapOffset>(Offset >> pipelineLayout.getDescriptorOffsetShift());
  }

  if (ResourceHelpers::needsSpecData(*this)) [[unlikely]] {
    // Write current specialization constants directly into the descriptor heap
    const SwvkResourceBufferInfo Storage = m_cmd->allocateSpecData(&pipelineLayout);
    pipelineLayout.writeSpecData(mappedBytes(Storage), m_state.gp.state.sc.specConstants);

    // Make sure that the descriptor offset gets updated properly. This uses the raw byte offset on
    // the heap path, so don't apply the offset shift here.
    constexpr uint32t kSpecDataSet  = SwvkDescriptorSets::kGpIndependentSetCount;
    heapOffsets[kSpecDataSet]       = static_cast<HeapOffset>(Storage.offset);
    dirtySetMask                   |= 1U << kSpecDataSet;

    m_flags.clr(SwvkContextFlag::kGpDirtySpecDataBlock);
  }

  // Bind consecutive descriptor ranges at once
  forEachSetRange(dirtySetMask,
                  [this, &pipelineLayout, &heapOffsets](uint32t first, uint32t count) -> void {
                    ResourceHelpers::bindHeapSets(
                      *this,
                      pipelineLayout,
                      first,
                      dakt::span<const HeapOffset>(heapOffsets).subspan(first, count));
                  });

  return true;
}

template <bool AlwaysTrack>
void SwvkContext::updatePushDataBindings(const SwvkPipelineBindings& layout) {
  const SwvkPipelineLayoutType LayoutType = getActivePipelineLayoutType();
  const VkShaderStageFlags     Stages     = layout.getNonemptyStageMask();

  if (m_descriptor_state.hasDirtyVas(Stages)) {
    for (const SwvkShaderDescriptor& binding : layout.getVaBindings(LayoutType)) {
      VkDeviceAddress address = 0U;

      if (binding.isUniformBuffer()) {
        const SwvkBufferSlice& slice = m_uniform_buffers[binding.getResourceIndex()];

        if (slice.length() != 0U) {
          address = slice.getSliceInfo().gpuAddress;
          trackUniformBufferBinding<AlwaysTrack>(binding, slice);
        }
      } else if (const auto& view = m_resources[binding.getResourceIndex()].bufferView;
                 view != nullptr) {
        address = view->getSliceInfo().gpuAddress;
        trackBufferViewBinding<AlwaysTrack, true>(binding, *view);
      }

      writeBlock(m_state.pc.resourceData, binding.getBlockOffset(), address);
      m_flags.set(SwvkContextFlag::kDirtyPushData);
    }
  }

  if (m_descriptor_state.hasDirtySamplers(Stages)) {
    for (const SwvkShaderDescriptor& binding : layout.getSamplers(LayoutType)) {
      const Rc<SwvkSampler>& sampler = m_samplers[binding.getResourceIndex()];
      uint16t                index   = 0U;

      if (sampler != nullptr) [[likely]] {
        index = sampler->getDescriptor().samplerIndex;
        m_cmd->track(sampler);
      }

      writeBlock(m_state.pc.resourceData, binding.getBlockOffset(), index);
      m_flags.set(SwvkContextFlag::kDirtyPushData);
    }
  }
}

auto SwvkContext::updateGraphicsShaderResources() -> bool {
  const SwvkPipelineBindings& layout = *m_state.gp.pipeline->getLayout();

  // Enable full resource tracking inside unsynchronized render passes. This does come at a hefty
  // CPU performance cost, so at least optimize the code in such a way that we skip all the checks
  // for GFX stores. In regularly synchronized passes, only track resources with GFX stores.
  const bool bStatus                 = m_flags.test(SwvkContextFlag::kGpRenderPassUnsynchronized)
                                         ? updateResourceBindings<true>(layout)
                                         : updateResourceBindings<false>(layout);

  if (!bStatus) {
    return false;
  }

  m_descriptor_state.clearStages(VK_SHADER_STAGE_ALL_GRAPHICS);
  return true;
}

void SwvkContext::updatePushData() {
  m_flags.clr(SwvkContextFlag::kDirtyPushData);

  // Optimized pipelines may have push constants trimmed, so look up the exact layout used for the
  // currently bound pipeline.
  const SwvkPipelineLayout& layout =
    *m_state.gp.pipeline->getLayout()->getLayout(getActivePipelineLayoutType());
  const SwvkPushDataBlock PushData = layout.getPushData();

  if (PushData.isEmpty()) [[unlikely]] {
    return;
  }

  // If all push data comes from resource updates, it is already in the correct layout, otherwise
  // gather data into a temporary array.
  dakt::array<dakt::byte, kMaxTotalPushDataSize> localData = {};
  dakt::span<const dakt::byte>                   data      = m_state.pc.resourceData;

  if (layout.needsPushDataGather()) {
    layout.gatherPushData(localData, m_state.pc.constantData, m_state.pc.resourceData);
    data = localData;
  }

  data = data.subspan(PushData.getOffset(), PushData.getSize());

  if (m_features.test(SwvkContextFeature::kDescriptorHeap)) {
    auto info   = vk::makeStruct<VkPushDataInfoEXT>(VK_STRUCTURE_TYPE_PUSH_DATA_INFO_EXT);
    info.offset = PushData.getOffset();
    info.data   = {.address = data.data(), .size = data.size()};

    m_cmd->cmdPushData(SwvkCmdBuffer::kExecBuffer, info);
  } else {
    auto info       = vk::makeStruct<VkPushConstantsInfo>(VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO);
    info.layout     = layout.getPipelineLayout();
    info.stageFlags = PushData.getStageMask();
    info.offset     = PushData.getOffset();
    info.size       = PushData.getSize();
    info.pValues    = data.data();

    m_cmd->cmdPushConstants(SwvkCmdBuffer::kExecBuffer, info);
  }
}

auto SwvkContext::allocateSpecDataBuffer(const SwvkPipelineLayout& layout)
  -> SwvkResourceBufferInfo {
  if (m_spec_buffer == nullptr) [[unlikely]] {
    SwvkBufferCreateInfo info;
    info.size      = layout.getSpecDataMemorySize();
    info.usage     = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    info.stages    = m_device->getShaderPipelineStages();
    info.access    = VK_ACCESS_UNIFORM_READ_BIT;
    info.debugName = "Spec data buffer";

    m_spec_buffer  = m_device->createBuffer(info,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                              | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                              | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  } else {
    Rc<SwvkResourceAllocation> storage = m_spec_buffer->allocateStorage();

    if (storage != nullptr) [[likely]] {
      m_cmd->track(m_spec_buffer->assignStorage(dakt::move(storage)));
    } else if (m_spec_buffer->isInUse(SwvkAccess::kRead)) {
      // Earlier draws still need the data. The caller has to wait for them, after which the current
      // storage can be used again. Upstream passes on the null allocation and crashes.
      return {};
    }
  }

  m_cmd->track(m_spec_buffer, SwvkAccess::kWrite);
  return m_spec_buffer->getSliceInfo();
}

void SwvkContext::resizeDescriptorArrays(uint32t bindingCount) {
  m_legacy_descriptors.infos.resize(bindingCount);
  m_legacy_descriptors.writes.resize(bindingCount);

  for (usize i = 0U; i < bindingCount; i++) {
    const void* pInfo = m_legacy_descriptors.infos[i].data();

    auto write = vk::makeStruct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.descriptorCount          = 1U;
    write.descriptorType           = VK_DESCRIPTOR_TYPE_MAX_ENUM;
    write.pImageInfo               = static_cast<const VkDescriptorImageInfo*>(pInfo);
    write.pBufferInfo              = static_cast<const VkDescriptorBufferInfo*>(pInfo);
    write.pTexelBufferView         = static_cast<const VkBufferView*>(pInfo);

    m_legacy_descriptors.writes[i] = write;
  }
}

template <bool AlwaysTrack>
void SwvkContext::trackUniformBufferBinding(const SwvkShaderDescriptor& binding,
                                            const SwvkBufferSlice&      slice) {
  if (AlwaysTrack || slice.buffer()->hasGfxStores()) {
    accessBuffer(SwvkCmdBuffer::kExecBuffer,
                 slice,
                 util::pipelineStages(binding.getStageMask()),
                 binding.getAccess(),
                 SwvkAccessOp());
  }

  m_cmd->track(slice.buffer(), SwvkAccess::kRead);
}

template <bool AlwaysTrack, bool IsWritable>
void SwvkContext::trackBufferViewBinding(const SwvkShaderDescriptor& binding,
                                         SwvkBufferView&             view) {
  if (AlwaysTrack || view.buffer()->hasGfxStores()) {
    accessBuffer(SwvkCmdBuffer::kExecBuffer,
                 view,
                 util::pipelineStages(binding.getStageMask()),
                 binding.getAccess(),
                 IsWritable ? binding.getAccessOp() : SwvkAccessOp());
  }

  const bool bWritten = IsWritable && (binding.getAccess() & vk::kAccessWriteMask) != 0U;
  m_cmd->track(view.buffer(), bWritten ? SwvkAccess::kWrite : SwvkAccess::kRead);
}

template <bool AlwaysTrack, bool IsWritable>
void SwvkContext::trackImageViewBinding(const SwvkShaderDescriptor& binding, SwvkImageView& view) {
  if (AlwaysTrack || view.hasGfxStores()) {
    accessImage(SwvkCmdBuffer::kExecBuffer,
                view,
                util::pipelineStages(binding.getStageMask()),
                binding.getAccess(),
                IsWritable ? binding.getAccessOp() : SwvkAccessOp());
  }

  const bool bWritten = IsWritable && (binding.getAccess() & vk::kAccessWriteMask) != 0U;
  m_cmd->track(view.image(), bWritten ? SwvkAccess::kWrite : SwvkAccess::kRead);
}

DAKTLIB_END_NAMESPACE_SWVK
