/// @file pipelayout.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor set layouts, push data blocks and pipeline layouts
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <span>
#include <string>
#include <type_traits>

#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_info.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/math.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Push data is laid out and copied in units of this size
constexpr uint32t kDwordSize         = sizeof(uint32t);
/// Number of bindings or descriptors handled without a heap allocation
constexpr usize kEmbeddedDescriptors = 32U;
/// Size of the specialization constants
constexpr usize kSpecDataSize        = kMaxNumSpecConstants * sizeof(uint32t);
/// Returned by functions that map a set or an offset if there is no mapping
constexpr uint32t kNoMapping         = ~0U;

/// Types of buffers whose address can be passed as push data
constexpr VkSpirvResourceTypeFlagsEXT kAddressResourceMask =
  VK_SPIRV_RESOURCE_TYPE_UNIFORM_BUFFER_BIT_EXT
  | VK_SPIRV_RESOURCE_TYPE_READ_ONLY_STORAGE_BUFFER_BIT_EXT
  | VK_SPIRV_RESOURCE_TYPE_READ_WRITE_STORAGE_BUFFER_BIT_EXT;

/// @returns The largest power of two that divides @p size, or 0 if @p size is 0
constexpr auto sizeAlignment(uint32t size) noexcept -> uint32t {
  return size & (~size + 1U);
}

/// @brief Creates a mapping for one binding, without its source data
auto makeMapping(uint32t set, uint32t binding, VkSpirvResourceTypeFlagsEXT resourceMask) noexcept
  -> VkDescriptorSetAndBindingMappingEXT {
  auto result = vk::makeStruct<VkDescriptorSetAndBindingMappingEXT>(
    VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT);
  result.descriptorSet = set;
  result.firstBinding  = binding;
  result.bindingCount  = 1U;
  result.resourceMask  = resourceMask;
  return result;
}

/// @brief Sets where a mapping gets its descriptor from
/// @param mapping The mapping
/// @param source Kind of source
/// @param data The member of the source data union that belongs to @p source
template <typename T>
void setMappingSource(VkDescriptorSetAndBindingMappingEXT& mapping,
                      VkDescriptorMappingSourceEXT         source,
                      const T&                             data) noexcept {
  static_assert(dakt::is_trivially_copyable_v<T> && sizeof(T) <= sizeof(mapping.sourceData));

  mapping.source = source;
  dakt::memcpy(&mapping.sourceData, &data, sizeof(data));
}

/// @returns The set and binding index that the shader declares for a binding
auto shaderBinding(const SwvkShaderDescriptor& binding) noexcept -> SwvkShaderBinding {
  return {binding.getStageMask(), binding.getSet(), binding.getBinding()};
}

} // namespace

auto SwvkDescriptorSetLayoutKey::add(SwvkDescriptorSetLayoutBinding binding) -> uint32t {
  const uint32t Index = getBindingCount();

  m_bindings.push_back(binding);
  return Index;
}

auto SwvkDescriptorSetLayoutKey::eq(const SwvkDescriptorSetLayoutKey& other) const noexcept
  -> bool {
  bool equal = m_bindings.size() == other.m_bindings.size();

  for (usize i = 0U; i < m_bindings.size() && equal; i++) {
    equal = m_bindings[i].eq(other.m_bindings[i]);
  }

  return equal;
}

auto SwvkDescriptorSetLayoutKey::hash() const noexcept -> usize {
  SwvkHashState state;

  for (const SwvkDescriptorSetLayoutBinding& binding : m_bindings) {
    state.add(binding.hash());
  }

  return state.value();
}

SwvkDescriptorSetLayout::SwvkDescriptorSetLayout(SwvkDevice*                       device,
                                                 const SwvkDescriptorSetLayoutKey& key)
    : m_device(device)
    , m_binding_count(key.getBindingCount()) {
  if (m_device->canUseDescriptorHeap()) {
    initDescriptorHeapLayout(key);
  } else {
    initSetLayout(key);

    if (m_device->canUseDescriptorBuffer()) {
      initDescriptorBufferUpdate(key);
    }
  }
}

SwvkDescriptorSetLayout::~SwvkDescriptorSetLayout() {
  if (!m_device->canUseDescriptorHeap()) {
    const auto& vkd = m_device->vkd();

    vkd->vkDestroyDescriptorSetLayout(vkd->device(), m_legacy.layout, nullptr);
    vkd->vkDestroyDescriptorUpdateTemplate(vkd->device(), m_legacy.updateTemplate, nullptr);
  }
}

