/// @file fake_vulkan_sampler.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Samplers, border colors and descriptor writes for the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_SAMPLER_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_SAMPLER_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/device.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// Usage: call install() once, and nothing else's install(): it brings in the descriptor and
// memory fakes. Then for each device call reset(), change state() and create the device with
// createDevice(). When everything is gone, isClean() tells whether the backend left something
// behind or used Vulkan wrongly.
//
// Buffer descriptors that are written with this header contain the address, size and type they
// were made from, see ResourceContent.
namespace test::fake::sampler {

using descriptor::Model;

using ColorWords = dakt::array<uint32t, 4>;

/// @brief A copy of a sampler create info with everything it points to
struct CreateInfo {
    /// Without the @c pNext pointer
    VkSamplerCreateInfo info = {};
    /// Types of the chained structures, in their order
    dakt::vector<VkStructureType>                                     chain;
    dakt::optional<VkSamplerBorderColorComponentMappingCreateInfoEXT> mapping;
    dakt::optional<VkSamplerCustomBorderColorCreateInfoEXT>           customColor;
    dakt::optional<VkSamplerCustomBorderColorIndexCreateInfoEXT>      colorIndex;
    dakt::optional<VkSamplerReductionModeCreateInfo>                  reduction;
};

/// @brief A sampler. Its address is the Vulkan handle.
struct Sampler {
    CreateInfo info;
    int        destroyCalls = 0;
};

/// @brief A sampler that was written to a descriptor set
struct SetWrite {
    VkDescriptorSet set     = VK_NULL_HANDLE;
    uint32t         binding = 0U;
    uint32t         element = 0U;
    VkSampler       sampler = VK_NULL_HANDLE;
};

/// @brief A sampler that was written to memory, for descriptor heaps or descriptor buffers
struct MemoryWrite {
    /// Only with descriptor heaps
    CreateInfo info;
    /// Only with descriptor buffers
    VkSampler sampler = VK_NULL_HANDLE;
    void*     address = nullptr;
    usize     size    = 0U;
};

/// @brief A registered border color
struct BorderColor {
    VkFormat   format = VK_FORMAT_UNDEFINED;
    ColorWords color  = {};
};

/// @brief What a buffer descriptor starts with
struct ResourceContent {
    VkDeviceAddress address = 0U;
    VkDeviceSize    size    = 0U;
    uint64t         type    = 0U;
};

/// @brief Optional features of the next device
struct Features {
    bool customBorderColors          = true;
    bool customBorderColorNoFormat   = true;
    bool borderColorSwizzle          = true;
    bool borderColorSwizzleFromImage = false;
    bool nonSeamlessCubeMap          = true;
};

/// @brief Limits of the next device
struct Limits {
    uint32t      maxBorderColors           = 64U;

    VkDeviceSize samplerDescriptorSize     = 24U;
    VkDeviceSize samplerHeapReservedRange  = 1'024U;

    VkDeviceSize maxResourceHeapSize       = VkDeviceSize{1U} << 30U;
    VkDeviceSize resourceHeapReservedRange = 4'096U;

    VkDeviceSize maxDescriptorBufferRange  = VkDeviceSize{1U} << 30U;
};

/// @brief What the functions report, and what they were asked to do
struct State {
    Features features;
    Limits   limits;

    /// Every sampler that was created, in order, including destroyed ones
    dakt::vector<dakt::unique_ptr<Sampler>> samplers;
    dakt::vector<SetWrite>                  setWrites;
    dakt::vector<MemoryWrite>               memoryWrites;
    /// Registered border colors by index. A test may add some of its own.
    dakt::map<uint32t, BorderColor> borderColors;
    int                             registerCalls = 0;
    /// Number of descriptors in each call to @c vkWriteResourceDescriptorsEXT
    dakt::vector<uint32t> resourceBatches;

    /// Numbers of upcoming calls that fail. They count down.
    int createFailures = 0;
    int writeFailures  = 0;

