/// @file fake_vulkan_descriptor.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Descriptor and pipeline layout functions for the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_DESCRIPTOR_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_DESCRIPTOR_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <vector>

#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// Usage: call install() once before the first device is created, prepare the fake device with
// useModel(), and create the instance with descriptor_info::getInstanceProcAddr. Everything that
// was requested is then found in state(). Sizes and alignments of descriptors are set in
// descriptor_info::state().
namespace test::fake::descriptor {

/// @brief How a device passes descriptors to shaders
enum class Model : uint8t {
  kLegacy = 0U, ///< Descriptor pools and sets
  kBuffer = 1U, ///< @c VK_EXT_descriptor_buffer
  kHeap   = 2U, ///< @c VK_EXT_descriptor_heap
};

/// @brief A descriptor set layout. Its address is the Vulkan handle, as for all objects here.
struct SetLayout {
    VkDescriptorSetLayoutCreateFlags           flags = 0U;
    dakt::vector<VkDescriptorSetLayoutBinding> bindings;
    int                                        destroyCalls = 0;
};

/// @brief A descriptor update template
struct UpdateTemplate {
    VkDescriptorUpdateTemplateType type      = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    VkDescriptorSetLayout          setLayout = VK_NULL_HANDLE;
    dakt::vector<VkDescriptorUpdateTemplateEntry> entries;
    int                                           destroyCalls = 0;
};

/// @brief A pipeline layout
struct PipelineLayout {
    VkPipelineLayoutCreateFlags         flags = 0U;
    dakt::vector<VkDescriptorSetLayout> setLayouts;
    dakt::vector<VkPushConstantRange>   pushConstants;
    int                                 destroyCalls = 0;
};

/// @brief A descriptor pool
struct Pool {
    VkDescriptorPoolCreateFlags        flags   = 0U;
    uint32t                            maxSets = 0U;
    dakt::vector<VkDescriptorPoolSize> sizes;
    /// Sets allocated since the pool was created or last reset
    uint32t liveSets     = 0U;
    int     resetCalls   = 0;
    int     destroyCalls = 0;
};

/// @brief A descriptor set. Stays around when its pool is reset.
struct Set {
    Pool*                 pool   = nullptr;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
};

/// @brief Numbers of upcoming calls that fail, for each function that can. They count down.
struct Failures {
    int createSetLayout      = 0;
    int createUpdateTemplate = 0;
    int createPipelineLayout = 0;
    int createPool           = 0;
    int allocateSets         = 0;
};

/// @brief What the functions were asked to do, and how they behave
///
/// Objects are listed in the order of their creation, including destroyed ones.
struct State {
    dakt::vector<dakt::unique_ptr<SetLayout>>      setLayouts;
    dakt::vector<dakt::unique_ptr<UpdateTemplate>> updateTemplates;
    dakt::vector<dakt::unique_ptr<PipelineLayout>> pipelineLayouts;
    dakt::vector<dakt::unique_ptr<Pool>>           pools;
    dakt::vector<dakt::unique_ptr<Set>>            sets;