void SwvkDescriptorSetLayout::initSetLayout(const SwvkDescriptorSetLayoutKey& key) {
  const auto&                                                        vkd = m_device->vkd();

  usize                                                              descriptorCount = 0U;

  SmallVector<VkDescriptorSetLayoutBinding, kEmbeddedDescriptors>    bindingInfos;
  SmallVector<VkDescriptorUpdateTemplateEntry, kEmbeddedDescriptors> templateInfos;

  bindingInfos.reserve(key.getBindingCount());
  templateInfos.reserve(key.getBindingCount());

  for (uint32t i = 0U; i < key.getBindingCount(); i++) {
    const SwvkDescriptorSetLayoutBinding Entry = key.getBinding(i);

    if (Entry.getDescriptorCount() == 0U) {
      continue;
    }

    bindingInfos.push_back({
     .binding            = i,
     .descriptorType     = Entry.getDescriptorType(),
     .descriptorCount    = Entry.getDescriptorCount(),
     .stageFlags         = Entry.getStageMask(),
     .pImmutableSamplers = nullptr,
    });

    templateInfos.push_back({
     .dstBinding      = i,
     .dstArrayElement = 0U,
     .descriptorCount = Entry.getDescriptorCount(),
     .descriptorType  = Entry.getDescriptorType(),
     .offset          = sizeof(SwvkLegacyDescriptor) * descriptorCount,
     .stride          = sizeof(SwvkLegacyDescriptor),
    });

    descriptorCount += Entry.getDescriptorCount();
  }

  auto layoutInfo = vk::makeStruct<VkDescriptorSetLayoutCreateInfo>(
    VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
  layoutInfo.bindingCount = static_cast<uint32t>(bindingInfos.size());
  layoutInfo.pBindings    = bindingInfos.data();

  if (m_device->canUseDescriptorBuffer()) {
    layoutInfo.flags |= VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
  }

  if (vkd->vkCreateDescriptorSetLayout(vkd->device(), &layoutInfo, nullptr, &m_legacy.layout)
      != VK_SUCCESS) {
    throw SwvkError("SwvkDescriptorSetLayout: Failed to create descriptor set layout");
  }

  if (layoutInfo.bindingCount != 0U && !m_device->canUseDescriptorBuffer()) {
    auto templateInfo = vk::makeStruct<VkDescriptorUpdateTemplateCreateInfo>(
      VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO);
    templateInfo.descriptorUpdateEntryCount = static_cast<uint32t>(templateInfos.size());
    templateInfo.pDescriptorUpdateEntries   = templateInfos.data();
    templateInfo.templateType               = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    templateInfo.descriptorSetLayout        = m_legacy.layout;

    if (vkd->vkCreateDescriptorUpdateTemplate(
          vkd->device(), &templateInfo, nullptr, &m_legacy.updateTemplate)
        != VK_SUCCESS) {
      // The destructor does not run if the constructor throws
      vkd->vkDestroyDescriptorSetLayout(vkd->device(), m_legacy.layout, nullptr);
      throw SwvkError("SwvkDescriptorSetLayout: Failed to create descriptor update template");
    }
  }
}

void SwvkDescriptorSetLayout::initDescriptorBufferUpdate(const SwvkDescriptorSetLayoutKey& key) {
  const auto&                     vkd        = m_device->vkd();
  const SwvkDescriptorProperties& properties = m_device->getDescriptorProperties();

  vkd->vkGetDescriptorSetLayoutSizeEXT(vkd->device(), m_legacy.layout, &m_heap.memorySize);
  m_heap.memorySize = align(m_heap.memorySize, properties.getDescriptorSetAlignment());

  SmallVector<SwvkDescriptorUpdateInfo, kEmbeddedDescriptors> descriptors;

  for (uint32t i = 0U; i < key.getBindingCount(); i++) {
    const SwvkDescriptorSetLayoutBinding Binding = key.getBinding(i);

    VkDeviceSize                         offset  = 0U;
    vkd->vkGetDescriptorSetLayoutBindingOffsetEXT(vkd->device(), m_legacy.layout, i, &offset);

    const SwvkDescriptorUpdateInfo Info = {
     .descriptorType = Binding.getDescriptorType(),
     .offset         = static_cast<uint32t>(offset),
    };
    m_heap.bindingLayouts.push_back(Info);

    const uint32t Size = properties.getDescriptorTypeInfo(Info.descriptorType).size;

    for (uint32t j = 0U; j < Binding.getDescriptorCount(); j++) {
      descriptors.push_back(
        {.descriptorType = Info.descriptorType, .offset = Info.offset + (j * Size)});
    }
  }

  m_heap.update = SwvkDescriptorUpdateList(m_device,
                                           static_cast<uint32t>(m_heap.memorySize),
                                           dakt::span(descriptors.data(), descriptors.size()));
}

void SwvkDescriptorSetLayout::initDescriptorHeapLayout(const SwvkDescriptorSetLayoutKey& key) {
  const SwvkDescriptorProperties& properties = m_device->getDescriptorProperties();

  // As a small optimization, order descriptors by size alignment from large to small. This way,
  // we're guaranteed tight packing and will only ever have one area of padding at the end of the
  // set.
  uint32t typeAlignmentMask                  = 0U;

  for (uint32t i = 0U; i < key.getBindingCount(); i++) {
    typeAlignmentMask |=
      sizeAlignment(properties.getDescriptorTypeInfo(key.getBinding(i).getDescriptorType()).size);
  }

  // Compute the actual binding layout by iterating over the bindings until we've processed all
  // unique descriptor size alignments
  m_heap.bindingLayouts.resize(key.getBindingCount());

  uint32t offset = 0U;

  while (typeAlignmentMask != 0U) {
    const uint32t Msb = dakt::bit_floor(typeAlignmentMask);

    for (uint32t i = 0U; i < key.getBindingCount(); i++) {
      const SwvkDescriptorSetLayoutBinding Binding = key.getBinding(i);
      const SwvkDescriptorTypeInfo         Type =
        properties.getDescriptorTypeInfo(Binding.getDescriptorType());

      if (sizeAlignment(Type.size) != Msb) {
        continue;
      }

      offset                    = align(offset, uint32t{Type.alignment});

      m_heap.bindingLayouts[i]  = {.descriptorType = Binding.getDescriptorType(), .offset = offset};

      offset                   += Type.size * Binding.getDescriptorCount();
    }

    typeAlignmentMask -= Msb;
  }

  m_heap.memorySize = align(VkDeviceSize{offset}, properties.getDescriptorSetAlignment());

  // Iterate over everything again to create the descriptor update list
  SmallVector<SwvkDescriptorUpdateInfo, kEmbeddedDescriptors> descriptors;

  for (uint32t i = 0U; i < key.getBindingCount(); i++) {
    const SwvkDescriptorUpdateInfo Info = m_heap.bindingLayouts[i];
    const uint32t                  Size =
      properties.getDescriptorTypeInfo(key.getBinding(i).getDescriptorType()).size;

    for (uint32t j = 0U; j < key.getBinding(i).getDescriptorCount(); j++) {
      descriptors.push_back(
        {.descriptorType = Info.descriptorType, .offset = Info.offset + (j * Size)});
    }
  }

  m_heap.update = SwvkDescriptorUpdateList(m_device,
                                           static_cast<uint32t>(m_heap.memorySize),
                                           dakt::span(descriptors.data(), descriptors.size()));
}

SwvkPipelineLayout::SwvkPipelineLayout(SwvkDevice*                      device,
                                       const SwvkPipelineLayoutKey&     key,
                                       const SwvkPipelineLayoutGlobals& globals)
    : m_device(device)
    , m_flags(key.getFlags()) {
  initMetadata(key, globals);
  initPushDataCopy();

  if (m_device->canUseDescriptorHeap()) {
    initMappings(key, globals);
  } else {
    // Last, so that nothing can throw while there is a layout to destroy
    initPipelineLayout(key, globals);
  }
}

SwvkPipelineLayout::~SwvkPipelineLayout() {
  if (!m_device->canUseDescriptorHeap()) {
    const auto& vkd = m_device->vkd();
    vkd->vkDestroyPipelineLayout(vkd->device(), m_layout, nullptr);
  }
}

void SwvkPipelineLayout::writeSpecData(dakt::span<dakt::byte>                          dst,
                                       dakt::span<const uint32t, kMaxNumSpecConstants> data) const {
  const auto Offset = static_cast<usize>(m_heap.specData.offset);
  const auto Size   = static_cast<usize>(m_heap.specData.size);

  if (Offset != 0U) [[unlikely]] {
    dakt::ranges::fill(dst.first(Offset), dakt::byte{0U});
  }

  dakt::ranges::copy(dakt::as_bytes(data), dst.subspan(Offset, kSpecDataSize).begin());

  if (const usize End = Offset + kSpecDataSize; End < Size) {
    dakt::ranges::fill(dst.subspan(End, Size - End), dakt::byte{0U});
  }
}

void SwvkPipelineLayout::gatherPushData(
  dakt::span<dakt::byte, kMaxTotalPushDataSize>       dst,
  dakt::span<const dakt::byte, kMaxTotalPushDataSize> srcData,
  dakt::span<const dakt::byte, kMaxTotalPushDataSize> srcResources) const {
  // Optimize for small copies (typically ≤32 bytes), and use the fact that all blocks are at
  // least dword-aligned. Copies of a constant size compile to a plain load and store.
  constexpr usize kVectorSize = 4U * usize{kDwordSize};
  constexpr usize kPairSize   = 2U * usize{kDwordSize};

  for (const PushDataCopy& copy : m_push_data.copies) {
    const usize                  Size = usize{copy.dwordCount} * kDwordSize;

    const dakt::span<dakt::byte> Dst  = dst.subspan(usize{copy.dstDwordOffset} * kDwordSize, Size);
    const dakt::span<const dakt::byte> Src =
      (copy.isResource ? srcResources : srcData)
        .subspan(usize{copy.srcDwordOffset} * kDwordSize, Size);

    usize offset = 0U;

    while (offset + kVectorSize <= Size) {
      dakt::memcpy(&Dst[offset], &Src[offset], kVectorSize);
      offset += kVectorSize;
    }

    if ((Size & kPairSize) != 0U) {
      dakt::memcpy(&Dst[offset], &Src[offset], kPairSize);
      offset += kPairSize;
    }

    if ((Size & kDwordSize) != 0U) {
      dakt::memcpy(&Dst[offset], &Src[offset], kDwordSize);
    }
  }
}

auto SwvkPipelineLayout::computeSpecDataSetLayout(VkDescriptorSetLayout setLayout) const
  -> SpecDataLayout {
  const VkDeviceSize SetAlignment = m_device->getDescriptorProperties().getDescriptorSetAlignment();

  if (m_device->canUseDescriptorHeap()) {
    return {.size = align(VkDeviceSize{kSpecDataSize}, SetAlignment), .offset = 0U};
  }

  if (m_device->canUseDescriptorBuffer()) {
    const auto&  vkd    = m_device->vkd();

    VkDeviceSize size   = 0U;
    VkDeviceSize offset = 0U;

    vkd->vkGetDescriptorSetLayoutSizeEXT(vkd->device(), setLayout, &size);
    vkd->vkGetDescriptorSetLayoutBindingOffsetEXT(vkd->device(), setLayout, 0U, &offset);

    return {.size = align(size, SetAlignment), .offset = offset};
  }

  // On the legacy path, we use a plain uniform buffer.
  const VkDeviceSize BufferAlignment = dakt::max<VkDeviceSize>(
    kCacheLineSize, m_device->properties().core.properties.limits.minUniformBufferOffsetAlignment);
  return {.size = align(VkDeviceSize{kSpecDataSize}, BufferAlignment), .offset = 0U};
}

void SwvkPipelineLayout::initMetadata(const SwvkPipelineLayoutKey&     key,
                                      const SwvkPipelineLayoutGlobals& globals) {
  // Determine bind point based on shader stages
  m_stage_mask = key.getStageMask();
  m_bind_point = m_stage_mask == VK_SHADER_STAGE_COMPUTE_BIT ? VK_PIPELINE_BIND_POINT_COMPUTE
                                                             : VK_PIPELINE_BIND_POINT_GRAPHICS;

  // Get set layouts from pipeline layout key and compute memory size
  for (uint32t i = 0U; i < key.getDescriptorSetCount(); i++) {
    const SwvkDescriptorSetLayout* pSetLayout = key.getDescriptorSetLayout(i);
    m_set_layouts[i]                          = pSetLayout;

    if (pSetLayout != nullptr) {
      m_heap.setMemorySize += pSetLayout->getMemorySize();
    }
  }

  if (key.getType() == SwvkPipelineLayoutType::kIndependent) {
    m_heap.specData       = computeSpecDataSetLayout(globals.specDataSetLayout);
    m_heap.setMemorySize += m_heap.specData.size;
  }

  // Compute merged push data block from all used blocks
  m_push_data.blockMask = key.getPushDataMask();

  for (const uint32t Index : bit::BitMask(m_push_data.blockMask)) {
    m_push_data.blocks[Index] = key.getPushDataBlock(Index);
    m_push_data.mergedBlock.merge(m_push_data.blocks[Index]);
  }

  // If we can use heaps, and if we're not on AMD or similarly working hardware, scale heap offsets
  // by the minimum set alignment to make the driver aware.
  if (m_device->canUseDescriptorHeap() && !m_device->perfHints().preferDescriptorByteOffsets) {
    m_heap.offsetShift =
      bit::tzCnt(m_device->getDescriptorProperties().getDescriptorSetAlignment());
  }
}

void SwvkPipelineLayout::initPipelineLayout(const SwvkPipelineLayoutKey&     key,
                                            const SwvkPipelineLayoutGlobals& globals) {
  const auto& vkd          = m_device->vkd();
  const bool  bIndependent = key.getType() == SwvkPipelineLayoutType::kIndependent;

  // Gather descriptor set layout objects, some of these may be null.
  SmallVector<VkDescriptorSetLayout, SwvkPipelineLayoutKey::kMaxSets + 2U> setLayouts;

  if (usesSamplerHeap()) {
    setLayouts.push_back(globals.samplerSetLayout);
  }

  for (const SwvkDescriptorSetLayout* pSetLayout :
       dakt::span(m_set_layouts).first(key.getDescriptorSetCount())) {
    setLayouts.push_back(pSetLayout != nullptr ? pSetLayout->getSetLayout() : VK_NULL_HANDLE);
  }

  if (bIndependent) {
    setLayouts.push_back(globals.specDataSetLayout);
  }

  // Set up push constant range, if any
  const VkPushConstantRange PushConstantRange = {
   .stageFlags = m_push_data.mergedBlock.getStageMask(),
   .offset     = 0U,
   .size       = m_push_data.mergedBlock.getSize(),
  };

  auto layoutInfo =
    vk::makeStruct<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);

  if (bIndependent) {
    layoutInfo.flags = VK_PIPELINE_LAYOUT_CREATE_INDEPENDENT_SETS_BIT_EXT;
  }

  layoutInfo.setLayoutCount = static_cast<uint32t>(setLayouts.size());

  if (!setLayouts.empty()) {
    layoutInfo.pSetLayouts = setLayouts.data();
  }

  if (PushConstantRange.size != 0U) {
    layoutInfo.pushConstantRangeCount = 1U;
    layoutInfo.pPushConstantRanges    = &PushConstantRange;
  }

  if (vkd->vkCreatePipelineLayout(vkd->device(), &layoutInfo, nullptr, &m_layout) != VK_SUCCESS) {
    throw SwvkError("SwvkPipelineLayout: Failed to create pipeline layout");
  }
}