    /// Invalid uses
    int errors         = 0;
};

/// @returns The state of the one fake driver
inline auto state() -> State& {
  static State instance;
  return instance;
}

/// The value of every byte of a sampler in a descriptor heap
inline constexpr uint8t kHeapSamplerByte = 0x5CU;

namespace detail {

using descriptor::detail::consumeFailure;

/// @brief Copies the structure if @p item is of the given type
template <typename T>
void copyStruct(const VkBaseInStructure& item, VkStructureType sType, dakt::optional<T>& out) {
  if (item.sType == sType) {
    out = *static_cast<const T*>(static_cast<const void*>(&item));
  }
}

[[nodiscard]] inline auto copyInfo(const VkSamplerCreateInfo& info) -> CreateInfo {
  CreateInfo result;
  result.info       = info;
  result.info.pNext = nullptr;

  vk::iterChain(info.pNext, [&result](const VkBaseInStructure* item) -> void {
    result.chain.push_back(item->sType);

    copyStruct(*item,
               VK_STRUCTURE_TYPE_SAMPLER_BORDER_COLOR_COMPONENT_MAPPING_CREATE_INFO_EXT,
               result.mapping);
    copyStruct(
      *item, VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT, result.customColor);
    copyStruct(*item,
               VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_INDEX_CREATE_INFO_EXT,
               result.colorIndex);
    copyStruct(*item, VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, result.reduction);
  });

  return result;
}

VKAPI_ATTR inline auto VKAPI_CALL createSampler(VkDevice /*device*/,
                                                const VkSamplerCreateInfo* info,
                                                const VkAllocationCallbacks* /*allocator*/,
                                                VkSampler* out) -> VkResult {
  if (consumeFailure(state().createFailures)) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  Sampler& sampler = *state().samplers.emplace_back(dakt::make_unique<Sampler>());
  sampler.info     = copyInfo(*info);

  *out             = descriptor::detail::handleOf<VkSampler>(sampler);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroySampler(VkDevice /*device*/,
                                                 VkSampler sampler,
                                                 const VkAllocationCallbacks* /*allocator*/) {
  if (sampler != VK_NULL_HANDLE) {
    descriptor::detail::objectOf<Sampler>(sampler).destroyCalls += 1;
  }
}

VKAPI_ATTR inline void VKAPI_CALL updateDescriptorSets(VkDevice /*device*/,
                                                       uint32t                     writeCount,
                                                       const VkWriteDescriptorSet* writes,
                                                       uint32t /*copyCount*/,
                                                       const VkCopyDescriptorSet* /*copies*/) {
  for (const VkWriteDescriptorSet& write : dakt::span(writes, writeCount)) {
    if (write.descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER || write.descriptorCount != 1U) {
      state().errors += 1;
      continue;
    }

    state().setWrites.push_back({
     .set     = write.dstSet,
     .binding = write.dstBinding,
     .element = write.dstArrayElement,
     .sampler = write.pImageInfo->sampler,
    });
  }
}

VKAPI_ATTR inline auto VKAPI_CALL writeSamplerDescriptors(VkDevice /*device*/,
                                                          uint32t                      count,
                                                          const VkSamplerCreateInfo*   infos,
                                                          const VkHostAddressRangeEXT* descriptors)
  -> VkResult {
  if (consumeFailure(state().writeFailures)) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  const dakt::span Infos(infos, count);
  const dakt::span Targets(descriptors, count);

  for (uint32t i = 0U; i < count; i++) {
    CreateInfo info = copyInfo(Infos[i]);

    // A border color index has to be registered, and needs a custom border color
    if (info.colorIndex
        && (!state().borderColors.contains(info.colorIndex->index)
            || info.info.borderColor
            != VK_BORDER_COLOR_FLOAT_CUSTOM_EXT)) {
      state().errors += 1;
    }

    dakt::memset(Targets[i].address, kHeapSamplerByte, Targets[i].size);

    state().memoryWrites.push_back({
     .info    = info,
     .sampler = VK_NULL_HANDLE,
     .address = Targets[i].address,
     .size    = Targets[i].size,
    });
  }

  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL
registerCustomBorderColor(VkDevice /*device*/,
                          const VkSamplerCustomBorderColorCreateInfoEXT* info,
                          VkBool32                                       requestIndex,
                          uint32t*                                       index) -> VkResult {
  state().registerCalls += 1;

  if (requestIndex
      == VK_FALSE
      || info->pNext
      != nullptr
      || *index
      >= state().limits.maxBorderColors) {
    state().errors += 1;
  }

  const bool bAdded = state()
                        .borderColors
                        .try_emplace(*index,
                                     BorderColor{
                                      .format = info->format,
                                      .color  = dakt::bit_cast<ColorWords>(info->customBorderColor),
                                     })
                        .second;

  return bAdded ? VK_SUCCESS : VK_ERROR_TOO_MANY_OBJECTS;
}

VKAPI_ATTR inline void VKAPI_CALL unregisterCustomBorderColor(VkDevice /*device*/, uint32t index) {
  if (state().borderColors.erase(index) == 0U) {
    state().errors += 1;
  }
}

/// @brief Puts the resource into a descriptor that already has the byte pattern of its type
inline void writeContent(void* descriptor, usize size, const ResourceContent& content) {
  if (size >= sizeof(ResourceContent)) {
    dakt::memcpy(descriptor, &content, sizeof(ResourceContent));
  }
}

/// Wraps the function of @c descriptor_info
VKAPI_ATTR inline auto VKAPI_CALL writeResourceDescriptors(VkDevice device,
                                                           uint32t  count,
                                                           const VkResourceDescriptorInfoEXT* infos,
                                                           const VkHostAddressRangeEXT* descriptors)
  -> VkResult {
  const VkResult Result =
    descriptor_info::detail::writeResourceDescriptors(device, count, infos, descriptors);

  const dakt::span Infos(infos, count);
  const dakt::span Targets(descriptors, count);

  state().resourceBatches.push_back(count);

  for (uint32t i = 0U; i < count; i++) {
    const VkDescriptorType Type = Infos[i].type;

    if (Type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && Type != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
      continue;
    }

    if (const auto* pRange = dakt::bit_cast<const VkDeviceAddressRangeEXT*>(Infos[i].data);
        pRange != nullptr) {
      writeContent(Targets[i].address,
                   descriptor_info::state().sizes[static_cast<usize>(Type)],
                   {
                    .address = pRange->address,
                    .size    = pRange->size,
                    .type    = static_cast<uint64t>(Type),
                   });
    }
  }

  return Result;
}

/// Wraps the function of @c descriptor_info
VKAPI_ATTR inline void VKAPI_CALL getDescriptor(VkDevice                      device,
                                                const VkDescriptorGetInfoEXT* info,
                                                usize                         size,
                                                void*                         descriptor) {
  descriptor_info::detail::getDescriptor(device, info, size, descriptor);

  if (info->type == VK_DESCRIPTOR_TYPE_SAMPLER) {
    const VkSampler Handle = *dakt::bit_cast<const VkSampler*>(info->data);
    dakt::memcpy(descriptor, static_cast<const void*>(&Handle), sizeof(VkSampler));

    state().memoryWrites.push_back(
      {.info = {}, .sampler = Handle, .address = descriptor, .size = size});
  } else if (info->type
             == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
             || info->type
             == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
    if (const auto* pBuffer = dakt::bit_cast<const VkDescriptorAddressInfoEXT*>(info->data);
        pBuffer != nullptr) {
      writeContent(descriptor,
                   size,
                   {
                    .address = pBuffer->address,
                    .size    = pBuffer->range,
                    .type    = static_cast<uint64t>(info->type),
                   });
    }
  }
}

[[nodiscard]] constexpr auto toBool32(bool value) noexcept -> VkBool32 {
  return value ? VK_TRUE : VK_FALSE;
}

inline void adjustFeatures(VkPhysicalDeviceFeatures2& features) {
  descriptor::detail::adjustFeatures(features);

  const Features& fake = state().features;

  if (auto* pColor = findStruct<VkPhysicalDeviceCustomBorderColorFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT);
      pColor != nullptr) {
    pColor->customBorderColors             = toBool32(fake.customBorderColors);
    pColor->customBorderColorWithoutFormat = toBool32(fake.customBorderColorNoFormat);
  }

  if (auto* pSwizzle = findStruct<VkPhysicalDeviceBorderColorSwizzleFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BORDER_COLOR_SWIZZLE_FEATURES_EXT);
      pSwizzle != nullptr) {
    pSwizzle->borderColorSwizzle          = toBool32(fake.borderColorSwizzle);
    pSwizzle->borderColorSwizzleFromImage = toBool32(fake.borderColorSwizzleFromImage);
  }

  if (auto* pCube = findStruct<VkPhysicalDeviceNonSeamlessCubeMapFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NON_SEAMLESS_CUBE_MAP_FEATURES_EXT);
      pCube != nullptr) {
    pCube->nonSeamlessCubeMap = toBool32(fake.nonSeamlessCubeMap);
  }
}

inline void adjustProperties(VkPhysicalDeviceProperties2& properties) {
  descriptor::detail::adjustProperties(properties);

  const Limits& limits = state().limits;

  if (auto* pColor = findStruct<VkPhysicalDeviceCustomBorderColorPropertiesEXT>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT);
      pColor != nullptr) {
    pColor->maxCustomBorderColorSamplers = limits.maxBorderColors;
  }

