/// @file adapter.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A physical Vulkan device
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/instance.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <util/time.hxx>
#include <util/version.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// How long a queried memory budget stays valid
constexpr dakt::chrono::milliseconds kMemoryBudgetLifetime(10);

auto makeAdapterInfo(const SwvkDeviceCapabilities& capabilities) -> SwvkAdapterInfo {
  const SwvkDeviceInfo& properties = capabilities.getProperties();
  const auto&           memory     = capabilities.getMemoryInfo().core.memoryProperties;

  SwvkAdapterInfo       result;
  result.vendorId   = properties.core.properties.vendorID;
  result.deviceId   = properties.core.properties.deviceID;
  result.deviceType = properties.core.properties.deviceType;
  result.deviceName = vk::fixedString(properties.core.properties.deviceName);
  dakt::ranges::copy(properties.vk11.deviceUUID, result.deviceUuid.begin());

  result.luidIsValid = properties.vk11.deviceLUIDValid != VK_FALSE;

  if (result.luidIsValid) {
    dakt::ranges::copy(properties.vk11.deviceLUID, result.deviceLuid.begin());
  }

  result.driverId      = properties.vk12.driverID;
  result.driverName    = vk::fixedString(properties.vk12.driverName);
  result.driverInfo    = vk::fixedString(properties.vk12.driverInfo);
  result.driverVersion = properties.core.properties.driverVersion;

  for (const VkMemoryHeap& heap : dakt::span(memory.memoryHeaps).first(memory.memoryHeapCount)) {
    if ((heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U) {
      result.deviceMemory = dakt::max(result.deviceMemory, heap.size);
    } else {
      result.systemMemory += heap.size;
    }
  }

  return result;
}

/// @returns The queue that @p queue refers to. The handle is null if there is no such queue.
auto getDeviceQueue(const vk::DeviceFn&           vkd,
                    const SwvkDeviceCapabilities& caps,
                    SwvkDeviceQueueIndex          queue) -> SwvkDeviceQueue {
  SwvkDeviceQueue result;
  result.queueFamily = queue.family;
  result.queueIndex  = queue.index;

  if (queue.family != VK_QUEUE_FAMILY_IGNORED) {
    result.properties = caps.getQueueProperties(queue.family);
    vkd.vkGetDeviceQueue(vkd.device(), queue.family, queue.index, &result.queueHandle);
  }

  return result;
}

} // namespace

SwvkAdapter::SwvkAdapter(SwvkInstance& instance, VkPhysicalDevice handle)
    : m_instance(&instance)
    , m_handle(handle)
    , m_capabilities(instance, handle)
    , m_info(makeAdapterInfo(m_capabilities)) {
}

auto SwvkAdapter::vki() const noexcept -> const Rc<vk::InstanceFn>& {
  return m_instance->vki();
}

auto SwvkAdapter::getMemoryHeapInfo() -> SwvkAdapterMemoryInfo {
  const bool  bHasMemoryBudget = m_capabilities.getFeatures().extMemoryBudget != VK_FALSE;
  const auto& memProps         = m_capabilities.getMemoryInfo().core.memoryProperties;

  auto        memBudget        = vk::makeStruct<VkPhysicalDeviceMemoryBudgetPropertiesEXT>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT);

  if (bHasMemoryBudget) {
    const dakt::scoped_lock Lock(m_mem_budget_lock);
    const auto              Now = HighResolutionClock::now();

    if (!m_mem_budget || Now - m_mem_budget_time >= kMemoryBudgetLifetime) {
      auto memProps2 = vk::makeStruct<VkPhysicalDeviceMemoryProperties2>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2);
      memProps2.pNext = &memBudget;

      vki()->vkGetPhysicalDeviceMemoryProperties2(m_handle, &memProps2);

      m_mem_budget      = memBudget;
      m_mem_budget_time = Now;
    } else {
      memBudget = *m_mem_budget;
    }
  }

  SwvkAdapterMemoryInfo info;
  info.heapCount = memProps.memoryHeapCount;

  const dakt::span Budgets(memBudget.heapBudget);
  const dakt::span Usages(memBudget.heapUsage);
  const dakt::span Heaps(memProps.memoryHeaps);
  const dakt::span Stats(m_memory_stats);
  const dakt::span Infos(info.heaps);

  for (uint32t i = 0U; i < info.heapCount; i++) {
    SwvkAdapterMemoryHeapInfo& heap = Infos[i];
    heap.heapFlags                  = Heaps[i].flags;
    heap.heapSize                   = Heaps[i].size;

    if (bHasMemoryBudget) {
      // Memory the allocator holds but does not use counts as available
      const VkDeviceSize Allocated = Stats[i].allocated.load();
      const VkDeviceSize Used      = Stats[i].used.load();

      heap.memoryBudget            = Budgets[i];
      heap.memoryAllocated         = dakt::max(Usages[i], Allocated) - Allocated + Used;
    } else {
      heap.memoryBudget    = Heaps[i].size;
      heap.memoryAllocated = Stats[i].used.load();
    }
  }

  return info;
}

