/// @file sampler.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Samplers, their descriptors and the pool that creates and recycles them
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iterator>
#include <mutex>
#include <span>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/sampler.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/math.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

using ColorComponents            = dakt::array<float, 4>;

/// Shift that converts bytes to kilobytes for the log
constexpr uint32t kKilobyteShift = 10U;

/// @brief A border color that needs no extension
struct FixedBorderColor {
    ColorComponents color = {};
    VkBorderColor   type  = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
};

constexpr auto kFixedBorderColors = dakt::to_array<FixedBorderColor>({
 {.color = {0.0F, 0.0F, 0.0F, 0.0F}, .type = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK},
 {.color = {0.0F, 0.0F, 0.0F, 1.0F},      .type = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK},
 {.color = {1.0F, 1.0F, 1.0F, 1.0F},      .type = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE},
});

/// @returns The level of detail limit that a sampler key stores as @p lod
auto decodeLod(uint32t lod) -> float {
  return bit::decodeFixed<uint32t, SwvkSamplerKey::kLodIntBits, SwvkSamplerKey::kLodFracBits>(lod);
}

/// @returns The level of detail bias that a sampler key stores as @p bias
auto decodeLodBias(uint32t bias) -> float {
  return bit::decodeFixed<int32t, SwvkSamplerKey::kLodBiasIntBits, SwvkSamplerKey::kLodFracBits>(
    static_cast<int32t>(bias));
}

/// @brief Applies the inverse of a view swizzle to a border color
///
/// Applying the view swizzle to the result returns the intended border color to the extent
/// possible.
auto swizzleBorderColor(const VkClearColorValue& color, const VkComponentMapping& mapping) noexcept
  -> VkClearColorValue {
  using Swizzles              = dakt::array<VkComponentSwizzle, 4>;

  constexpr Swizzles kTargets = {
   VK_COMPONENT_SWIZZLE_R,
   VK_COMPONENT_SWIZZLE_G,
   VK_COMPONENT_SWIZZLE_B,
   VK_COMPONENT_SWIZZLE_A,
  };

  const auto      Color    = dakt::bit_cast<ColorComponents>(color);
  Swizzles        swizzles = {mapping.r, mapping.g, mapping.b, mapping.a};
  ColorComponents result   = {};

  // Normalize component mapping for inverse look-up
  for (usize i = 0U; i < swizzles.size(); i++) {
    if (swizzles[i] == VK_COMPONENT_SWIZZLE_IDENTITY) {
      swizzles[i] = kTargets[i];
    }
  }

  for (usize i = 0U; i < result.size(); i++) {
    const auto Source = static_cast<usize>(
      dakt::ranges::distance(swizzles.begin(), dakt::ranges::find(swizzles, kTargets[i])));

    if (Source < Color.size()) {
      result[i] = Color[Source];
    } else {
      // The border color component itself isn't used at all, check whether it is mapped to a
      // special value.
      result[i] = swizzles[i] == VK_COMPONENT_SWIZZLE_ONE ? 1.0F : 0.0F;
    }
  }

  return dakt::bit_cast<VkClearColorValue>(result);
}

} // namespace

SwvkSampler::SwvkSampler(SwvkSamplerPool* pool, const SwvkSamplerKey& key, uint16t index)
    : m_pool(pool)
    , m_key(key)
    , m_descriptor(createDescriptor(index)) {
}

SwvkSampler::~SwvkSampler() {
  m_pool->m_descriptor_heap.freeSampler(m_descriptor);
}

void SwvkSampler::release() {
  m_pool->releaseSampler(int32t{m_descriptor.samplerIndex});
}