  if (auto* pHeap = findStruct<VkPhysicalDeviceDescriptorHeapPropertiesEXT>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT);
      pHeap != nullptr) {
    pHeap->samplerDescriptorSize        = limits.samplerDescriptorSize;
    pHeap->minSamplerHeapReservedRange  = limits.samplerHeapReservedRange;
    pHeap->maxResourceHeapSize          = limits.maxResourceHeapSize;
    pHeap->minResourceHeapReservedRange = limits.resourceHeapReservedRange;
  }

  if (auto* pBuffer = findStruct<VkPhysicalDeviceDescriptorBufferPropertiesEXT>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT);
      pBuffer != nullptr) {
    pBuffer->maxResourceDescriptorBufferRange = limits.maxDescriptorBufferRange;
  }
}

} // namespace detail

/// @brief Adds the functions to the fake driver, including those of @ref descriptor and
///        @ref memory. Call it once, before a device is created.
inline void install() {
  using util::functionCast;

  // First, because some of them replace functions of the other headers
  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkCreateSampler", functionCast<PFN_vkVoidFunction>(&detail::createSampler)},
    {"vkDestroySampler", functionCast<PFN_vkVoidFunction>(&detail::destroySampler)},
    {"vkUpdateDescriptorSets", functionCast<PFN_vkVoidFunction>(&detail::updateDescriptorSets)},
    {"vkWriteSamplerDescriptorsEXT", functionCast<PFN_vkVoidFunction>(&detail::writeSamplerDescriptors)},
    {"vkRegisterCustomBorderColorEXT", functionCast<PFN_vkVoidFunction>(&detail::registerCustomBorderColor)},
    {"vkUnregisterCustomBorderColorEXT", functionCast<PFN_vkVoidFunction>(&detail::unregisterCustomBorderColor)},
    {"vkWriteResourceDescriptorsEXT", functionCast<PFN_vkVoidFunction>(&detail::writeResourceDescriptors)},
    {"vkGetDescriptorEXT", functionCast<PFN_vkVoidFunction>(&detail::getDescriptor)},
  }));
  // clang-format on

  descriptor::install();
  memory::install();
}

