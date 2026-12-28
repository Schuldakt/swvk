/// @file fake_vulkan.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A fake Vulkan driver for tests that need an instance and devices
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <util/library.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::fake {

inline constexpr VkDeviceSize kGib = VkDeviceSize{1U} << 30U;

/// @brief A physical device of the fake driver
struct Device {
    dakt::string         name                       = "Fake GPU";
    VkPhysicalDeviceType type                       = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    uint32t              apiVersion                 = VK_API_VERSION_1_3;
    uint32t              vendorId                   = 0U;
    uint32t              deviceId                   = 0U;
    VkDriverId           driverId                   = VK_DRIVER_ID_MESA_RADV;
    dakt::string         driverName                 = "fake";
    uint32t              driverVersion              = 0U;
    /// Every byte of the device UUID
    uint8t uuidByte                                 = 0U;
    /// Whether the depth clip feature, which the backend requires, is reported
    bool depthClipEnable                            = true;
    /// Reported as the usage of every heap when the memory budget is queried
    VkDeviceSize                          heapUsage = 0U;

    dakt::vector<VkQueueFamilyProperties> queues    = {
     {
      .queueFlags                  = VK_QUEUE_GRAPHICS_BIT
                                     | VK_QUEUE_COMPUTE_BIT
                                     | VK_QUEUE_TRANSFER_BIT
                                     | VK_QUEUE_SPARSE_BINDING_BIT,
      .queueCount                  = 1U,
      .timestampValidBits          = 0U,
      .minImageTransferGranularity = {.width = 1U, .height = 1U, .depth = 1U},
      },
    };

    /// One memory type is reported per heap
    dakt::vector<VkMemoryHeap> heaps = {
     { .size = 8U * kGib, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT},
     {.size = 16U * kGib,                              .flags = 0U},
    };

    /// Everything the backend requires, and the memory budget
    dakt::vector<dakt::string> extensions = {
     VK_KHR_SWAPCHAIN_EXTENSION_NAME,
     VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME,
     VK_EXT_ROBUSTNESS_2_EXTENSION_NAME,
     VK_KHR_MAINTENANCE_5_EXTENSION_NAME,
     VK_KHR_MAINTENANCE_6_EXTENSION_NAME,
     VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME,
     VK_EXT_MEMORY_BUDGET_EXTENSION_NAME,
    };

    /// Change what is reported, after everything else has been filled in. Use @ref findStruct to
    /// get at the structure of an extension. @c nullptr changes nothing.
    void (*adjustProperties)(VkPhysicalDeviceProperties2& properties) = nullptr;
    void (*adjustFeatures)(VkPhysicalDeviceFeatures2& features)       = nullptr;
};

/// @brief A queue of a logical device. Its address is the Vulkan handle.
struct Queue {
    uint32t family   = 0U;
    uint32t index    = 0U;
    float   priority = 0.0F;
};

/// @brief A buffer or a memory object of the built-in functions. Its address is the Vulkan handle.
struct Allocation {
    /// Host memory comes in cache lines, which have the alignment that Vulkan guarantees
    struct CacheLine {
        static constexpr usize kSize                        = 64U;
        alignas(kSize) dakt::array<dakt::byte, kSize> bytes = {};
    };

    VkDeviceSize size = 0U;
    /// Only memory has this, and only once it is mapped
    dakt::vector<CacheLine> mapped;
};

/// @brief A logical device: what it was created with, and what it was asked to do
///
/// State of the device-level functions goes here. The object stays around after the Vulkan
/// device is destroyed, so that a test can still look at it.
struct LogicalDevice {
    /// Physical device it was created for
    Device*                    physicalDevice = nullptr;
    dakt::vector<dakt::string> enabledExtensions;
    /// Core features, and the types of the structures in the @c pNext chain of the create info
    VkPhysicalDeviceFeatures      enabledFeatures = {};
    dakt::vector<VkStructureType> featureChain;
    /// Every queue of the queue create infos, in their order. Not changed after creation.
    dakt::vector<Queue> queues;

    /// Buffers and memory of the built-in functions that are alive. Always empty in a test that
    /// installs `fake_vulkan_memory.hxx`, which has functions and lists of its own.
    dakt::vector<dakt::unique_ptr<Allocation>> allocations;

    /// Returned by @c vkDeviceWaitIdle
    VkResult waitIdleResult = VK_SUCCESS;
    int      waitIdleCalls  = 0;
    int      destroyCalls   = 0;
};

/// @brief A Vulkan function name and its fake implementation
using FunctionEntry = dakt::pair<dakt::string_view, PFN_vkVoidFunction>;

/// @brief The fake driver: what it reports, and what it was asked to do
struct Driver {
    /// Devices must not be added or removed while an instance exists
    dakt::vector<Device>       devices;
    dakt::vector<dakt::string> instanceExtensions = {VK_KHR_SURFACE_EXTENSION_NAME};

    uint32t                    applicationVersion = 0U;
    dakt::string               engineName;
    dakt::vector<dakt::string> enabledInstanceExtensions;
    int                        instancesCreated   = 0;
    int                        instancesDestroyed = 0;

    /// Every logical device that was created, in order, including destroyed ones
    dakt::vector<dakt::unique_ptr<LogicalDevice>> logicalDevices;
    /// Calls to @c vkCreateDevice, including failed ones
    int deviceCreateCalls    = 0;
    /// Number of upcoming calls to @c vkCreateDevice that fail. Counts down to zero.
    int deviceCreateFailures = 0;

    /// Device-level functions that other headers added with @ref addDeviceFunctions. Looked up
    /// before the built-in ones.
    dakt::vector<FunctionEntry> extraDeviceFunctions;
};

/// @returns The one fake driver of the test
inline auto driver() -> Driver& {
  static Driver instance;
  return instance;
}

/// @returns The handle the fake driver uses for @p device
[[nodiscard]] inline auto toHandle(Device& device) noexcept -> VkPhysicalDevice {
  return static_cast<VkPhysicalDevice>(static_cast<void*>(&device));
}

/// @returns The handle the fake driver uses for @p device
[[nodiscard]] inline auto toHandle(LogicalDevice& device) noexcept -> VkDevice {
  return static_cast<VkDevice>(static_cast<void*>(&device));
}

/// @returns The handle the fake driver uses for @p queue
[[nodiscard]] inline auto toHandle(Queue& queue) noexcept -> VkQueue {
  return static_cast<VkQueue>(static_cast<void*>(&queue));
}

/// @brief Finds a structure in a @c pNext chain
/// @tparam T The structure that @p sType stands for
/// @returns The structure, or @c nullptr if the chain has none of that type
template <typename T>
[[nodiscard]] auto findStruct(void* pNext, VkStructureType sType) noexcept -> T* {
  return static_cast<T*>(vk::scanChain(pNext, sType));
}

namespace detail {

constexpr uint32t               kMaxPushConstantsSize = 256U;
constexpr uint32t               kMaxImageSize         = 4'096U;
constexpr uint32t               kMaxMipLevels         = 13U;
constexpr uint32t               kMaxArrayLayers       = 256U;
constexpr uint32t               kSubgroupSize         = 32U;
constexpr VkDeviceSize          kBudgetDivisor        = 2U;

constexpr VkMemoryPropertyFlags kLocalMemoryFlags     = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kHostMemoryFlags =
  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

[[nodiscard]] inline auto fromHandle(VkPhysicalDevice handle) noexcept -> Device& {
  return *static_cast<Device*>(static_cast<void*>(handle));
}

[[nodiscard]] inline auto fromHandle(VkDevice handle) noexcept -> LogicalDevice& {
  return *static_cast<LogicalDevice*>(static_cast<void*>(handle));
}

/// @returns The structure of a @c pNext chain as its real type
template <typename T> [[nodiscard]] auto as(VkBaseOutStructure& base) noexcept -> T& {
  return *static_cast<T*>(static_cast<void*>(&base));
}

/// @returns A feature structure with every flag set. Type and chain pointer are garbage.
template <typename T> [[nodiscard]] auto allTrue() noexcept -> T {
  dakt::array<VkBool32, sizeof(T) / sizeof(VkBool32)> flags = {};
  flags.fill(VK_TRUE);
  return dakt::bit_cast<T>(flags);
}

/// @brief Sets every flag of a chained feature structure
template <typename T> void enableAll(VkBaseOutStructure& base) noexcept {
  T value     = allTrue<T>();
  value.sType = base.sType;
  value.pNext = base.pNext;
  as<T>(base) = value;
}

/// @brief The Vulkan way of returning a list: count only, or as many items as fit
template <typename Out, typename Items, typename Fn>
auto enumerate(const Items& items, uint32t* count, Out* out, const Fn& convert) -> VkResult {
  const auto Available = static_cast<uint32t>(items.size());

  if (out == nullptr) {
    *count = Available;
    return VK_SUCCESS;
  }

  const uint32t    Written = dakt::min(*count, Available);
  const dakt::span Target(out, Written);

  for (uint32t i = 0U; i < Written; i++) {
    Target[i] = convert(items[i]);
  }

  *count = Written;
  return Written < Available ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL enumerateInstanceExtensionProperties(
  const char* /*layerName*/, uint32t* count, VkExtensionProperties* properties) -> VkResult {
  return enumerate(driver().instanceExtensions,
                   count,
                   properties,
                   [](const dakt::string& name) -> VkExtensionProperties {
                     VkExtensionProperties result = vk::makeExtension(name);
                     result.specVersion           = 1U;
                     return result;
                   });
}

VKAPI_ATTR inline auto VKAPI_CALL enumerateInstanceLayerProperties(uint32t* count,
                                                                   VkLayerProperties* /*layers*/)
  -> VkResult {
  *count = 0U;
  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL createInstance(const VkInstanceCreateInfo* info,
                                                 const VkAllocationCallbacks* /*allocator*/,
                                                 VkInstance* instance) -> VkResult {
  Driver& fake = driver();

  // Keeps devices away from the shader cache of the user. A test of the cache sets the variable,
  // and SWVK_SHADER_CACHE_PATH, before it creates the instance.
  if (::GetEnvironmentVariableA("SWVK_SHADER_CACHE", nullptr, 0U) == 0U) {
    ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", "0");
  }

  fake.instancesCreated   += 1;
  fake.applicationVersion  = info->pApplicationInfo->applicationVersion;
  fake.engineName          = info->pApplicationInfo->pEngineName;

  fake.enabledInstanceExtensions.clear();

  for (const char* szName :
       dakt::span(info->ppEnabledExtensionNames, info->enabledExtensionCount)) {
    fake.enabledInstanceExtensions.emplace_back(szName);
  }

  *instance = static_cast<VkInstance>(static_cast<void*>(&fake));
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyInstance(VkInstance /*instance*/,
                                                  const VkAllocationCallbacks* /*allocator*/) {
  driver().instancesDestroyed += 1;
}

VKAPI_ATTR inline auto VKAPI_CALL enumeratePhysicalDevices(VkInstance /*instance*/,
                                                           uint32t*          count,
                                                           VkPhysicalDevice* devices) -> VkResult {
  Driver&    fake      = driver();
  const auto Available = static_cast<uint32t>(fake.devices.size());

  if (devices == nullptr) {
    *count = Available;
    return VK_SUCCESS;
  }

  const uint32t    Written = dakt::min(*count, Available);
  const dakt::span Target(devices, Written);

  for (uint32t i = 0U; i < Written; i++) {
    Target[i] = toHandle(fake.devices[i]);
  }

  *count = Written;
  return Written < Available ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL getPhysicalDeviceProperties(VkPhysicalDevice            handle,
                                                              VkPhysicalDeviceProperties* out) {
  const Device& device = fromHandle(handle);

  *out                 = {};
  out->apiVersion      = device.apiVersion;
  out->driverVersion   = device.driverVersion;
  out->vendorID        = device.vendorId;
  out->deviceID        = device.deviceId;
  out->deviceType      = device.type;
  str::strlcpy(dakt::span(out->deviceName), device.name);
  out->limits.maxPushConstantsSize = kMaxPushConstantsSize;
}

VKAPI_ATTR inline void VKAPI_CALL getPhysicalDeviceProperties2(VkPhysicalDevice             handle,
                                                               VkPhysicalDeviceProperties2* out) {
  const Device& device = fromHandle(handle);

  getPhysicalDeviceProperties(handle, &out->properties);

  for (auto* pItem = static_cast<VkBaseOutStructure*>(out->pNext); pItem != nullptr;
       pItem       = pItem->pNext) {
    switch (pItem->sType) {
      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES:
        {
          auto& vk11 = as<VkPhysicalDeviceVulkan11Properties>(*pItem);
          dakt::ranges::fill(vk11.deviceUUID, device.uuidByte);
          vk11.deviceLUIDValid = VK_FALSE;
        }
        break;

      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES:
        {
          auto& vk12    = as<VkPhysicalDeviceVulkan12Properties>(*pItem);
          vk12.driverID = device.driverId;
          str::strlcpy(dakt::span(vk12.driverName), device.driverName);
        }
        break;

      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES:
        as<VkPhysicalDeviceVulkan13Properties>(*pItem).minSubgroupSize = kSubgroupSize;
        break;

      default: break;
    }
  }

  if (device.adjustProperties != nullptr) {
    device.adjustProperties(*out);
  }
}

VKAPI_ATTR inline void VKAPI_CALL getPhysicalDeviceFeatures2(VkPhysicalDevice           handle,
                                                             VkPhysicalDeviceFeatures2* out) {
  const Device& device = fromHandle(handle);

  out->features        = allTrue<VkPhysicalDeviceFeatures>();

  for (auto* pItem = static_cast<VkBaseOutStructure*>(out->pNext); pItem != nullptr;
       pItem       = pItem->pNext) {
    switch (pItem->sType) {
      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES:
        enableAll<VkPhysicalDeviceVulkan11Features>(*pItem);
        break;
      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES:
        enableAll<VkPhysicalDeviceVulkan12Features>(*pItem);
        break;
      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES:
        enableAll<VkPhysicalDeviceVulkan13Features>(*pItem);
        break;
      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT:
        enableAll<VkPhysicalDeviceRobustness2FeaturesEXT>(*pItem);
        break;
      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR:
        enableAll<VkPhysicalDeviceMaintenance5FeaturesKHR>(*pItem);
        break;
      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES_KHR:
        enableAll<VkPhysicalDeviceMaintenance6FeaturesKHR>(*pItem);
        break;
      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT:
        if (device.depthClipEnable) {
          enableAll<VkPhysicalDeviceDepthClipEnableFeaturesEXT>(*pItem);
        }
        break;
      default: break;
    }
  }

  if (device.adjustFeatures != nullptr) {
    device.adjustFeatures(*out);
  }
}

VKAPI_ATTR inline void VKAPI_CALL getPhysicalDeviceQueueFamilyProperties2(
  VkPhysicalDevice handle, uint32t* count, VkQueueFamilyProperties2* out) {
  const Device& device = fromHandle(handle);

  if (out == nullptr) {
    *count = static_cast<uint32t>(device.queues.size());
    return;
  }

  const uint32t    Written = dakt::min(*count, static_cast<uint32t>(device.queues.size()));
  const dakt::span Target(out, Written);

  for (uint32t i = 0U; i < Written; i++) {
    Target[i].queueFamilyProperties = device.queues[i];
  }

  *count = Written;
}

VKAPI_ATTR inline void VKAPI_CALL getPhysicalDeviceMemoryProperties2(
  VkPhysicalDevice handle, VkPhysicalDeviceMemoryProperties2* out) {
  const Device&                     device = fromHandle(handle);

  VkPhysicalDeviceMemoryProperties& memory = out->memoryProperties;
  memory.memoryHeapCount                   = static_cast<uint32t>(device.heaps.size());
  memory.memoryTypeCount                   = memory.memoryHeapCount;

  const dakt::span Heaps(memory.memoryHeaps);
  const dakt::span Types(memory.memoryTypes);

  for (uint32t i = 0U; i < memory.memoryHeapCount; i++) {
    const bool bLocal = (device.heaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U;

    Heaps[i]          = device.heaps[i];
    Types[i]          = {
     .propertyFlags = bLocal ? kLocalMemoryFlags : kHostMemoryFlags,
     .heapIndex     = i,
    };
  }

  for (auto* pItem = static_cast<VkBaseOutStructure*>(out->pNext); pItem != nullptr;
       pItem       = pItem->pNext) {
    if (pItem->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT) {
      continue;
    }

    auto&            budget = as<VkPhysicalDeviceMemoryBudgetPropertiesEXT>(*pItem);
    const dakt::span Budgets(budget.heapBudget);
    const dakt::span Usages(budget.heapUsage);

    for (uint32t i = 0U; i < memory.memoryHeapCount; i++) {
      Budgets[i] = device.heaps[i].size / kBudgetDivisor;
      Usages[i]  = device.heapUsage;
    }
  }
}

VKAPI_ATTR inline auto VKAPI_CALL
enumerateDeviceExtensionProperties(VkPhysicalDevice handle,
                                   const char* /*layerName*/,
                                   uint32t*               count,
                                   VkExtensionProperties* properties) -> VkResult {
  return enumerate(fromHandle(handle).extensions,
                   count,
                   properties,
                   [](const dakt::string& name) -> VkExtensionProperties {
                     // A version that passes every minimum version check
                     VkExtensionProperties result = vk::makeExtension(name);
                     result.specVersion           = 4U;
                     return result;
                   });
}

VKAPI_ATTR inline void VKAPI_CALL getPhysicalDeviceFormatProperties2(VkPhysicalDevice /*handle*/,
                                                                     VkFormat             format,
                                                                     VkFormatProperties2* out) {
  for (auto* pItem = static_cast<VkBaseOutStructure*>(out->pNext); pItem != nullptr;
       pItem       = pItem->pNext) {
    if (pItem->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
      // Only color formats can be sampled, so that callers can tell formats apart
      auto& properties                 = as<VkFormatProperties3>(*pItem);
      properties.optimalTilingFeatures = format == VK_FORMAT_R8G8B8A8_UNORM
                                           ? VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT
                                           : VkFormatFeatureFlags2{0U};
      properties.linearTilingFeatures  = 0U;
      properties.bufferFeatures        = VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT;
    }
  }
}

VKAPI_ATTR inline auto VKAPI_CALL
getPhysicalDeviceImageFormatProperties2(VkPhysicalDevice /*handle*/,
                                        const VkPhysicalDeviceImageFormatInfo2* info,
                                        VkImageFormatProperties2*               out) -> VkResult {
  if (info->format == VK_FORMAT_UNDEFINED) {
    return VK_ERROR_FORMAT_NOT_SUPPORTED;
  }

  out->imageFormatProperties = {
   .maxExtent       = {.width = kMaxImageSize, .height = kMaxImageSize, .depth = 1U},
   .maxMipLevels    = kMaxMipLevels,
   .maxArrayLayers  = kMaxArrayLayers,
   .sampleCounts    = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT,
   .maxResourceSize = kGib,
  };

  for (auto* pItem = static_cast<VkBaseOutStructure*>(out->pNext); pItem != nullptr;
       pItem       = pItem->pNext) {
    if (pItem->sType == VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES) {
      as<VkExternalImageFormatProperties>(*pItem).externalMemoryProperties.externalMemoryFeatures =
        VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
    }
  }

  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL createDevice(VkPhysicalDevice          handle,
                                               const VkDeviceCreateInfo* info,
                                               const VkAllocationCallbacks* /*allocator*/,
                                               VkDevice* out) -> VkResult {
  Driver& fake            = driver();
  fake.deviceCreateCalls += 1;

  if (fake.deviceCreateFailures > 0) {
    fake.deviceCreateFailures -= 1;
    return VK_ERROR_INITIALIZATION_FAILED;
  }

  LogicalDevice& device = *fake.logicalDevices.emplace_back(dakt::make_unique<LogicalDevice>());
  device.physicalDevice = &fromHandle(handle);

  for (const char* szName :
       dakt::span(info->ppEnabledExtensionNames, info->enabledExtensionCount)) {
    device.enabledExtensions.emplace_back(szName);
  }

  if (info->pEnabledFeatures != nullptr) {
    device.enabledFeatures = *info->pEnabledFeatures;
  }

  vk::iterChain(info->pNext, [&device](const VkBaseInStructure* item) -> void {
    device.featureChain.push_back(item->sType);
  });

  for (const VkDeviceQueueCreateInfo& queueInfo :
       dakt::span(info->pQueueCreateInfos, info->queueCreateInfoCount)) {
    const dakt::span Priorities(queueInfo.pQueuePriorities, queueInfo.queueCount);

    for (uint32t i = 0U; i < queueInfo.queueCount; i++) {
      device.queues.push_back(
        {.family = queueInfo.queueFamilyIndex, .index = i, .priority = Priorities[i]});
    }
  }

  *out = toHandle(device);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyDevice(VkDevice handle,
                                                const VkAllocationCallbacks* /*allocator*/) {
  fromHandle(handle).destroyCalls += 1;
}

VKAPI_ATTR inline void VKAPI_CALL getDeviceQueue(VkDevice handle,
                                                 uint32t  family,
                                                 uint32t  index,
                                                 VkQueue* out) {
  *out = VK_NULL_HANDLE;

  for (Queue& queue : fromHandle(handle).queues) {
    if (queue.family == family && queue.index == index) {
      *out = toHandle(queue);
    }
  }
}

VKAPI_ATTR inline auto VKAPI_CALL deviceWaitIdle(VkDevice handle) -> VkResult {
  LogicalDevice& device  = fromHandle(handle);
  device.waitIdleCalls  += 1;
  return device.waitIdleResult;
}

// Defaults: everything that creating and destroying a device needs, whichever subsystem asks for
// it. They always succeed and record nothing, so that a test that is not about them gets a working
// device in every descriptor model. The headers of an area (`fake_vulkan_memory.hxx`,
// `fake_vulkan_sampler.hxx`, `fake_vulkan_sync.hxx`, ...) replace them with functions that can be
// steered and looked at.
//
// Functions that belong together have to be replaced together: a handle that one of these returns
// means nothing to the functions of another header, and the other way round.

/// @returns Requirements that any memory type meets
[[nodiscard]] inline auto defaultRequirements(VkDeviceSize size) noexcept -> VkMemoryRequirements {
  constexpr VkDeviceSize kBufferAlignment = 256U;
  return {.size = size, .alignment = kBufferAlignment, .memoryTypeBits = ~0U};
}

/// @returns The handle of every object that a default function creates without keeping anything
template <typename Handle> [[nodiscard]] auto defaultHandle() noexcept -> Handle {
  static char object = '\0';
  return static_cast<Handle>(static_cast<void*>(&object));
}

template <typename Handle> [[nodiscard]] auto allocationOf(Handle handle) noexcept -> Allocation& {
  return *static_cast<Allocation*>(static_cast<void*>(handle));
}

/// @brief Creates a buffer or a memory object
template <typename Handle>
[[nodiscard]] auto addAllocation(VkDevice device, VkDeviceSize size) -> Handle {
  auto& object = fromHandle(device).allocations.emplace_back(dakt::make_unique<Allocation>());
  object->size = size;
  return static_cast<Handle>(static_cast<void*>(object.get()));
}

/// @brief Destroys a buffer or a memory object. The handle may be null.
template <typename Handle> void removeAllocation(VkDevice device, Handle handle) {
  const void* pHandle = handle;
  dakt::erase_if(fromHandle(device).allocations,
                 [pHandle](const auto& object) -> bool { return object.get() == pHandle; });
}

/// @brief Answers for a buffer that does not exist yet
VKAPI_ATTR inline void VKAPI_CALL getDeviceBufferMemoryRequirements(
  VkDevice /*device*/, const VkDeviceBufferMemoryRequirements* info, VkMemoryRequirements2* out) {
  out->memoryRequirements = defaultRequirements(info->pCreateInfo->size);
}

VKAPI_ATTR inline auto VKAPI_CALL createBuffer(VkDevice                  device,
                                               const VkBufferCreateInfo* info,
                                               const VkAllocationCallbacks* /*allocator*/,
                                               VkBuffer* out) -> VkResult {
  *out = addAllocation<VkBuffer>(device, info->size);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyBuffer(VkDevice device,
                                                VkBuffer buffer,
                                                const VkAllocationCallbacks* /*allocator*/) {
  removeAllocation(device, buffer);
}

VKAPI_ATTR inline void VKAPI_CALL getBufferMemoryRequirements2(
  VkDevice /*device*/, const VkBufferMemoryRequirementsInfo2* info, VkMemoryRequirements2* out) {
  out->memoryRequirements = defaultRequirements(allocationOf(info->buffer).size);
}

VKAPI_ATTR inline auto VKAPI_CALL bindBufferMemory(VkDevice /*device*/,
                                                   VkBuffer /*buffer*/,
                                                   VkDeviceMemory /*memory*/,
                                                   VkDeviceSize /*offset*/) -> VkResult {
  return VK_SUCCESS;
}

/// All buffers have the same address
VKAPI_ATTR inline auto VKAPI_CALL getBufferDeviceAddress(VkDevice /*device*/,
                                                         const VkBufferDeviceAddressInfo* /*info*/)
  -> VkDeviceAddress {
  return kGib;
}

VKAPI_ATTR inline auto VKAPI_CALL allocateMemory(VkDevice                    device,
                                                 const VkMemoryAllocateInfo* info,
                                                 const VkAllocationCallbacks* /*allocator*/,
                                                 VkDeviceMemory* out) -> VkResult {
  *out = addAllocation<VkDeviceMemory>(device, info->allocationSize);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL freeMemory(VkDevice       device,
                                             VkDeviceMemory memory,
                                             const VkAllocationCallbacks* /*allocator*/) {
  removeAllocation(device, memory);
}

VKAPI_ATTR inline auto VKAPI_CALL mapMemory(VkDevice /*device*/,
                                            VkDeviceMemory handle,
                                            VkDeviceSize /*offset*/,
                                            VkDeviceSize /*size*/,
                                            VkMemoryMapFlags /*flags*/,
                                            void** out) -> VkResult {
  using CacheLine    = Allocation::CacheLine;

  Allocation& memory = allocationOf(handle);
  memory.mapped.resize((memory.size + CacheLine::kSize - 1U) / CacheLine::kSize);

  *out = memory.mapped.data();
  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL createSampler(VkDevice /*device*/,
                                                const VkSamplerCreateInfo* /*info*/,
                                                const VkAllocationCallbacks* /*allocator*/,
                                                VkSampler* out) -> VkResult {
  *out = defaultHandle<VkSampler>();
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroySampler(VkDevice /*device*/,
                                                 VkSampler /*sampler*/,
                                                 const VkAllocationCallbacks* /*allocator*/) {
}

/// For the timeline semaphores of the submission queue
VKAPI_ATTR inline auto VKAPI_CALL createSemaphore(VkDevice /*device*/,
                                                  const VkSemaphoreCreateInfo* /*info*/,
                                                  const VkAllocationCallbacks* /*allocator*/,
                                                  VkSemaphore* out) -> VkResult {
  *out = defaultHandle<VkSemaphore>();
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroySemaphore(VkDevice /*device*/,
                                                   VkSemaphore /*semaphore*/,
                                                   const VkAllocationCallbacks* /*allocator*/) {
}

VKAPI_ATTR inline auto VKAPI_CALL
createDescriptorSetLayout(VkDevice /*device*/,
                          const VkDescriptorSetLayoutCreateInfo* /*info*/,
                          const VkAllocationCallbacks* /*allocator*/,
                          VkDescriptorSetLayout* out) -> VkResult {
  *out = defaultHandle<VkDescriptorSetLayout>();
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL
destroyDescriptorSetLayout(VkDevice /*device*/,
                           VkDescriptorSetLayout /*layout*/,
                           const VkAllocationCallbacks* /*allocator*/) {
}

/// Large enough for the sampler pool with descriptors of any size that Vulkan allows
VKAPI_ATTR inline void VKAPI_CALL getDescriptorSetLayoutSize(VkDevice /*device*/,
                                                             VkDescriptorSetLayout /*layout*/,
                                                             VkDeviceSize* out) {
  constexpr VkDeviceSize kSamplerCount      = 2'048U;
  constexpr VkDeviceSize kMaxDescriptorSize = 256U;

  *out                                      = kSamplerCount * kMaxDescriptorSize;
}

VKAPI_ATTR inline void VKAPI_CALL getDescriptorSetLayoutBindingOffset(
  VkDevice /*device*/, VkDescriptorSetLayout /*layout*/, uint32t /*binding*/, VkDeviceSize* out) {
  *out = 0U;
}

VKAPI_ATTR inline auto VKAPI_CALL createDescriptorPool(VkDevice /*device*/,
                                                       const VkDescriptorPoolCreateInfo* /*info*/,
                                                       const VkAllocationCallbacks* /*allocator*/,
                                                       VkDescriptorPool* out) -> VkResult {
  *out = defaultHandle<VkDescriptorPool>();
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyDescriptorPool(
  VkDevice /*device*/, VkDescriptorPool /*pool*/, const VkAllocationCallbacks* /*allocator*/) {
}

VKAPI_ATTR inline auto VKAPI_CALL allocateDescriptorSets(VkDevice /*device*/,
                                                         const VkDescriptorSetAllocateInfo* info,
                                                         VkDescriptorSet* out) -> VkResult {
  dakt::ranges::fill(dakt::span(out, info->descriptorSetCount), defaultHandle<VkDescriptorSet>());
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL updateDescriptorSets(VkDevice /*device*/,
                                                       uint32t /*writeCount*/,
                                                       const VkWriteDescriptorSet* /*writes*/,
                                                       uint32t /*copyCount*/,
                                                       const VkCopyDescriptorSet* /*copies*/) {
}

VKAPI_ATTR inline auto VKAPI_CALL
writeSamplerDescriptors(VkDevice /*device*/,
                        uint32t /*count*/,
                        const VkSamplerCreateInfo* /*infos*/,
                        const VkHostAddressRangeEXT* /*descriptors*/) -> VkResult {
  return VK_SUCCESS;
}

/// @returns The function called @p name, or @c nullptr if the table has none
[[nodiscard]] inline auto findFunction(dakt::span<const FunctionEntry> functions,
                                       dakt::string_view name) noexcept -> PFN_vkVoidFunction {
  for (const auto& [Name, Function] : functions) {
    if (Name == name) {
      return Function;
    }
  }

  return nullptr;
}

/// @brief Device-level entry point. Functions it does not implement are @c nullptr.
///
/// To add a device-level function, implement it above and add it to the table.
VKAPI_ATTR inline auto VKAPI_CALL getDeviceProcAddr(VkDevice /*device*/, const char* name)
  -> PFN_vkVoidFunction {
  using util::functionCast;

  // clang-format off
  static const auto kFunctions = dakt::to_array<FunctionEntry>({
    {"vkDestroyDevice", functionCast<PFN_vkVoidFunction>(&destroyDevice)},
    {"vkGetDeviceQueue", functionCast<PFN_vkVoidFunction>(&getDeviceQueue)},
    {"vkDeviceWaitIdle", functionCast<PFN_vkVoidFunction>(&deviceWaitIdle)},
    {"vkGetDeviceBufferMemoryRequirements", functionCast<PFN_vkVoidFunction>(&getDeviceBufferMemoryRequirements)},
    {"vkCreateBuffer", functionCast<PFN_vkVoidFunction>(&createBuffer)},
    {"vkDestroyBuffer", functionCast<PFN_vkVoidFunction>(&destroyBuffer)},
    {"vkGetBufferMemoryRequirements2", functionCast<PFN_vkVoidFunction>(&getBufferMemoryRequirements2)},
    {"vkBindBufferMemory", functionCast<PFN_vkVoidFunction>(&bindBufferMemory)},
    {"vkGetBufferDeviceAddress", functionCast<PFN_vkVoidFunction>(&getBufferDeviceAddress)},
    {"vkAllocateMemory", functionCast<PFN_vkVoidFunction>(&allocateMemory)},
    {"vkFreeMemory", functionCast<PFN_vkVoidFunction>(&freeMemory)},
    {"vkMapMemory", functionCast<PFN_vkVoidFunction>(&mapMemory)},
    {"vkCreateSampler", functionCast<PFN_vkVoidFunction>(&createSampler)},
    {"vkDestroySampler", functionCast<PFN_vkVoidFunction>(&destroySampler)},
    {"vkCreateSemaphore", functionCast<PFN_vkVoidFunction>(&createSemaphore)},
    {"vkDestroySemaphore", functionCast<PFN_vkVoidFunction>(&destroySemaphore)},
    {"vkCreateDescriptorSetLayout", functionCast<PFN_vkVoidFunction>(&createDescriptorSetLayout)},
    {"vkDestroyDescriptorSetLayout", functionCast<PFN_vkVoidFunction>(&destroyDescriptorSetLayout)},
    {"vkGetDescriptorSetLayoutSizeEXT", functionCast<PFN_vkVoidFunction>(&getDescriptorSetLayoutSize)},
    {"vkGetDescriptorSetLayoutBindingOffsetEXT", functionCast<PFN_vkVoidFunction>(&getDescriptorSetLayoutBindingOffset)},
    {"vkCreateDescriptorPool", functionCast<PFN_vkVoidFunction>(&createDescriptorPool)},
    {"vkDestroyDescriptorPool", functionCast<PFN_vkVoidFunction>(&destroyDescriptorPool)},
    {"vkAllocateDescriptorSets", functionCast<PFN_vkVoidFunction>(&allocateDescriptorSets)},
    {"vkUpdateDescriptorSets", functionCast<PFN_vkVoidFunction>(&updateDescriptorSets)},
    {"vkWriteSamplerDescriptorsEXT", functionCast<PFN_vkVoidFunction>(&writeSamplerDescriptors)},
  });
  // clang-format on

  // Functions that another header added come first, so that it can replace a built-in one
  const bool bAdded = findFunction(driver().extraDeviceFunctions, name) != nullptr;
  return findFunction(bAdded ? dakt::span<const FunctionEntry>(driver().extraDeviceFunctions)
                             : dakt::span<const FunctionEntry>(kFunctions),
                      name);
}

} // namespace detail

/// @brief Adds device-level functions to the fake driver
///
/// A fake for one area of Vulkan (memory, descriptors, ...) lives in its own header
/// `tests/support/fake_vulkan_<area>.hxx`, keeps its own state, and provides an @c install
/// function that calls this. A test calls that before it creates a device: the device loads its
/// functions once, when it is created.
/// @param functions Names and implementations. The names have to stay valid.
inline void addDeviceFunctions(dakt::span<const FunctionEntry> functions) {
  Driver& fake = driver();
  fake.extraDeviceFunctions.insert(
    fake.extraDeviceFunctions.end(), functions.begin(), functions.end());
}

/// @brief Entry point of the fake driver. Functions it does not implement are @c nullptr.
VKAPI_ATTR inline auto VKAPI_CALL getInstanceProcAddr(VkInstance /*instance*/, const char* name)
  -> PFN_vkVoidFunction {
  using util::functionCast;

  // clang-format off
  static const auto kFunctions = dakt::to_array<FunctionEntry>({
    {"vkEnumerateInstanceExtensionProperties", functionCast<PFN_vkVoidFunction>(&detail::enumerateInstanceExtensionProperties)},
    {"vkEnumerateInstanceLayerProperties", functionCast<PFN_vkVoidFunction>(&detail::enumerateInstanceLayerProperties)},
    {"vkCreateInstance", functionCast<PFN_vkVoidFunction>(&detail::createInstance)},
    {"vkDestroyInstance", functionCast<PFN_vkVoidFunction>(&detail::destroyInstance)},
    {"vkEnumeratePhysicalDevices", functionCast<PFN_vkVoidFunction>(&detail::enumeratePhysicalDevices)},
    {"vkGetPhysicalDeviceProperties", functionCast<PFN_vkVoidFunction>(&detail::getPhysicalDeviceProperties)},
    {"vkGetPhysicalDeviceProperties2", functionCast<PFN_vkVoidFunction>(&detail::getPhysicalDeviceProperties2)},
    {"vkGetPhysicalDeviceFeatures2", functionCast<PFN_vkVoidFunction>(&detail::getPhysicalDeviceFeatures2)},
    {"vkGetPhysicalDeviceQueueFamilyProperties2", functionCast<PFN_vkVoidFunction>(&detail::getPhysicalDeviceQueueFamilyProperties2)},
    {"vkGetPhysicalDeviceMemoryProperties2", functionCast<PFN_vkVoidFunction>(&detail::getPhysicalDeviceMemoryProperties2)},
    {"vkEnumerateDeviceExtensionProperties", functionCast<PFN_vkVoidFunction>(&detail::enumerateDeviceExtensionProperties)},
    {"vkGetPhysicalDeviceFormatProperties2", functionCast<PFN_vkVoidFunction>(&detail::getPhysicalDeviceFormatProperties2)},
    {"vkGetPhysicalDeviceImageFormatProperties2", functionCast<PFN_vkVoidFunction>(&detail::getPhysicalDeviceImageFormatProperties2)},
    {"vkCreateDevice", functionCast<PFN_vkVoidFunction>(&detail::createDevice)},
    {"vkGetDeviceProcAddr", functionCast<PFN_vkVoidFunction>(&detail::getDeviceProcAddr)},
  });
  // clang-format on

  return detail::findFunction(kFunctions, name);
}

} // namespace test::fake

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_HXX