void SwvkPipelineLayout::initMappings(const SwvkPipelineLayoutKey&     key,
                                      const SwvkPipelineLayoutGlobals& globals) {
  const SwvkDescriptorProperties& properties = m_device->getDescriptorProperties();

  uint32t                         setIndex   = 0U;

  // Set up sampler heap mapping at binding (0,0) if used by the layout
  if (usesSamplerHeap()) {
    VkDescriptorMappingSourceConstantOffsetEXT samplers = {};
    samplers.heapOffset      = static_cast<uint32t>(globals.samplerHeapReservedSize);
    samplers.heapArrayStride = properties.getDescriptorTypeInfo(VK_DESCRIPTOR_TYPE_SAMPLER).size;

    setMappingSource(
      m_mappings.emplace_back(makeMapping(setIndex, 0U, VK_SPIRV_RESOURCE_TYPE_SAMPLER_BIT_EXT)),
      VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT,
      samplers);

    setIndex += 1U;
  }

  // We generally put set offsets first, unless it's a built-in pipeline with a hardcoded push data
  // layout.
  uint32t pushBase = 0U;

  if (key.getType() == SwvkPipelineLayoutType::kBuiltIn) {
    pushBase = m_push_data.mergedBlock.getSize();
  }

  for (const SwvkDescriptorSetLayout* pSetLayout : m_set_layouts) {
    const uint32t BindingCount = pSetLayout != nullptr ? pSetLayout->getBindingCount() : 0U;

    for (uint32t i = 0U; i < BindingCount; i++) {
      const SwvkDescriptorUpdateInfo        Info      = pSetLayout->getBindingInfo(i);

      VkDescriptorMappingSourcePushIndexEXT pushIndex = {};
      pushIndex.heapOffset                            = Info.offset;
      pushIndex.pushOffset                            = pushBase;
      pushIndex.heapIndexStride                       = 1U << m_heap.offsetShift;
      pushIndex.heapArrayStride = properties.getDescriptorTypeInfo(Info.descriptorType).size;

      setMappingSource(
        m_mappings.emplace_back(makeMapping(setIndex, i, VK_SPIRV_RESOURCE_TYPE_ALL_EXT)),
        VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT,
        pushIndex);
    }

    setIndex += 1U;
    pushBase += kDwordSize;
  }

  // For fast-linked pipelines, add an inline UBO offset after all the actual sets that points to
  // spec constant fallback data
  if (key.getType() == SwvkPipelineLayoutType::kIndependent) {
    const VkDescriptorMappingSourceHeapDataEXT HeapData = {
     .heapOffset = 0U,
     .pushOffset = pushBase,
    };

    setMappingSource(m_mappings.emplace_back(
                       makeMapping(setIndex, 0U, VK_SPIRV_RESOURCE_TYPE_UNIFORM_BUFFER_BIT_EXT)),
                     VK_DESCRIPTOR_MAPPING_SOURCE_RESOURCE_HEAP_DATA_EXT,
                     HeapData);
  }

  // Add push address mappings for push data buffers
  for (uint32t i = 0U; i < key.getVaBindingCount(); i++) {
    const SwvkPipelineLayoutVaBinding Binding = key.getVaBinding(i);

    setMappingSource(m_mappings.emplace_back(makeMapping(
                       SwvkDescriptorSets::kVirtual, Binding.binding, kAddressResourceMask)),
                     VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_ADDRESS_EXT,
                     uint32t{Binding.vaOffset});
  }
}