auto SwvkSampler::createDescriptor(uint16t index) const -> SwvkSamplerDescriptor {
  const SwvkSamplerProperties& properties  = m_key.properties;
  const SwvkDeviceFeatures&    features    = m_pool->m_device->features();

  const auto                   ViewFormat  = static_cast<VkFormat>(properties.viewFormat);
  const SwvkFormatInfo*        pFormatInfo = lookupFormatInfo(ViewFormat);

  // We generally want to preserve the border color as-is, and only apply the inverse swizzle if
  // the device applies the image view swizzle to border colors as well.
  auto borderColorSwizzle = vk::makeStruct<VkSamplerBorderColorComponentMappingCreateInfoEXT>(
    VK_STRUCTURE_TYPE_SAMPLER_BORDER_COLOR_COMPONENT_MAPPING_CREATE_INFO_EXT);
  borderColorSwizzle.components = {
   .r = static_cast<VkComponentSwizzle>(properties.viewSwizzleR),
   .g = static_cast<VkComponentSwizzle>(properties.viewSwizzleG),
   .b = static_cast<VkComponentSwizzle>(properties.viewSwizzleB),
   .a = static_cast<VkComponentSwizzle>(properties.viewSwizzleA),
  };
  borderColorSwizzle.srgb =
    pFormatInfo != nullptr && pFormatInfo->flags.test(SwvkFormatFlag::kColorSpaceSrgb) ? VK_TRUE
                                                                                       : VK_FALSE;

  auto borderColorInfo = vk::makeStruct<VkSamplerCustomBorderColorCreateInfoEXT>(
    VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT);
  borderColorInfo.customBorderColor =
    swizzleBorderColor(m_key.borderColor, borderColorSwizzle.components);

  if (features.extCustomBorderColor.customBorderColorWithoutFormat == VK_FALSE) {
    borderColorInfo.format = ViewFormat;
  }

  auto reductionInfo = vk::makeStruct<VkSamplerReductionModeCreateInfo>(
    VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO);
  reductionInfo.reductionMode = static_cast<VkSamplerReductionMode>(properties.reduction);

  auto samplerInfo = vk::makeStruct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
  samplerInfo.magFilter               = static_cast<VkFilter>(properties.magFilter);
  samplerInfo.minFilter               = static_cast<VkFilter>(properties.minFilter);
  samplerInfo.mipmapMode              = static_cast<VkSamplerMipmapMode>(properties.mipMode);
  samplerInfo.addressModeU            = static_cast<VkSamplerAddressMode>(properties.addressU);
  samplerInfo.addressModeV            = static_cast<VkSamplerAddressMode>(properties.addressV);
  samplerInfo.addressModeW            = static_cast<VkSamplerAddressMode>(properties.addressW);
  samplerInfo.mipLodBias              = decodeLodBias(properties.lodBias);
  samplerInfo.anisotropyEnable        = properties.anisotropy != 0U ? VK_TRUE : VK_FALSE;
  samplerInfo.maxAnisotropy           = static_cast<float>(properties.anisotropy);
  samplerInfo.compareEnable           = properties.compareEnable;
  samplerInfo.compareOp               = static_cast<VkCompareOp>(properties.compareOp);
  samplerInfo.minLod                  = decodeLod(properties.minLod);
  samplerInfo.maxLod                  = decodeLod(properties.maxLod);
  samplerInfo.borderColor             = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  samplerInfo.unnormalizedCoordinates = properties.pixelCoord;

  if (properties.legacyCube
      != 0U
      && features.extNonSeamlessCubeMap.nonSeamlessCubeMap
      != VK_FALSE) {
    samplerInfo.flags |= VK_SAMPLER_CREATE_NON_SEAMLESS_CUBE_MAP_BIT_EXT;
  }

  if (properties.hasBorder != 0U) {
    samplerInfo.borderColor = determineBorderColorType(borderColorInfo);

    if (features.extBorderColorSwizzle.borderColorSwizzle
        != VK_FALSE
        && features.extBorderColorSwizzle.borderColorSwizzleFromImage
        == VK_FALSE) {
      borderColorSwizzle.pNext = dakt::exchange(samplerInfo.pNext, &borderColorSwizzle);
    }
  }

  if (samplerInfo.borderColor
      == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT
      || samplerInfo.borderColor
      == VK_BORDER_COLOR_INT_CUSTOM_EXT) {
    borderColorInfo.pNext = dakt::exchange(samplerInfo.pNext, &borderColorInfo);
  }

  if (reductionInfo.reductionMode != VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE) {
    reductionInfo.pNext = dakt::exchange(samplerInfo.pNext, &reductionInfo);
  }

  return m_pool->m_descriptor_heap.createSampler(index, samplerInfo);
}