auto SwvkAdapter::getFormatFeatures(VkFormat format) const -> SwvkFormatFeatures {
  auto properties3  = vk::makeStruct<VkFormatProperties3>(VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
  auto properties2  = vk::makeStruct<VkFormatProperties2>(VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2);
  properties2.pNext = &properties3;

  vki()->vkGetPhysicalDeviceFormatProperties2(m_handle, format, &properties2);

  return {
   .optimal = properties3.optimalTilingFeatures,
   .linear  = properties3.linearTilingFeatures,
   .buffer  = properties3.bufferFeatures,
  };
}

auto SwvkAdapter::getFormatLimits(const SwvkFormatQuery& query) const
  -> dakt::optional<SwvkFormatLimits> {
  auto externalInfo = vk::makeStruct<VkPhysicalDeviceExternalImageFormatInfo>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO);
  externalInfo.handleType = static_cast<VkExternalMemoryHandleTypeFlagBits>(query.handleType);

  auto info               = vk::makeStruct<VkPhysicalDeviceImageFormatInfo2>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2);
  info.format             = query.format;
  info.type               = query.type;
  info.tiling             = query.tiling;
  info.usage              = query.usage;
  info.flags              = query.flags;

  auto externalProperties = vk::makeStruct<VkExternalImageFormatProperties>(
    VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES);
  auto properties =
    vk::makeStruct<VkImageFormatProperties2>(VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2);

  if (query.handleType != 0U) {
    info.pNext       = &externalInfo;
    properties.pNext = &externalProperties;
  }

  if (vki()->vkGetPhysicalDeviceImageFormatProperties2(m_handle, &info, &properties)
      != VK_SUCCESS) {
    return dakt::nullopt;
  }

  return SwvkFormatLimits{
   .maxExtent        = properties.imageFormatProperties.maxExtent,
   .maxMipLevels     = properties.imageFormatProperties.maxMipLevels,
   .maxArrayLayers   = properties.imageFormatProperties.maxArrayLayers,
   .sampleCounts     = properties.imageFormatProperties.sampleCounts,
   .maxResourceSize  = properties.imageFormatProperties.maxResourceSize,
   .externalFeatures = externalProperties.externalMemoryProperties.externalMemoryFeatures,
  };
}

auto SwvkAdapter::createDevice() -> Rc<SwvkDevice> {
  Rc<SwvkDevice> device = createDevice(false);

  if (device == nullptr) {
    device = createDevice(true);
  }

  if (device == nullptr) {
    throw SwvkError("Failed to initialize SWVK device.");
  }

  return device;
}

auto SwvkAdapter::createDevice(bool safeMode) -> Rc<SwvkDevice> {
  SwvkDeviceCapabilities caps(*m_instance, m_handle, safeMode);

  Logger::info("Creating device:");
  caps.logDeviceInfo();

  const VkPhysicalDeviceFeatures2& features   = caps.getFeatures().core;
  const auto                       Extensions = caps.getEnabledExtensions();
  const auto                       Queues     = caps.getEnabledQueues();

  dakt::vector<const char*>        extensionNames;
  extensionNames.reserve(Extensions.size());

  for (const VkExtensionProperties* pExtension : Extensions) {
    extensionNames.push_back(dakt::data(pExtension->extensionName));
  }

  auto deviceInfo  = vk::makeStruct<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
  deviceInfo.pNext = features.pNext;
  deviceInfo.queueCreateInfoCount    = static_cast<uint32t>(Queues.size());
  deviceInfo.pQueueCreateInfos       = Queues.data();
  deviceInfo.enabledExtensionCount   = static_cast<uint32t>(extensionNames.size());
  deviceInfo.ppEnabledExtensionNames = extensionNames.data();
  deviceInfo.pEnabledFeatures        = &features.features;

  VkDevice       Device              = VK_NULL_HANDLE;
  const VkResult Status = vki()->vkCreateDevice(m_handle, &deviceInfo, nullptr, &Device);

  if (Status != VK_SUCCESS) {
    Logger::error(str::format(
      "Failed to create Vulkan device: ", Status, safeMode ? "" : ", retrying 'safe mode'."));
    return nullptr;
  }

  if (matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY)) {
    m_instance->keepDriverThreads();
  }

  const Rc<vk::DeviceFn>       Vkd          = makeRc<vk::DeviceFn>(vki(), true, Device);
  const SwvkDeviceQueueMapping Mapping      = caps.getQueueMapping();

  const SwvkDeviceQueueSet     DeviceQueues = {
   .graphics = getDeviceQueue(*Vkd, caps, Mapping.graphics),
   .transfer = getDeviceQueue(*Vkd, caps, Mapping.transfer),
  };

  return makeRc<SwvkDevice>(Rc<SwvkInstance>(m_instance),
                            Rc<SwvkAdapter>(this),
                            Vkd,
                            caps,
                            DeviceQueues,
                            SwvkQueueCallback());
}

void SwvkAdapter::notifyMemoryStats(uint32t heap, int64t allocated, int64t used) noexcept {
  if (heap < m_memory_stats.size()) {
    // Unsigned addition wraps, so a negative delta subtracts
    MemoryStats& stats  = dakt::span(m_memory_stats)[heap];
    stats.allocated    += static_cast<uint64t>(allocated);
    stats.used         += static_cast<uint64t>(used);
  }
}

auto SwvkAdapter::matchesDriver(VkDriverId driver, Version minVer, Version maxVer) const noexcept
  -> bool {
  const SwvkDeviceInfo& properties = m_capabilities.getProperties();

  return driver
         == properties.vk12.driverID
         && (!minVer || properties.driverVersion >= minVer)
         && (!maxVer || properties.driverVersion < maxVer);
}

auto SwvkAdapter::matchesDriver(VkDriverId driver) const noexcept -> bool {
  return driver == m_capabilities.getProperties().vk12.driverID;
}

auto SwvkAdapter::isUnifiedMemoryArchitecture() const noexcept -> bool {
  const auto& memory = memoryProperties();

  return dakt::ranges::all_of(dakt::span(memory.memoryHeaps).first(memory.memoryHeapCount),
                              [](const VkMemoryHeap& heap) noexcept -> bool {
                                return (heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U;
                              });
}

DAKTLIB_END_NAMESPACE_SWVK