void SwvkPipelineLayout::initPushDataCopy() {
  for (const uint32t Index : bit::BitMask(getPushDataMask())) {
    const SwvkPushDataBlock Block        = getPushDataBlock(Index);
    const uint64t           ResourceMask = Block.getResourceDwordMask();

    // Copies need to be entirely dword-aligned, so pad in case any push data block begins or ends
    // outside of a dword boundary.
    const uint32t SrcOffset = SwvkPushDataBlock::computeBlockOffsetForIndex(Index) / kDwordSize;
    const uint32t DstOffset = Block.getOffset() / kDwordSize;
    const uint32t DstEnd    = align(Block.getOffset() + Block.getSize(), kDwordSize) / kDwordSize;

    // Add and merge copy ranges for individual push data dwords
    for (uint32t i = 0U; i < DstEnd - DstOffset; i++) {
      const bool bResource = (ResourceMask & (uint64t{1U} << i)) != 0U;

      // Constant data is packed per stage. Resource data is expected to be laid out correctly
      // already, so we need to use the "destination" offset even for the source.
      addPushDataCopyEntry({
       .isResource     = bResource,
       .srcDwordOffset = static_cast<uint8t>((bResource ? DstOffset : SrcOffset) + i),
       .dstDwordOffset = static_cast<uint8t>(DstOffset + i),
       .dwordCount     = 1U,
      });
    }
  }
}