auto SwvkSampler::determineBorderColorType(
  const VkSamplerCustomBorderColorCreateInfoEXT& info) const -> VkBorderColor {
  const auto Color           = dakt::bit_cast<ColorComponents>(info.customBorderColor);

  // Depth comparison only looks at the first component
  const usize ComponentCount = m_key.properties.compareEnable != 0U ? 1U : Color.size();
  const auto  Components     = dakt::span(Color).first(ComponentCount);

  // Iterate over border colors and try to find an exact match
  for (const FixedBorderColor& entry : kFixedBorderColors) {
    if (dakt::ranges::equal(Components, dakt::span(entry.color).first(ComponentCount))) {
      return entry.type;
    }
  }

  // If custom border colors are supported, use that
  const auto& features = m_pool->m_device->features().extCustomBorderColor;

  if (features.customBorderColors
      != VK_FALSE
      && (features.customBorderColorWithoutFormat
          != VK_FALSE
          || info.format
          != VK_FORMAT_UNDEFINED)) {
    return VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
  }

  // Otherwise, use the sum of absolute differences to find the closest fallback value. Some D3D9
  // games may rely on this.
  Logger::warn("SWVK: Custom border colors not supported");

  VkBorderColor result = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  float         minSad = -1.0F;

  for (const FixedBorderColor& entry : kFixedBorderColors) {
    float sad = 0.0F;

    for (usize i = 0U; i < ComponentCount; i++) {
      sad += dakt::abs(Components[i] - entry.color[i]);
    }

    if (sad < minSad || minSad < 0.0F) {
      minSad = sad;
      result = entry.type;
    }
  }

  return result;
}

SwvkSamplerDescriptorHeap::SwvkSamplerDescriptorHeap(SwvkDevice*          device,
                                                     SwvkMemoryAllocator& allocator,
                                                     uint32t              size)
    : m_device(device)
    , m_descriptor_count(size) {
  try {
    if (!device->canUseDescriptorHeap()) {
      initDescriptorLayout();
    }

    if (device->canUseDescriptorHeap() || device->canUseDescriptorBuffer()) {
      initDescriptorHeap(allocator);
    } else {
      initDescriptorPool();
    }
  } catch (...) {
    destroyLegacyObjects();
    throw;
  }
}

SwvkSamplerDescriptorHeap::~SwvkSamplerDescriptorHeap() {
  destroyLegacyObjects();
}

auto SwvkSamplerDescriptorHeap::getDescriptorHeapInfo() const noexcept
  -> SwvkDescriptorHeapBindingInfo {
  if (m_heap.buffer == nullptr) {
    return {};
  }

  const SwvkResourceBufferInfo BufferInfo = m_heap.buffer->getSliceInfo();

  // The reserved size is only ever set with descriptor heaps
  return SwvkDescriptorHeapBindingInfo{
   .buffer       = BufferInfo.buffer,
   .gpuAddress   = BufferInfo.gpuAddress,
   .reservedSize = m_heap.reservedSize,
   .bufferSize   = BufferInfo.size,
  };
}

auto SwvkSamplerDescriptorHeap::createSampler(uint16t index, const VkSamplerCreateInfo& createInfo)
  -> SwvkSamplerDescriptor {
  const auto&           vkd = m_device->vkd();

  SwvkSamplerDescriptor descriptor;
  descriptor.samplerIndex = index;

  if (!m_device->canUseDescriptorHeap() || m_device->hasCudaInterop()) {
    const VkResult Status =
      vkd->vkCreateSampler(vkd->device(), &createInfo, nullptr, &descriptor.samplerObject);

    if (Status != VK_SUCCESS) {
      // Not fatal on descriptor heap path
      if (!m_device->canUseDescriptorHeap()) {
        throw SwvkError(str::format("Failed to create sampler object: ", Status));
      }

      Logger::warn(str::format("Failed to create legacy sampler object: ", Status));
    }
  }

  if (m_device->canUseDescriptorHeap()) {
    try {
      writeHeapDescriptor(index, createInfo);
    } catch (...) {
      vkd->vkDestroySampler(vkd->device(), descriptor.samplerObject, nullptr);
      throw;
    }
  } else if (m_device->canUseDescriptorBuffer()) {
    writeBufferDescriptor(index, descriptor.samplerObject);
  } else {
    writeSetDescriptor(index, descriptor.samplerObject);
  }

  return descriptor;
}