/// @brief Forgets everything, and gives the next device one mapped type of video memory
inline void reset() {
  state()                     = {};
  descriptor::state()         = {};
  descriptor_info::state()    = {};
  memory::state()             = {};

  memory::state().memoryTypes = {
   {
    .propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
    | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
    | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    .heapIndex     = 0U,
    },
   {
    .propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    .heapIndex     = 1U,
    },
  };
}

/// @brief Creates a backend device with the features and limits in @ref state
/// @param model The descriptor model it uses
[[nodiscard]] inline auto createDevice(Model model) -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kLocalHeap = 256U * memory::kMib;
  constexpr VkDeviceSize kHostHeap  = 128U * memory::kMib;

  Device                 device;
  descriptor::useModel(device, model, false);

  device.heaps = {
   {.size = kLocalHeap, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT},
   { .size = kHostHeap,                              .flags = 0U},
  };

  device.extensions.emplace_back(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
  device.extensions.emplace_back(VK_EXT_BORDER_COLOR_SWIZZLE_EXTENSION_NAME);
  device.extensions.emplace_back(VK_EXT_NON_SEAMLESS_CUBE_MAP_EXTENSION_NAME);

  device.adjustFeatures   = &detail::adjustFeatures;
  device.adjustProperties = &detail::adjustProperties;

  return memory::createDevice(device);
}

/// @returns Whether every object was destroyed exactly once and Vulkan was used correctly
[[nodiscard]] inline auto isClean() -> bool {
  const auto Destroyed = [](const auto& object) -> bool { return object->destroyCalls == 1; };

  return state().errors
         == 0
         && state().borderColors.empty()
         && dakt::ranges::all_of(state().samplers, Destroyed)
         && dakt::ranges::all_of(descriptor::state().setLayouts, Destroyed)
         && dakt::ranges::all_of(descriptor::state().pools, Destroyed)
         && memory::state().errors
         == 0U
         && memory::state().empty();
}

} // namespace test::fake::sampler

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_SAMPLER_HXX