void SwvkPipelineLayout::addPushDataCopyEntry(const PushDataCopy& entry) {
  if (entry.dwordCount == 0U) {
    return;
  }

  if (!m_push_data.copies.empty()) {
    PushDataCopy& last = m_push_data.copies.back();

    if (last.isResource
        == entry.isResource
        && last.srcDwordOffset
        + last.dwordCount
        == entry.srcDwordOffset
        && last.dstDwordOffset
        + last.dwordCount
        == entry.dstDwordOffset) {
      last.dwordCount = static_cast<uint8t>(last.dwordCount + entry.dwordCount);
      return;
    }
  }

  m_push_data.copies.push_back(entry);
  m_push_data.needsGather = m_push_data.needsGather || !entry.isResource;
}

void SwvkShaderBindingMap::addBinding(SwvkShaderBinding srcBinding, SwvkShaderBinding dstBinding) {
  m_bindings.insert_or_assign(srcBinding, dstBinding);
}

void SwvkShaderBindingMap::addPushData(const SwvkPushDataBlock& block, uint32t offset) {
  m_push_data.push_back({.block = block, .offset = offset});
}

auto SwvkShaderBindingMap::mapBinding(SwvkShaderBinding srcBinding) const
  -> const SwvkShaderBinding* {
  const auto Entry = m_bindings.find(srcBinding);
  return Entry != m_bindings.end() ? &Entry->second : nullptr;
}

auto SwvkShaderBindingMap::mapPushData(VkShaderStageFlags stage, uint32t offset) const -> uint32t {
  for (const PushDataMapping& mapping : m_push_data) {
    const SwvkPushDataBlock& block = mapping.block;

    if ((block.getStageMask() & stage)
        != 0U
        && offset
        >= block.getOffset()
        && offset
        < block.getOffset()
        + block.getSize()) {
      return mapping.offset + offset - block.getOffset();
    }
  }

  return kNoMapping;
}

SwvkPipelineBindings::SwvkPipelineBindings(SwvkDevice*                      device,
                                           SwvkPipelineLayoutFactory*       factory,
                                           const SwvkPipelineLayoutBuilder& builder) {
  const VkShaderStageFlags StageMask = builder.getStageMask();
  const bool               bGraphics = (StageMask & VK_SHADER_STAGE_ALL_GRAPHICS) != 0U;

  // Fill metadata structures that are independent of set layouts
  buildMetadata(builder);

  // Build pipeline layout for graphics pipeline libraries if applicable
  if (bGraphics && device->canUseGraphicsPipelineLibrary()) {
    buildPipelineLayout(SwvkPipelineLayoutType::kIndependent, device, builder, factory);
  }

  // Build pipeline layout for monolithic pipelines if binding layouts for all shader stages are
  // known
  constexpr VkShaderStageFlags kRequiredStages =
    VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

  const bool bComplete = bGraphics ? (StageMask & kRequiredStages) == kRequiredStages
                                   : StageMask == VK_SHADER_STAGE_COMPUTE_BIT;

  if (bComplete) {
    buildPipelineLayout(SwvkPipelineLayoutType::kMerged, device, builder, factory);
  }
}