void SwvkSamplerDescriptorHeap::freeSampler(SwvkSamplerDescriptor sampler) noexcept {
  const auto& vkd = m_device->vkd();

  if (m_device->canUseDescriptorHeap()) {
    freeBorderColor(sampler.samplerIndex);
  }

  vkd->vkDestroySampler(vkd->device(), sampler.samplerObject, nullptr);
}

void SwvkSamplerDescriptorHeap::initDescriptorLayout() {
  const auto&                  vkd     = m_device->vkd();
  const bool                   bBuffer = m_device->canUseDescriptorBuffer();

  VkDescriptorSetLayoutBinding binding = {};
  binding.descriptorType               = VK_DESCRIPTOR_TYPE_SAMPLER;
  binding.descriptorCount              = m_descriptor_count;
  binding.stageFlags                   = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT;

  VkDescriptorBindingFlags bindingFlags = 0U;

  if (!bBuffer) {
    bindingFlags = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT
                   | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT
                   | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
  }

  auto layoutFlags = vk::makeStruct<VkDescriptorSetLayoutBindingFlagsCreateInfo>(
    VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO);
  layoutFlags.bindingCount  = 1U;
  layoutFlags.pBindingFlags = &bindingFlags;

  auto layoutInfo           = vk::makeStruct<VkDescriptorSetLayoutCreateInfo>(
    VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
  layoutInfo.pNext        = &layoutFlags;
  layoutInfo.flags        = bBuffer ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT
                                    : VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
  layoutInfo.bindingCount = 1U;
  layoutInfo.pBindings    = &binding;

  const VkResult Status =
    vkd->vkCreateDescriptorSetLayout(vkd->device(), &layoutInfo, nullptr, &m_legacy.setLayout);

  if (Status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to create sampler descriptor set layout: ", Status));
  }
}

void SwvkSamplerDescriptorHeap::initDescriptorPool() {
  const auto&          vkd      = m_device->vkd();

  VkDescriptorPoolSize poolSize = {};
  poolSize.type                 = VK_DESCRIPTOR_TYPE_SAMPLER;
  poolSize.descriptorCount      = m_descriptor_count;

  auto poolInfo =
    vk::makeStruct<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
  poolInfo.flags         = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
  poolInfo.maxSets       = 1U;
  poolInfo.poolSizeCount = 1U;
  poolInfo.pPoolSizes    = &poolSize;

  VkResult status = vkd->vkCreateDescriptorPool(vkd->device(), &poolInfo, nullptr, &m_legacy.pool);

  if (status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to create sampler pool: ", status));
  }

  auto setInfo =
    vk::makeStruct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
  setInfo.descriptorPool     = m_legacy.pool;
  setInfo.descriptorSetCount = 1U;
  setInfo.pSetLayouts        = &m_legacy.setLayout;

  status = vkd->vkAllocateDescriptorSets(vkd->device(), &setInfo, &m_legacy.set);

  if (status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to allocate sampler descriptor set: ", status));
  }
}

void SwvkSamplerDescriptorHeap::initDescriptorHeap(SwvkMemoryAllocator& allocator) {
  constexpr VkMemoryPropertyFlags kMemoryFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
                                                 | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                 | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

  const auto&                     vkd          = m_device->vkd();

  SwvkBufferCreateInfo            bufferInfo;
  bufferInfo.usage     = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  bufferInfo.debugName = "Sampler heap";

  if (m_device->canUseDescriptorHeap()) {
    const auto& properties = m_device->properties().extDescriptorHeap;

    // Descriptor size may be smaller than the required alignment, be sure to pad
    m_heap.descriptorSize =
      align(properties.samplerDescriptorSize, properties.samplerDescriptorAlignment);
    m_heap.reservedSize  = properties.minSamplerHeapReservedRange;

    bufferInfo.usage    |= VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT;
    bufferInfo.size      = m_heap.reservedSize + (m_heap.descriptorSize * m_descriptor_count);
  } else {
    m_heap.descriptorSize  = m_device->properties().extDescriptorBuffer.samplerDescriptorSize;

    bufferInfo.usage      |= VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT;

    vkd->vkGetDescriptorSetLayoutSizeEXT(vkd->device(), m_legacy.setLayout, &bufferInfo.size);
    vkd->vkGetDescriptorSetLayoutBindingOffsetEXT(
      vkd->device(), m_legacy.setLayout, 0U, &m_heap.descriptorOffset);
  }

  Logger::info(
    str::format("Creating sampler descriptor heap (", bufferInfo.size >> kKilobyteShift, " kB)"));

  m_heap.buffer = makeRc<SwvkBuffer>(m_device, bufferInfo, allocator, kMemoryFlags);
}

void SwvkSamplerDescriptorHeap::destroyLegacyObjects() noexcept {
  const auto& vkd = m_device->vkd();

  vkd->vkDestroyDescriptorPool(vkd->device(), m_legacy.pool, nullptr);
  vkd->vkDestroyDescriptorSetLayout(vkd->device(), m_legacy.setLayout, nullptr);
}

void SwvkSamplerDescriptorHeap::writeHeapDescriptor(uint16t                    index,
                                                    const VkSamplerCreateInfo& createInfo) {
  const auto&         vkd         = m_device->vkd();
  VkSamplerCreateInfo samplerInfo = createInfo;

  // Find or allocate custom border color, and fall back to TRANSPARENT_BLACK if this fails.
  auto borderColorIndex           = vk::makeStruct<VkSamplerCustomBorderColorIndexCreateInfoEXT>(
    VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_INDEX_CREATE_INFO_EXT);

  const auto* pBorderColor = static_cast<const VkSamplerCustomBorderColorCreateInfoEXT*>(
    vk::scanChain(createInfo.pNext, VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT));

  if (pBorderColor != nullptr) {
    borderColorIndex.index = allocBorderColor(index, *pBorderColor);

    if (borderColorIndex.index != kInvalidBorderColor) {
      borderColorIndex.pNext = dakt::exchange(samplerInfo.pNext, &borderColorIndex);
    } else {
      samplerInfo.borderColor = samplerInfo.borderColor == VK_BORDER_COLOR_INT_CUSTOM_EXT
                                  ? VK_BORDER_COLOR_INT_TRANSPARENT_BLACK
                                  : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    }
  }

  const VkHostAddressRangeEXT HostRange = {
   .address = m_heap.buffer->mapPtr(m_heap.reservedSize + (m_heap.descriptorSize * index)),
   .size    = m_heap.descriptorSize,
  };

  const VkResult Status =
    vkd->vkWriteSamplerDescriptorsEXT(vkd->device(), 1U, &samplerInfo, &HostRange);

  if (Status != VK_SUCCESS) {
    freeBorderColor(index);
    throw SwvkError(str::format("Failed to write Vulkan sampler descriptor: ", Status));
  }
}

void SwvkSamplerDescriptorHeap::writeBufferDescriptor(uint16t index, VkSampler sampler) {
  const auto& vkd = m_device->vkd();

  auto info = vk::makeStruct<VkDescriptorGetInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
  info.type = VK_DESCRIPTOR_TYPE_SAMPLER;
  info.data = dakt::bit_cast<VkDescriptorDataEXT>(&sampler);

  vkd->vkGetDescriptorEXT(
    vkd->device(),
    &info,
    m_heap.descriptorSize,
    m_heap.buffer->mapPtr(m_heap.descriptorOffset + (m_heap.descriptorSize * index)));
}

void SwvkSamplerDescriptorHeap::writeSetDescriptor(uint16t index, VkSampler sampler) {
  const auto&           vkd         = m_device->vkd();

  VkDescriptorImageInfo samplerInfo = {};
  samplerInfo.sampler               = sampler;

  auto write   = vk::makeStruct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
  write.dstSet = m_legacy.set;
  write.dstArrayElement = index;
  write.descriptorCount = 1U;
  write.descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER;
  write.pImageInfo      = &samplerInfo;

  vkd->vkUpdateDescriptorSets(vkd->device(), 1U, &write, 0U, nullptr);
}

auto SwvkSamplerDescriptorHeap::registerBorderColor(
  const VkSamplerCustomBorderColorCreateInfoEXT& borderColor) -> uint32t {
  using ColorWords  = dakt::array<uint32t, 4>;

  const auto  Words = dakt::bit_cast<ColorWords>(borderColor.customBorderColor);
  auto&       infos = m_border_colors.infos;

  const auto& vkd   = m_device->vkd();

  // Make sure not to pass any random pNext chains to the driver
  VkSamplerCustomBorderColorCreateInfoEXT borderColorInfo = borderColor;
  borderColorInfo.pNext                                   = nullptr;

  // Try to find matching border color before registering a new one
  for (uint32t i = 0U; i < infos.size(); i++) {
    SwvkBorderColor& color = infos[i];

    if (color.useCount
        != 0U
        && color.format
        == borderColor.format
        && dakt::bit_cast<ColorWords>(color.color)
        == Words) {
      color.useCount += 1U;
      return i;
    }
  }

  // Try to register a new border color at a free index, but account for the possibility that an
  // external source may have already registered that index.
  const uint32t MaxCount = m_device->properties().extCustomBorderColor.maxCustomBorderColorSamplers;

  for (uint32t i = 0U; i < MaxCount; i++) {
    if (i < infos.size() && infos[i].useCount != 0U) {
      continue;
    }

    uint32t index = i;

    if (vkd->vkRegisterCustomBorderColorEXT(vkd->device(), &borderColorInfo, VK_TRUE, &index)
        == VK_SUCCESS) {
      if (index >= infos.size()) {
        infos.resize(usize{index} + 1U);
      }

      infos[index] = {
       .format   = borderColor.format,
       .color    = borderColor.customBorderColor,
       .useCount = 1U,
      };
      return index;
    }
  }

  Logger::error("Failed to register border color");
  return kInvalidBorderColor;
}

auto SwvkSamplerDescriptorHeap::allocBorderColor(
  uint16t sampler, const VkSamplerCustomBorderColorCreateInfoEXT& borderColor) -> uint32t {
  const dakt::scoped_lock Lock(m_border_colors.mutex);

  auto&                   indices = m_border_colors.indexForSampler;

  // Before anything is registered, so that running out of memory here leaks nothing. Samplers
  // without a border color must not refer to one.
  if (sampler >= indices.size()) {
    indices.resize(usize{sampler} + 1U, kInvalidBorderColor);
  }

  indices[sampler] = registerBorderColor(borderColor);
  return indices[sampler];
}

void SwvkSamplerDescriptorHeap::freeBorderColor(uint16t sampler) noexcept {
  const dakt::scoped_lock Lock(m_border_colors.mutex);

  // Check border color index for the given sampler, if it is invalid then there will be nothing to
  // do. The next sampler with this index may not have a border color, so forget about this one.
  uint32t index = kInvalidBorderColor;

  if (sampler < m_border_colors.indexForSampler.size()) {
    index = dakt::exchange(m_border_colors.indexForSampler[sampler], kInvalidBorderColor);
  }

  if (index == kInvalidBorderColor) {
    return;
  }

  // Decrement use count and free border color if it reaches 0.
  SwvkBorderColor& entry  = m_border_colors.infos[index];
  entry.useCount         -= 1U;

  if (entry.useCount == 0U) {
    const auto& vkd = m_device->vkd();
    vkd->vkUnregisterCustomBorderColorEXT(vkd->device(), index);
  }
}

SwvkSamplerPool::SwvkSamplerPool(SwvkDevice* device, SwvkMemoryAllocator& allocator)
    : m_device(device)
    , m_descriptor_heap(device, allocator, kMaxSamplerCount) {
  constexpr float kMaxLod = 256.0F;

  // Set up LRU list as a sort-of free list to allocate fresh samplers
  for (uint32t i = 0U; i < kMaxSamplerCount; i++) {
    appendLru(m_samplers[i], static_cast<int32t>(i));
  }

  // Default sampler, implicitly used for null descriptors or when creating additional samplers
  // fails for any reason. Keep a persistent reference so that this sampler does not accidentally
  // get recycled.
  SwvkSamplerKey defaultKey;
  defaultKey.setFilter(VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR);
  defaultKey.setLodRange(-kMaxLod, kMaxLod, 0.0F);
  defaultKey.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                             VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                             VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  defaultKey.setReduction(VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE);

  m_default = createSampler(defaultKey);
}

auto SwvkSamplerPool::createSampler(const SwvkSamplerKey& key) -> Rc<SwvkSampler> {
  const dakt::scoped_lock Lock(m_mutex);

  if (const auto Entry = m_sampler_lut.find(key); Entry != m_sampler_lut.end()) {
    SamplerEntry& sampler = entryAt(Entry->second);

    if (sampler.object) {
      // Remove the sampler from the LRU list if it's in there. Due to the way releasing samplers
      // is implemented upon reaching a ref count of 0, it is possible that we reach this before
      // the releasing thread inserted the sampler into the LRU list.
      if (sampler.object->m_ref_count.fetch_add(1U) == 0U) {
        removeLru(sampler, Entry->second);

        m_samplers_live.fetch_add(1U);
      }

      // We already took a reference, forward the pointer as-is
      return Rc<SwvkSampler>::unsafeCreate(&*sampler.object);
    }
  }

  // If there are no samplers we can allocate, fall back to the default
  if (m_lru_head < 0) {
    Logger::error("Failed to allocate sampler, using default one.");
    return m_default;
  }

  // Use the least recently used sampler entry. This may be a previously used sampler, or an object
  // that has not yet been initialized.
  const int32t SamplerIndex = m_lru_head;

  // Destroy existing sampler and remove the corresponding LUT entry
  SamplerEntry& sampler     = entryAt(SamplerIndex);

  if (sampler.object) {
    m_sampler_lut.erase(sampler.object->key());
    sampler.object.reset();
  }

  // Create new sampler object and set up the corresponding LUT entry. If this fails, the entry
  // stays in the LRU list.
  SwvkSampler& object = sampler.object.emplace(this, key, static_cast<uint16t>(SamplerIndex));
  m_sampler_lut.insert_or_assign(key, SamplerIndex);

  removeLru(sampler, SamplerIndex);

  // Update statistics
  m_samplers_live.fetch_add(1U);
  return Rc<SwvkSampler>(&object);
}

void SwvkSamplerPool::releaseSampler(int32t index) {
  const dakt::scoped_lock Lock(m_mutex);

  // Always decrement live counter here since it will be incremented again whenever the sampler is
  // reacquired.
  m_samplers_live.fetch_sub(1U);

  // Back off if another thread has re-aquired the sampler. This is safe since the ref count can
  // only be incremented from zero when the pool is locked.
  SamplerEntry& sampler = entryAt(index);

  if (!sampler.object || sampler.object->m_ref_count.load() != 0U) {
    return;
  }

  // It is also possible that two threads end up here while the ref count is zero. Make sure to not
  // add the sampler to the LRU list more than once in that case.
  if (samplerIsInLruList(sampler, index)) {
    return;
  }

  // Add sampler to the end of the LRU list, but keep the sampler object itself as well as the
  // look-up table entry intact in case the app wants to recreate the same sampler later.
  appendLru(sampler, index);
}

void SwvkSamplerPool::appendLru(SamplerEntry& sampler, int32t index) noexcept {
  sampler.lruPrev = m_lru_tail;
  sampler.lruNext = -1;

  if (m_lru_tail >= 0) {
    entryAt(m_lru_tail).lruNext = index;
  } else {
    m_lru_head = index;
  }

  m_lru_tail = index;
}

void SwvkSamplerPool::removeLru(SamplerEntry& sampler, int32t index) noexcept {
  if (sampler.lruPrev >= 0) {
    entryAt(sampler.lruPrev).lruNext = sampler.lruNext;
  } else if (m_lru_head == index) {
    m_lru_head = sampler.lruNext;
  }

  if (sampler.lruNext >= 0) {
    entryAt(sampler.lruNext).lruPrev = sampler.lruPrev;
  } else if (m_lru_tail == index) {
    m_lru_tail = sampler.lruPrev;
  }

  sampler.lruPrev = -1;
  sampler.lruNext = -1;
}

DAKTLIB_END_NAMESPACE_SWVK