    Failures                                       failures;
    /// Sets that fit in a pool, if less than the pool was created for
    uint32t setsPerPool                 = ~0U;
    /// Reported by the next device that is created
    VkDeviceSize uniformBufferAlignment = 1U;
};

/// @returns The state of the one fake driver
inline auto state() -> State& {
  static State instance;
  return instance;
}

// Set layouts with descriptor buffers: a header, then one slot per descriptor in the order of the
// bindings. A slot is larger than any descriptor.
inline constexpr VkDeviceSize kBufferHeaderSize = 32U;
inline constexpr VkDeviceSize kBufferSlotSize   = 128U;

namespace detail {

/// @returns The Vulkan handle of a fake object
template <typename Handle, typename T> [[nodiscard]] auto handleOf(T& object) noexcept -> Handle {
  return static_cast<Handle>(static_cast<void*>(&object));
}

/// @returns The fake object behind a Vulkan handle
template <typename T, typename Handle> [[nodiscard]] auto objectOf(Handle handle) noexcept -> T& {
  return *static_cast<T*>(static_cast<void*>(handle));
}

/// @returns A copy of an array in a create info
template <typename T>
[[nodiscard]] auto copyArray(const T* data, uint32t count) -> dakt::vector<T> {
  const dakt::span Items(data, count);
  return dakt::vector<T>(Items.begin(), Items.end());
}

/// @returns Whether a call has to fail
[[nodiscard]] inline auto consumeFailure(int& failures) noexcept -> bool {
  if (failures == 0) {
    return false;
  }

  failures -= 1;
  return true;
}

VKAPI_ATTR inline auto VKAPI_CALL
createDescriptorSetLayout(VkDevice /*device*/,
                          const VkDescriptorSetLayoutCreateInfo* info,
                          const VkAllocationCallbacks* /*allocator*/,
                          VkDescriptorSetLayout* out) -> VkResult {
  if (consumeFailure(state().failures.createSetLayout)) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  SetLayout& layout = *state().setLayouts.emplace_back(dakt::make_unique<SetLayout>());
  layout.flags      = info->flags;
  layout.bindings   = copyArray(info->pBindings, info->bindingCount);

  *out              = handleOf<VkDescriptorSetLayout>(layout);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyDescriptorSetLayout(
  VkDevice /*device*/, VkDescriptorSetLayout layout, const VkAllocationCallbacks* /*allocator*/) {
  if (layout != VK_NULL_HANDLE) {
    objectOf<SetLayout>(layout).destroyCalls += 1;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL
createDescriptorUpdateTemplate(VkDevice /*device*/,
                               const VkDescriptorUpdateTemplateCreateInfo* info,
                               const VkAllocationCallbacks* /*allocator*/,
                               VkDescriptorUpdateTemplate* out) -> VkResult {
  if (consumeFailure(state().failures.createUpdateTemplate)) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  UpdateTemplate& object =
    *state().updateTemplates.emplace_back(dakt::make_unique<UpdateTemplate>());
  object.type      = info->templateType;
  object.setLayout = info->descriptorSetLayout;
  object.entries   = copyArray(info->pDescriptorUpdateEntries, info->descriptorUpdateEntryCount);

  *out             = handleOf<VkDescriptorUpdateTemplate>(object);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL
destroyDescriptorUpdateTemplate(VkDevice /*device*/,
                                VkDescriptorUpdateTemplate updateTemplate,
                                const VkAllocationCallbacks* /*allocator*/) {
  if (updateTemplate != VK_NULL_HANDLE) {
    objectOf<UpdateTemplate>(updateTemplate).destroyCalls += 1;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL createPipelineLayout(VkDevice /*device*/,
                                                       const VkPipelineLayoutCreateInfo* info,
                                                       const VkAllocationCallbacks* /*allocator*/,
                                                       VkPipelineLayout* out) -> VkResult {
  if (consumeFailure(state().failures.createPipelineLayout)) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  PipelineLayout& layout =
    *state().pipelineLayouts.emplace_back(dakt::make_unique<PipelineLayout>());
  layout.flags         = info->flags;
  layout.setLayouts    = copyArray(info->pSetLayouts, info->setLayoutCount);
  layout.pushConstants = copyArray(info->pPushConstantRanges, info->pushConstantRangeCount);

  *out                 = handleOf<VkPipelineLayout>(layout);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyPipelineLayout(
  VkDevice /*device*/, VkPipelineLayout layout, const VkAllocationCallbacks* /*allocator*/) {
  if (layout != VK_NULL_HANDLE) {
    objectOf<PipelineLayout>(layout).destroyCalls += 1;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL createDescriptorPool(VkDevice /*device*/,
                                                       const VkDescriptorPoolCreateInfo* info,
                                                       const VkAllocationCallbacks* /*allocator*/,
                                                       VkDescriptorPool* out) -> VkResult {
  if (consumeFailure(state().failures.createPool)) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  Pool& pool   = *state().pools.emplace_back(dakt::make_unique<Pool>());
  pool.flags   = info->flags;
  pool.maxSets = info->maxSets;
  pool.sizes   = copyArray(info->pPoolSizes, info->poolSizeCount);

  *out         = handleOf<VkDescriptorPool>(pool);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyDescriptorPool(
  VkDevice /*device*/, VkDescriptorPool pool, const VkAllocationCallbacks* /*allocator*/) {
  if (pool != VK_NULL_HANDLE) {
    objectOf<Pool>(pool).destroyCalls += 1;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL resetDescriptorPool(VkDevice /*device*/,
                                                      VkDescriptorPool handle,
                                                      VkDescriptorPoolResetFlags /*flags*/)
  -> VkResult {
  Pool& pool       = objectOf<Pool>(handle);
  pool.liveSets    = 0U;
  pool.resetCalls += 1;
  return VK_SUCCESS;
}

/// Allocates all requested sets or none
VKAPI_ATTR inline auto VKAPI_CALL allocateDescriptorSets(VkDevice /*device*/,
                                                         const VkDescriptorSetAllocateInfo* info,
                                                         VkDescriptorSet* out) -> VkResult {
  if (consumeFailure(state().failures.allocateSets)) {
    return VK_ERROR_FRAGMENTED_POOL;
  }

  Pool&         pool     = objectOf<Pool>(info->descriptorPool);
  const uint32t Capacity = dakt::min(pool.maxSets, state().setsPerPool);

  if (pool.liveSets + info->descriptorSetCount > Capacity) {
    return VK_ERROR_OUT_OF_POOL_MEMORY;
  }

  const dakt::span Layouts(info->pSetLayouts, info->descriptorSetCount);
  const dakt::span Target(out, info->descriptorSetCount);

  for (usize i = 0U; i < Layouts.size(); i++) {
    Set& set       = *state().sets.emplace_back(dakt::make_unique<Set>());
    set.pool       = &pool;
    set.layout     = Layouts[i];

    Target[i]      = handleOf<VkDescriptorSet>(set);
    pool.liveSets += 1U;
  }

  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL getDescriptorSetLayoutSize(VkDevice /*device*/,
                                                             VkDescriptorSetLayout layout,
                                                             VkDeviceSize*         out) {
  *out = kBufferHeaderSize;

  for (const VkDescriptorSetLayoutBinding& binding : objectOf<SetLayout>(layout).bindings) {
    *out += binding.descriptorCount * kBufferSlotSize;
  }
}

/// Bindings that the layout does not have are at offset 0, where there is never a descriptor
VKAPI_ATTR inline void VKAPI_CALL getDescriptorSetLayoutBindingOffset(VkDevice /*device*/,
                                                                      VkDescriptorSetLayout layout,
                                                                      uint32t               binding,
                                                                      VkDeviceSize*         out) {
  VkDeviceSize offset = kBufferHeaderSize;
  *out                = 0U;

  for (const VkDescriptorSetLayoutBinding& entry : objectOf<SetLayout>(layout).bindings) {
    if (entry.binding == binding) {
      *out = offset;
    }

    offset += entry.descriptorCount * kBufferSlotSize;
  }
}

/// @brief Turns on the descriptor model that the device has the extension for, and pipeline
///        libraries
inline void adjustFeatures(VkPhysicalDeviceFeatures2& features) {
  descriptor_info::detail::adjustFeatures(features);

  if (auto* pLibrary = findStruct<VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT);
      pLibrary != nullptr) {
    pLibrary->graphicsPipelineLibrary = VK_TRUE;
  }
}

/// @brief Reports the properties that go with the features
inline void adjustProperties(VkPhysicalDeviceProperties2& properties) {
  descriptor_info::detail::adjustProperties(properties);

  properties.properties.limits.minUniformBufferOffsetAlignment = state().uniformBufferAlignment;

  if (auto* pLibrary = findStruct<VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT>(
        properties.pNext,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT);
      pLibrary != nullptr) {
    pLibrary->graphicsPipelineLibraryIndependentInterpolationDecoration = VK_TRUE;
  }
}

} // namespace detail

/// @brief Makes a device use the given descriptor model
///
/// Adds the extension it needs, and replaces the device's adjustment functions. The driver of the
/// device has to be one that the backend uses descriptor heaps with, such as RADV or NVK.
/// @param device The device, not in use yet
/// @param model The descriptor model
/// @param pipelineLibraries Whether graphics pipeline libraries are supported
inline void useModel(Device& device, Model model, bool pipelineLibraries) {
  device.adjustFeatures   = &detail::adjustFeatures;
  device.adjustProperties = &detail::adjustProperties;

  if (model == Model::kBuffer) {
    device.extensions.emplace_back(VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME);
  } else if (model == Model::kHeap) {
    device.extensions.emplace_back(VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME);
  }

  if (pipelineLibraries) {
    device.extensions.emplace_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
    device.extensions.emplace_back(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
  }
}

/// @brief Adds the functions to the fake driver, including those of @ref descriptor_info. Call it
///        once, before a device is created.
inline void install() {
  using util::functionCast;

  descriptor_info::install();

  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkCreateDescriptorSetLayout", functionCast<PFN_vkVoidFunction>(&detail::createDescriptorSetLayout)},
    {"vkDestroyDescriptorSetLayout", functionCast<PFN_vkVoidFunction>(&detail::destroyDescriptorSetLayout)},
    {"vkCreateDescriptorUpdateTemplate", functionCast<PFN_vkVoidFunction>(&detail::createDescriptorUpdateTemplate)},
    {"vkDestroyDescriptorUpdateTemplate", functionCast<PFN_vkVoidFunction>(&detail::destroyDescriptorUpdateTemplate)},
    {"vkCreatePipelineLayout", functionCast<PFN_vkVoidFunction>(&detail::createPipelineLayout)},
    {"vkDestroyPipelineLayout", functionCast<PFN_vkVoidFunction>(&detail::destroyPipelineLayout)},
    {"vkCreateDescriptorPool", functionCast<PFN_vkVoidFunction>(&detail::createDescriptorPool)},
    {"vkDestroyDescriptorPool", functionCast<PFN_vkVoidFunction>(&detail::destroyDescriptorPool)},
    {"vkResetDescriptorPool", functionCast<PFN_vkVoidFunction>(&detail::resetDescriptorPool)},
    {"vkAllocateDescriptorSets", functionCast<PFN_vkVoidFunction>(&detail::allocateDescriptorSets)},
    {"vkGetDescriptorSetLayoutSizeEXT", functionCast<PFN_vkVoidFunction>(&detail::getDescriptorSetLayoutSize)},
    {"vkGetDescriptorSetLayoutBindingOffsetEXT", functionCast<PFN_vkVoidFunction>(&detail::getDescriptorSetLayoutBindingOffset)},
  }));
  // clang-format on
}

} // namespace test::fake::descriptor

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_DESCRIPTOR_HXX