void SwvkPipelineBindings::buildPipelineLayout(SwvkPipelineLayoutType           type,
                                               SwvkDevice*                      device,
                                               const SwvkPipelineLayoutBuilder& builder,
                                               SwvkPipelineLayoutFactory*       factory) {
  const SwvkPipelineLayoutFlags Flags = getPipelineLayoutFlags(type, builder);
  const SetInfos                SetInfo =
    computeSetMaskAndCount(type, builder.getStageMask(), builder.getBindings());

  const PushDataBlockList PushDataBlocks = buildPushDataBlocks(type, device, SetInfo, builder);

  // Descriptor processing needs to know the exact push data offsets
  const SetLayoutList SetLayouts =
    buildDescriptorSetLayouts(type, Flags, SetInfo, builder, factory);

  // Create the actual pipeline layout
  PerLayoutInfo&              layout = m_layouts[static_cast<usize>(type)];

  const SwvkPipelineLayoutKey Key(type,
                                  Flags,
                                  builder.getStageMask(),
                                  dakt::span(PushDataBlocks.data(), PushDataBlocks.size()),
                                  dakt::span(SetLayouts.data(), SetLayouts.size()),
                                  makeBindingRange(layout.vaBindings));

  layout.layout = factory->createPipelineLayout(Key);
}

auto SwvkPipelineBindings::buildPushDataBlocks(SwvkPipelineLayoutType           type,
                                               SwvkDevice*                      device,
                                               const SetInfos&                  setInfos,
                                               const SwvkPipelineLayoutBuilder& builder)
  -> PushDataBlockList {
  constexpr uint32t kBlockAlignment = sizeof(uint64t);

  PerLayoutInfo&    layout          = m_layouts[static_cast<usize>(type)];

  // Process and re-map data blocks
  dakt::array<SwvkPushDataBlock, SwvkPushDataBlock::kMaxBlockCount> blocks = {};

  uint32t pushDataMask = builder.getPushDataMask();
  uint32t pushDataSize = 0U;

  // Reserve push data space for heap offsets
  if (type != SwvkPipelineLayoutType::kBuiltIn && device->canUseDescriptorHeap()) {
    pushDataSize += kDwordSize * setInfos.count;
  }

  if (type == SwvkPipelineLayoutType::kIndependent && device->canUseDescriptorHeap()) {
    pushDataSize += kDwordSize;
  }

  if (type == SwvkPipelineLayoutType::kIndependent) {
    // For independent layouts, we don't know in advance how the other stages are going to use
    // their push constants, so allocate the maximum amount.
    const VkShaderStageFlags StageMask =
      VK_SHADER_STAGE_ALL_GRAPHICS & util::shaderStages(device->getShaderPipelineStages());

    const auto AddBlock = [&](VkShaderStageFlags stages, uint32t size) -> void {
      const uint32t Index  = SwvkPushDataBlock::computeIndex(stages);

      blocks[Index]        = SwvkPushDataBlock(stages, pushDataSize, size, kBlockAlignment, 0U);

      pushDataSize        += size;
      pushDataMask        |= 1U << Index;
    };

    pushDataSize = align(pushDataSize, kBlockAlignment);
    AddBlock(StageMask, static_cast<uint32t>(kMaxSharedPushDataSize));

    for (const uint32t StageIndex : bit::BitMask(StageMask)) {
      const VkShaderStageFlags Stage = 1U << StageIndex;
      AddBlock(Stage, SwvkPushDataBlock::computeBlockSizeForStage(Stage));
    }

    // Move blocks to pre-computed locations
    for (const uint32t Index : bit::BitMask(builder.getPushDataMask())) {
      SwvkPushDataBlock block = builder.getPushDataBlock(Index);
      block.rebase(blocks[Index].getOffset(), blocks[Index].getSize());
      blocks[Index] = block;
    }
  } else {
    // Pack push data as tightly as possible
    for (const uint32t Index : bit::BitMask(builder.getPushDataMask())) {
      SwvkPushDataBlock block = builder.getPushDataBlock(Index);

      pushDataSize            = align(pushDataSize, block.getAlignment());
      block.rebase(pushDataSize, block.getSize());
      pushDataSize  += block.getSize();

      blocks[Index]  = block;
    }
  }

  for (const uint32t Index : bit::BitMask(builder.getPushDataMask())) {
    layout.bindingMap.addPushData(builder.getPushDataBlock(Index), blocks[Index].getOffset());
  }

  // Compact the array based on the bit mask
  PushDataBlockList result;

  for (const uint32t Index : bit::BitMask(pushDataMask)) {
    result.push_back(blocks[Index]);
  }

  return result;
}

auto SwvkPipelineBindings::buildDescriptorSetLayouts(SwvkPipelineLayoutType           type,
                                                     SwvkPipelineLayoutFlags          flags,
                                                     const SetInfos&                  setInfos,
                                                     const SwvkPipelineLayoutBuilder& builder,
                                                     SwvkPipelineLayoutFactory*       factory)
  -> SetLayoutList {
  PerLayoutInfo& layout              = m_layouts[static_cast<usize>(type)];

  const bool     bSamplerHeap        = flags.test(SwvkPipelineLayoutFlag::kUsesSamplerHeap);
  const uint32t  BaseSetIndex        = bSamplerHeap ? 1U : 0U;
  uint32t        virtualBindingCount = 0U;

  // Generate descriptor set layout keys from all bindings
  dakt::array<SwvkDescriptorSetLayoutKey, kMaxSets> setLayoutKeys = {};

  for (SwvkShaderDescriptor binding : builder.getBindings()) {
    const SwvkShaderBinding SrcMapping = shaderBinding(binding);

    if (binding.usesDescriptor()) {
      const uint32t Set          = setInfos.map[computeSetForBinding(type, binding)];
      const uint32t BindingIndex = setLayoutKeys[Set].add(SwvkDescriptorSetLayoutBinding(binding));

      const SwvkShaderBinding DstMapping(binding.getStageMask(), Set + BaseSetIndex, BindingIndex);
      layout.bindingMap.addBinding(SrcMapping, DstMapping);

      layout.setStateMasks[Set] |= computeStateMask(binding);

      // These add nothing for a binding without descriptors
      appendDescriptors(layout.setDescriptors[Set], binding, DstMapping);
      appendDescriptors(binding.isUniformBuffer() ? layout.setUniformBuffers[Set]
                                                  : layout.setResources[Set],
                        binding,
                        DstMapping);
      continue;
    }

    const SwvkShaderBinding DstMapping(
      binding.getStageMask(), SwvkDescriptorSets::kVirtual, virtualBindingCount);
    layout.bindingMap.addBinding(SrcMapping, DstMapping);
    virtualBindingCount += 1U;

    if (binding.getDescriptorCount() == 0U) {
      continue;
    }

    // Compute correct push data offset for the resource
    const uint32t Offset =
      layout.bindingMap.mapPushData(binding.getStageMask(), binding.getBlockOffset());

    if (Offset == kNoMapping) {
      throw SwvkError(
        str::format("No push data mapping found for offset ", binding.getBlockOffset()));
    }

    binding.setBlockOffset(Offset);

    // This can be either a sampler or raw buffer address
    appendDescriptors(binding.getDescriptorType() == VK_DESCRIPTOR_TYPE_SAMPLER ? layout.samplers
                                                                                : layout.vaBindings,
                      binding,
                      DstMapping);
  }

  // Remap sampler descriptor heap bindings
  if (bSamplerHeap) {
    const SwvkShaderBinding DstMapping(builder.getStageMask(), 0U, 0U);

    for (uint32t i = 0U; i < builder.getSamplerHeapBindingCount(); i++) {
      layout.bindingMap.addBinding(builder.getSamplerHeapBinding(i), DstMapping);
    }
  }

  // Remap spec data buffer when using independent sets.
  if (type == SwvkPipelineLayoutType::kIndependent) {
    const SwvkShaderBinding DstMapping(
      builder.getStageMask(), BaseSetIndex + SwvkDescriptorSets::kGpIndependentSetCount, 0U);

    for (uint32t i = 0U; i < builder.getSpecDataBindingCount(); i++) {
      layout.bindingMap.addBinding(builder.getSpecDataBinding(i), DstMapping);
    }
  }

  // Create the actual descriptor set layout objects
  SetLayoutList setLayouts(setInfos.count);

  for (const uint32t Index : bit::BitMask(setInfos.mask)) {
    setLayouts[Index] = factory->createDescriptorSetLayout(setLayoutKeys[Index]);
  }

  return setLayouts;
}

void SwvkPipelineBindings::buildMetadata(const SwvkPipelineLayoutBuilder& builder) {
  for (const SwvkShaderDescriptor& binding : builder.getBindings()) {
    const SwvkShaderBinding SrcMapping = shaderBinding(binding);
    const bool              bSampler   = binding.getDescriptorType() == VK_DESCRIPTOR_TYPE_SAMPLER;

    if (bSampler && binding.usesDescriptor()) {
      throw SwvkError("Sampler descriptor without push index found");
    }

    if (binding.getDescriptorType() == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
      throw SwvkError("Combined image/sampler descriptors not supported");
    }

    if (binding.getDescriptorCount() == 0U) {
      continue;
    }

    if (!bSampler) {
      if ((binding.getAccess() & vk::kAccessWriteMask) != 0U) {
        appendDescriptors(m_read_write_resources, binding, SrcMapping);

        if (binding.getAccessOp() == SwvkAccessOp()) {
          m_hazardous_stage_mask |= binding.getStageMask();
        }
      } else {
        for (const uint32t StageIndex : bit::BitMask(binding.getStageMask())) {
          appendDescriptors(m_read_only_resources[StageIndex], binding, SrcMapping);
        }
      }
    }

    m_nonempty_stage_mask |= binding.getStageMask();

    m_barrier.stages      |= util::pipelineStages(binding.getStageMask());
    m_barrier.access      |= binding.getAccess();

    m_descriptor_count    += binding.getDescriptorCount();
  }
}

auto SwvkPipelineBindings::getPipelineLayoutFlags(SwvkPipelineLayoutType           type,
                                                  const SwvkPipelineLayoutBuilder& builder)
  -> SwvkPipelineLayoutFlags {
  // Independent layouts always need to assume that at least one stage uses samplers
  const bool bSamplers =
    type
    == SwvkPipelineLayoutType::kIndependent
    || dakt::ranges::any_of(builder.getBindings(),
                            [](const SwvkShaderDescriptor& binding) noexcept -> bool {
                              return binding.getDescriptorType()
                                     == VK_DESCRIPTOR_TYPE_SAMPLER
                                     && !binding.usesDescriptor();
                            });

  SwvkPipelineLayoutFlags result;

  if (bSamplers) {
    result.set(SwvkPipelineLayoutFlag::kUsesSamplerHeap);
  }

  return result;
}

auto SwvkPipelineBindings::computeStateMask(const SwvkShaderDescriptor& binding) -> uint32t {
  return SwvkDescriptorState::computeMask(binding.getStageMask(),
                                          binding.isUniformBuffer() ? SwvkDescriptorClass::kBuffer
                                                                    : SwvkDescriptorClass::kView);
}

auto SwvkPipelineBindings::computeSetForBinding(SwvkPipelineLayoutType      type,
                                                const SwvkShaderDescriptor& binding) -> uint32t {
  const VkShaderStageFlags Stage = binding.getStageMask();

  if (!binding.usesDescriptor()) {
    return kNoMapping;
  }

  if (Stage == VK_SHADER_STAGE_COMPUTE_BIT) {
    return SwvkDescriptorSets::kCpResources;
  }

  if (type == SwvkPipelineLayoutType::kIndependent) {
    return (Stage & VK_SHADER_STAGE_FRAGMENT_BIT) != 0U
             ? SwvkDescriptorSets::kGpIndependentFsResources
             : SwvkDescriptorSets::kGpIndependentVsResources;
  }

  return binding.isUniformBuffer() ? SwvkDescriptorSets::kGpBuffers : SwvkDescriptorSets::kGpViews;
}

auto SwvkPipelineBindings::computeSetMaskAndCount(SwvkPipelineLayoutType   type,
                                                  VkShaderStageFlags       stageMask,
                                                  SwvkPipelineBindingRange bindings) -> SetInfos {
  SetInfos result;

  if (type == SwvkPipelineLayoutType::kIndependent) {
    // For independent layouts, we need to keep the set mapping consistent
    result.count = SwvkDescriptorSets::kGpIndependentSetCount;

    if ((stageMask & VK_SHADER_STAGE_FRAGMENT_BIT) != 0U) {
      result.mask |= 1U << SwvkDescriptorSets::kGpIndependentFsResources;
    }

    if ((stageMask & VK_SHADER_STAGE_VERTEX_BIT) != 0U) {
      result.mask |= 1U << SwvkDescriptorSets::kGpIndependentVsResources;
    }

    for (uint32t i = 0U; i < result.count; i++) {
      result.map[i] = static_cast<uint8t>(i);
    }

    return result;
  }

  // Iterate over bindings to check which sets are actively used, then filter out any empty sets in
  // order to reduce some overhead that we may otherwise get when there are gaps in used sets.
  dakt::array<uint32t, kMaxSets> setSizes = {};

  for (const SwvkShaderDescriptor& binding : bindings) {
    if (binding.usesDescriptor()) {
      setSizes[computeSetForBinding(type, binding)] += binding.getDescriptorCount();
    }
  }

  // Compute mapping from logical set to real set index
  for (usize i = 0U; i < kMaxSets; i++) {
    if (setSizes[i] != 0U) {
      result.map[i]  = static_cast<uint8t>(result.count);
      result.count  += 1U;
    }
  }

  // Compute compact mask of all used sets
  result.mask = (1U << result.count) - 1U;
  return result;
}

SwvkPipelineLayoutBuilder::SwvkPipelineLayoutBuilder(VkShaderStageFlags stageMask) noexcept
    : m_stage_mask(stageMask) {
}

void SwvkPipelineLayoutBuilder::addPushData(const SwvkPushDataBlock& block) {
  const uint32t Index = SwvkPushDataBlock::computeIndex(block.getStageMask());

  if (!block.isEmpty()) {
    m_push_mask |= 1U << Index;
    m_push_data[Index].merge(block);
  }
}

void SwvkPipelineLayoutBuilder::addBindings(dakt::span<const SwvkShaderDescriptor> bindings) {
  m_bindings.reserve(m_bindings.size() + bindings.size());

  // Insertion sort: behind all bindings that are not ordered after the new one
  for (const SwvkShaderDescriptor& binding : bindings) {
    usize index = m_bindings.size();

    m_bindings.push_back(binding);

    while (index != 0U && binding.lt(m_bindings[index - 1U])) {
      m_bindings[index]  = m_bindings[index - 1U];
      index             -= 1U;
    }

    m_bindings[index] = binding;
  }
}

void SwvkPipelineLayoutBuilder::addSamplerHeap(const SwvkShaderBinding& binding) {
  m_sampler_heaps.push_back(binding);
}

void SwvkPipelineLayoutBuilder::addSpecDataBuffer(const SwvkShaderBinding& binding) {
  m_spec_data_buffers.push_back(binding);
}

void SwvkPipelineLayoutBuilder::addLayout(const SwvkPipelineLayoutBuilder& layout) {
  m_stage_mask |= layout.m_stage_mask;
  m_push_mask  |= layout.m_push_mask;

  for (const uint32t Index : bit::BitMask(layout.getPushDataMask())) {
    const SwvkPushDataBlock SrcBlock = layout.getPushDataBlock(Index);

    if (m_push_data[Index].isEmpty()) {
      m_push_data[Index] = SrcBlock;
    } else {
      m_push_data[Index].merge(SrcBlock);
    }
  }

  addBindings(layout.getBindings());

  for (const SwvkShaderBinding& binding : layout.m_sampler_heaps) {
    addSamplerHeap(binding);
  }

  for (const SwvkShaderBinding& binding : layout.m_spec_data_buffers) {
    addSpecDataBuffer(binding);
  }
}

DAKTLIB_END_NAMESPACE_SWVK
