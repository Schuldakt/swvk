/// @file device_info.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Properties, features, extensions and queues of a Vulkan device
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <config/config.hxx>
#include <log/log.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/limits.hxx>
#include <util/env.hxx>
#include <util/string.hxx>
#include <util/version.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

using ExtensionMember = VkExtensionProperties SwvkDeviceExtensionInfo::*;
using FeatureAccessor = auto (*)(SwvkDeviceFeatures&) noexcept -> VkBool32&;

/// @brief A feature the backend knows about
struct FeatureEntry {
    /// Extension that provides the feature, or @c nullptr for a core feature
    ExtensionMember   extension = nullptr;
    /// Finds the feature flag in a feature set
    FeatureAccessor   feature   = nullptr;
    /// Whether a device without the feature is unusable
    bool              required  = false;
    dakt::string_view name;
};

// Features are ordered by extension, which the device log relies on
// clang-format off
constexpr auto kFeatures = dakt::to_array<FeatureEntry>({
@@FEATURES@@
});
// clang-format on

/// First Nvidia driver on which descriptor heaps do not regress performance
constexpr Version kNvidiaDescriptorHeapVersion(595U, 84U, 0U);
/// First Nvidia driver with a working present_id2
constexpr Version kNvidiaPresentId2Version(595U, 0U, 0U);
/// Intel GPUs with smaller subgroups than this are affected by Mesa issue 15795
constexpr uint32t kIntelUnaffectedSubgroupSize = 16U;
/// Vertex attribute divisor is unusable before this spec version
constexpr uint32t kVertexAttributeDivisorVersion = 3U;

/// @brief Links @p item into the @c pNext chain of @p head
/// @param extension Extension that defines the structure, or @c nullptr if it is core. The
///        structure is left out if the extension has no spec version, that is, is not available.
template <typename Head, typename T>
void chainStruct(const VkExtensionProperties* extension, Head& head, T& item) noexcept {
  if (extension == nullptr || extension->specVersion != 0U) {
    item.pNext = dakt::exchange(head.pNext, &item);
  }
}

/// @brief Sets the flag of an extension that has no feature structure, if it is available
constexpr void markExtension(const VkExtensionProperties& extension, VkBool32& feature) noexcept {
  if (extension.specVersion != 0U) {
    feature = VK_TRUE;
  }
}

// clang-format off
void chainFeatures(const SwvkDeviceExtensionInfo& extensions, SwvkDeviceFeatures& features) noexcept {
@@CHAIN_FEATURES@@
}

void chainProperties(const SwvkDeviceExtensionInfo& extensions, SwvkDeviceInfo& properties) noexcept {
@@CHAIN_PROPERTIES@@
}
// clang-format on

/// @returns The entry called @p name in a list ordered by name, or the end of the list
auto findExtension(dakt::vector<VkExtensionProperties>& extensions, dakt::string_view name)
  -> dakt::vector<VkExtensionProperties>::iterator {
  const auto Entry = dakt::ranges::lower_bound(extensions, name, {}, &vk::extensionName);
  return (Entry != extensions.end() && vk::extensionName(*Entry) == name) ? Entry
                                                                         : extensions.end();
}

/// @returns A memory size in GiB with two decimals, or in MiB below 1 GiB
auto formatSize(VkDeviceSize size) -> dakt::string {
  constexpr uint32t      kGibShift = 30U;
  constexpr uint32t      kMibShift = 20U;
  constexpr VkDeviceSize kHundred  = 100U;

  if (size >= (VkDeviceSize{1U} << kGibShift)) {
    const VkDeviceSize Hundredths = (size * kHundred) >> kGibShift;
    return dakt::format("{}.{:02} GiB", Hundredths / kHundred, Hundredths % kHundred);
  }

  return dakt::format("{} MiB", size >> kMibShift);
}

/// @returns The names of the set memory property flags, separated by " | "
auto formatMemoryFlags(VkMemoryPropertyFlags flags) -> dakt::string {
  using FlagName = dakt::pair<VkMemoryPropertyFlagBits, dakt::string_view>;

  static constexpr auto kFlagNames = dakt::to_array<FlagName>({
    {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "DEVICE_LOCAL"},
    {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, "HOST_VISIBLE"},
    {VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "HOST_COHERENT"},
    {VK_MEMORY_PROPERTY_HOST_CACHED_BIT, "HOST_CACHED"},
    {VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, "LAZILY_ALLOCATED"},
    {VK_MEMORY_PROPERTY_PROTECTED_BIT, "PROTECTED"},
    {VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD, "DEVICE_COHERENT"},
    {VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD, "DEVICE_UNCACHED"},
  });

  if (flags == 0U) {
    return "(None)";
  }

  dakt::string result;

  for (const auto& [Flag, Name] : kFlagNames) {
    if ((flags & Flag) != 0U) {
      result += result.empty() ? "" : " | ";
      result += Name;
    }
  }

  return result;
}

} // namespace

SwvkDeviceCapabilities::SwvkDeviceCapabilities(const SwvkInstance& instance,
                                               VkPhysicalDevice    adapter,
                                               bool                safeMode) {
  // Can't query anything on a Vulkan 1.0 device
  instance.vki()->vkGetPhysicalDeviceProperties(adapter, &m_properties.core.properties);

  if (m_properties.core.properties.apiVersion < kVulkanApiVersion) {
    return;
  }

  initSupportedExtensions(instance, adapter);
  initSupportedFeatures(instance, adapter);
  initDeviceProperties(instance, adapter);
  initQueueProperties(instance, adapter);
  initMemoryProperties(instance, adapter);

  disableUnusedFeatures(instance, safeMode);

  enableFeaturesAndExtensions();
  enableQueues();
}

void SwvkDeviceCapabilities::logDeviceInfo() {
  const auto& memory = m_memory.core.memoryProperties;

  dakt::string text;
  auto         out = dakt::back_inserter(text);

  dakt::format_to(out,
                  "{}:\n  Driver   : {} {}\n",
                  vk::fixedString(m_properties.core.properties.deviceName),
                  vk::fixedString(m_properties.vk12.driverName),
                  m_properties.driverVersion.toString());

  dakt::format_to(out,
                  "Queues:\n  Graphics : ({}, {})\n  Transfer : ({}, {})\n  Sparse   : ({}, {})\n",
                  m_queue_mapping.graphics.family,
                  m_queue_mapping.graphics.index,
                  m_queue_mapping.transfer.family,
                  m_queue_mapping.transfer.index,
                  m_queue_mapping.sparse.family,
                  m_queue_mapping.sparse.index);

  // Log memory type and heap properties
  const auto Heaps   = dakt::span(memory.memoryHeaps).first(memory.memoryHeapCount);
  const auto Types   = dakt::span(memory.memoryTypes).first(memory.memoryTypeCount);
  const auto Budgets = dakt::span(m_memory.budget.heapBudget);

  text += "Memory:\n";

  for (uint32t h = 0U; h < Heaps.size(); h++) {
    dakt::format_to(out,
                    "  Heap {}: {}{}\n",
                    h,
                    formatSize(Heaps[h].size),
                    (Heaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U ? " (DEVICE_LOCAL)" : "");

    if (m_features_supported.extMemoryBudget != VK_FALSE) {
      dakt::format_to(out, "  Budget: {}\n", formatSize(Budgets[h]));
    }

    for (uint32t t = 0U; t < Types.size(); t++) {
      if (Types[t].heapIndex == h) {
        dakt::format_to(out, "    Type {:2}: {}\n", t, formatMemoryFlags(Types[t].propertyFlags));
      }
    }
  }

  text += "Enabled extensions:\n";

  for (const VkExtensionProperties* pExtension : m_extension_list) {
    dakt::format_to(out, "  {}\n", vk::extensionName(*pExtension));
  }

  text += "Enabled features:";

  // Known features are ordered by extension
  ExtensionMember extension = nullptr;

  for (const FeatureEntry& entry : kFeatures) {
    if (extension != entry.extension) {
      extension = entry.extension;

      if (extension != nullptr) {
        dakt::format_to(out, "\n{}:", vk::extensionName(m_extensions_enabled.*extension));
      }
    }

    dakt::format_to(out, "\n  {:<30} : {}", entry.name, entry.feature(m_features_enabled));
  }

  Logger::info(text);
}

void SwvkDeviceCapabilities::initSupportedExtensions(const SwvkInstance& instance,
                                                     VkPhysicalDevice    adapter) {
  const auto& vki = instance.vki();

  uint32t extensionCount = 0U;
  vki->vkEnumerateDeviceExtensionProperties(adapter, nullptr, &extensionCount, nullptr);

  dakt::vector<VkExtensionProperties> extensions(extensionCount);
  vki->vkEnumerateDeviceExtensionProperties(adapter, nullptr, &extensionCount, extensions.data());
  extensions.resize(dakt::min<usize>(extensions.size(), extensionCount));

  // Order extensions by name to accelerate lookup
  dakt::ranges::sort(extensions, vk::SortExtension());

  // If multiple extensions provide the same functionality, remove any deprecated aliases so
  // that we always use the latest iteration.
  if (findExtension(extensions, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME) != extensions.end()) {
    const auto Alias = findExtension(extensions, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);

    if (Alias != extensions.end()) {
      extensions.erase(Alias);
    }
  }

  // HACK: Use mesh shader extension support to determine whether we're running on older
  // (pre-Turing) Nvidia GPUs.
  m_has_mesh_shader = findExtension(extensions, VK_EXT_MESH_SHADER_EXTENSION_NAME) != extensions.end();

  // HACK: Use fmask extension to detect pre-RDNA3 hardware.
  m_has_fmask =
    findExtension(extensions, VK_AMD_SHADER_FRAGMENT_MASK_EXTENSION_NAME) != extensions.end();

  // HACK: Use KHR_compute_shader_derivatives properties to detect Blackwell.
  if (findExtension(extensions, VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME)
      != extensions.end()) {
    auto derivativeProperties =
      vk::makeStruct<VkPhysicalDeviceComputeShaderDerivativesPropertiesKHR>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_PROPERTIES_KHR);
    auto properties =
      vk::makeStruct<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
    properties.pNext = &derivativeProperties;

    vki->vkGetPhysicalDeviceProperties2(adapter, &properties);
    m_has_mesh_shader_derivatives = derivativeProperties.meshAndTaskShaderDerivatives != VK_FALSE;
  }

  // Use the supported spec version as a way to indicate extension support. We may ignore
  // certain extensions if the spec version is too old.
  for (const FeatureEntry& entry : kFeatures) {
    if (entry.extension == nullptr) {
      continue;
    }

    VkExtensionProperties& supported = m_extensions_supported.*entry.extension;
    const auto             Found     = findExtension(extensions, vk::extensionName(supported));

    if (Found != extensions.end()) {
      supported.specVersion = dakt::max(1U, Found->specVersion);
    }
  }
}

void SwvkDeviceCapabilities::initSupportedFeatures(const SwvkInstance& instance,
                                                   VkPhysicalDevice    adapter) {
  chainFeatures(m_extensions_supported, m_features_supported);

  // Query supported features from the physical device
  instance.vki()->vkGetPhysicalDeviceFeatures2(adapter, &m_features_supported.core);
}

void SwvkDeviceCapabilities::initDeviceProperties(const SwvkInstance& instance,
                                                  VkPhysicalDevice    adapter) {
  chainProperties(m_extensions_supported, m_properties);

  instance.vki()->vkGetPhysicalDeviceProperties2(adapter, &m_properties.core);

  m_properties.driverVersion =
    decodeDriverVersion(m_properties.vk12.driverID, m_properties.core.properties.driverVersion);
}

void SwvkDeviceCapabilities::initQueueProperties(const SwvkInstance& instance,
                                                 VkPhysicalDevice    adapter) {
  const auto& vki = instance.vki();

  uint32t queueCount = 0U;
  vki->vkGetPhysicalDeviceQueueFamilyProperties2(adapter, &queueCount, nullptr);

  // Use local array of base structures as the API requires, then copy the base structure back
  // to the metadata array
  dakt::vector<VkQueueFamilyProperties2> queueFamilies(
    queueCount,
    vk::makeStruct<VkQueueFamilyProperties2>(VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2));

  // Chain extension structs directly into the metadata structure
  m_queues_available.resize(queueCount);

  if (m_features_supported.khrMaintenance9.maintenance9 != VK_FALSE) {
    for (uint32t i = 0U; i < queueCount; i++) {
      chainStruct(nullptr, queueFamilies[i], m_queues_available[i].ownershipTransfer);
    }
  }

  vki->vkGetPhysicalDeviceQueueFamilyProperties2(adapter, &queueCount, queueFamilies.data());

  for (uint32t i = 0U; i < dakt::min<usize>(queueCount, queueFamilies.size()); i++) {
    m_queues_available[i].core = queueFamilies[i];
  }
}

void SwvkDeviceCapabilities::initMemoryProperties(const SwvkInstance& instance,
                                                  VkPhysicalDevice    adapter) {
  if (m_features_supported.extMemoryBudget != VK_FALSE) {
    m_memory.core.pNext = &m_memory.budget;
  }

  instance.vki()->vkGetPhysicalDeviceMemoryProperties2(adapter, &m_memory.core);
}

void SwvkDeviceCapabilities::disableUnusedDescriptorFeatures(const SwvkInstance& instance) {
  const VkDriverId Driver = m_properties.vk12.driverID;

  if (m_features_supported.extDescriptorHeap.descriptorHeap != VK_FALSE) {
    // Only enable descriptor heaps on drivers that are known to work and don't have known
    // performance regressions currently. Keep this disabled on Turnip for now to give the
    // driver as much information about resources used as possible; CPU overhead should not
    // matter there.
    bool enableDescriptorHeap = Driver == VK_DRIVER_ID_MESA_RADV
                             || Driver == VK_DRIVER_ID_MESA_NVK
                             || Driver == VK_DRIVER_ID_MESA_LLVMPIPE
                             || Driver == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA;

    // Heap regresses performance on the initial NV driver releases. There's also a seemingly
    // Blackwell-specific issue that triggers with heap and Steam's shader pre-caching.
    // TODO Re-enable on Blackwell once fixed drivers are available.
    if (Driver == VK_DRIVER_ID_NVIDIA_PROPRIETARY) {
      enableDescriptorHeap = m_properties.driverVersion >= kNvidiaDescriptorHeapVersion
                          && !m_has_mesh_shader_derivatives;
    }

    applyTristate(enableDescriptorHeap, instance.options().enableDescriptorHeap);

    if (!enableDescriptorHeap) {
      m_features_supported.extDescriptorHeap.descriptorHeap = VK_FALSE;
    }
  }

  // Descriptor heap deprecates descriptor buffer
  if (m_features_supported.extDescriptorHeap.descriptorHeap != VK_FALSE) {
    m_features_supported.extDescriptorBuffer.descriptorBuffer = VK_FALSE;
  }

  // Descriptor buffers cause perf regressions on some GPUs
  if (m_features_supported.extDescriptorBuffer.descriptorBuffer != VK_FALSE) {
    bool enableDescriptorBuffer = Driver == VK_DRIVER_ID_MESA_RADV
                               || Driver == VK_DRIVER_ID_MESA_NVK
                               || Driver == VK_DRIVER_ID_MESA_LLVMPIPE;

    // Pascal reportedly sees massive perf drops with descriptor buffer
    if (Driver == VK_DRIVER_ID_NVIDIA_PROPRIETARY) {
      enableDescriptorBuffer = m_has_mesh_shader;
    }

    // On RDNA2 and older, descriptor buffer implicitly disables fmask on amdvlk, which makes
    // MSAA performance unusable on these GPUs.
    if (Driver == VK_DRIVER_ID_AMD_OPEN_SOURCE || Driver == VK_DRIVER_ID_AMD_PROPRIETARY) {
      enableDescriptorBuffer = !m_has_fmask;
    }

    // Workaround for https://gitlab.freedesktop.org/mesa/mesa/-/work_items/15795.
    // Does not affect Battlemage, and EDB generally costs perf on Intel.
    if (Driver == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA) {
      enableDescriptorBuffer = m_properties.vk13.minSubgroupSize < kIntelUnaffectedSubgroupSize;
    }

    applyTristate(enableDescriptorBuffer, instance.options().enableDescriptorBuffer);

    if (!enableDescriptorBuffer) {
      m_features_supported.extDescriptorBuffer.descriptorBuffer = VK_FALSE;
    }
  }
}

void SwvkDeviceCapabilities::disableUnusedPresentFeatures(const SwvkInstance& instance) {
  SwvkDeviceFeatures& features = m_features_supported;

  // Disable somewhat broken present_id2 on older Nvidia drivers.
  if (m_properties.vk12.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY
      && m_properties.driverVersion < kNvidiaPresentId2Version) {
    features.khrPresentId2.presentId2 = VK_FALSE;
  }

  // Disable present timing if the corresponding option is turned off.
  if (!instance.options().enablePresentTiming) {
    features.extPresentTiming.presentTiming = VK_FALSE;
  }

  // Ensure we only enable one of present_id or present_id_2. Prefer the older versions of these
  // extensions if we don't have present timing support since the newer ones are causing issues
  // in some environments.
  if (features.khrPresentId2.presentId2 != VK_FALSE
      && features.extPresentTiming.presentTiming != VK_FALSE) {
    features.khrPresentId.presentId = VK_FALSE;
  } else if (features.khrPresentId.presentId != VK_FALSE) {
    features.khrPresentId2.presentId2 = VK_FALSE;
  }

  // Sanitize features with other feature dependencies
  if (features.khrCalibratedTimestamps == VK_FALSE
      || features.khrPresentId2.presentId2 == VK_FALSE) {
    features.extPresentTiming.presentTiming = VK_FALSE;
  }

  if (features.extPresentTiming.presentTiming == VK_FALSE) {
    features.extPresentTiming.presentAtAbsoluteTime = VK_FALSE;
    features.extPresentTiming.presentAtRelativeTime = VK_FALSE;
  }

  if (features.khrPresentId2.presentId2 == VK_FALSE) {
    features.khrPresentWait2.presentWait2 = VK_FALSE;
  }

  if (features.khrPresentId.presentId == VK_FALSE) {
    features.khrPresentWait.presentWait = VK_FALSE;
  }

  if (features.khrPresentId.presentId == VK_FALSE
      && features.khrPresentId2.presentId2 == VK_FALSE) {
    features.nvLowLatency2 = VK_FALSE;
  }
}

void SwvkDeviceCapabilities::disableUnusedSparseFeatures() noexcept {
  VkPhysicalDeviceFeatures& core = m_features_supported.core.features;

  // If we're running off a device without a sparse binding queue, disable all the sparse
  // binding features as well
  const uint32t SparseQueue =
    findQueueFamily(VK_QUEUE_SPARSE_BINDING_BIT, VK_QUEUE_SPARSE_BINDING_BIT);

  if (SparseQueue == VK_QUEUE_FAMILY_IGNORED
      || core.sparseBinding == VK_FALSE
      || core.sparseResidencyBuffer == VK_FALSE
      || core.sparseResidencyImage2D == VK_FALSE
      || core.sparseResidencyAliased == VK_FALSE) {
    core.sparseBinding            = VK_FALSE;
    core.sparseResidencyBuffer    = VK_FALSE;
    core.sparseResidencyImage2D   = VK_FALSE;
    core.sparseResidencyImage3D   = VK_FALSE;
    core.sparseResidency2Samples  = VK_FALSE;
    core.sparseResidency4Samples  = VK_FALSE;
    core.sparseResidency8Samples  = VK_FALSE;
    core.sparseResidency16Samples = VK_FALSE;
    core.sparseResidencyAliased   = VK_FALSE;
  }
}

void SwvkDeviceCapabilities::disableUnusedFeatures(const SwvkInstance& instance, bool safeMode) {
  SwvkDeviceFeatures& features = m_features_supported;

  disableUnusedDescriptorFeatures(instance);

  // Disable unified layouts if disabled via config
  if (!instance.options().enableUnifiedImageLayout) {
    features.khrUnifiedImageLayouts.unifiedImageLayouts = VK_FALSE;
  }

  if (env::is32BitHostPlatform()
      || !env::isWineVulkan()
      || safeMode
      || !instance.options().enableNvCudaInterop) {
    // CUDA interop is unnecessary on 32-bit, no games use it. These extensions can also cause
    // device creation errors for unknown reasons.
    features.nvxBinaryImport    = VK_FALSE;
    features.nvxImageViewHandle = VK_FALSE;
  }

  // Reflex is broken on 32-bit
  bool enableReflex = !env::is32BitHostPlatform();
  applyTristate(enableReflex, instance.options().enableNvLowLatency2);

  if (!enableReflex) {
    features.nvLowLatency2 = VK_FALSE;
  }

  // EXT_multi_draw is broken on proprietary qcom on some devices
  if (m_properties.vk12.driverID == VK_DRIVER_ID_QUALCOMM_PROPRIETARY) {
    features.extMultiDraw.multiDraw = VK_FALSE;
  }

  disableUnusedSparseFeatures();

  // robustness2 is stronger than the Vulkan 1.3 feature
  if (features.extRobustness2.robustImageAccess2 != VK_FALSE) {
    features.vk13.robustImageAccess = VK_FALSE;
  }

  // Vertex attribute divisor is unusable before spec version 3
  if (m_extensions_supported.extVertexAttributeDivisor.specVersion
      < kVertexAttributeDivisorVersion) {
    features.extVertexAttributeDivisor.vertexAttributeInstanceRateDivisor     = VK_FALSE;
    features.extVertexAttributeDivisor.vertexAttributeInstanceRateZeroDivisor = VK_FALSE;
  }

  // For line rasterization, ensure that the feature set actually makes sense
  if (features.core.features.wideLines == VK_FALSE
      || features.extLineRasterization.rectangularLines == VK_FALSE) {
    features.core.features.wideLines               = VK_FALSE;
    features.extLineRasterization.rectangularLines = VK_FALSE;
    features.extLineRasterization.smoothLines      = VK_FALSE;
  }

  // Apply raw access chain option
  if (!instance.options().enableNvRawAccessChains) {
    features.nvRawAccessChains.shaderRawAccessChains = VK_FALSE;
  }

  // If a device magically supports both the AMD and Nvidia extensions for mixed attachment
  // samples, prefer the Nvidia one since that matches the desired behaviour. The AMD extension
  // is more of a crutch here.
  if (features.nvFramebufferMixedSamples != VK_FALSE) {
    features.amdMixedAttachmentSamples = VK_FALSE;
  }

  disableUnusedPresentFeatures(instance);

  // Disable debug extensions if hang debugging is disabled
  if (!instance.debugFlags().test(SwvkDebugFlag::kHang)) {
    features.khrDeviceFault.deviceFault             = VK_FALSE;
    features.khrDeviceFault.deviceFaultVendorBinary = VK_FALSE;
    features.amdBufferMarker                        = VK_FALSE;
    features.nvDeviceDiagnosticCheckpoints          = VK_FALSE;
  }
}

void SwvkDeviceCapabilities::enableFeaturesAndExtensions() {
  for (const FeatureEntry& entry : kFeatures) {
    // Enable any supported feature that we know about
    const VkBool32 Supported          = entry.feature(m_features_supported);
    entry.feature(m_features_enabled) = Supported;

    if (Supported == VK_FALSE || entry.extension == nullptr) {
      continue;
    }

    // Also enable the corresponding extension if we haven't done so yet
    VkExtensionProperties& enabled = m_extensions_enabled.*entry.extension;

    if (enabled.specVersion != 0U) {
      continue;
    }

    enabled.specVersion = (m_extensions_supported.*entry.extension).specVersion;

    // Some extensions functionally work as "physical device" extensions and will not be
    // explicitly enabled during device creation.
    if (vk::extensionName(enabled) != VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) {
      m_extension_list.push_back(&enabled);
    }
  }

  // Make sure we have a full pNext chain to pass to the device
  chainFeatures(m_extensions_enabled, m_features_enabled);
}

void SwvkDeviceCapabilities::enableQueues() {
  constexpr VkQueueFlags kGraphicsCompute = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;

  m_queue_mapping.graphics.family = findQueueFamily(kGraphicsCompute, kGraphicsCompute);

  if (m_queue_mapping.graphics.family == VK_QUEUE_FAMILY_IGNORED) {
    return;
  }

  uint32t computeQueue = findQueueFamily(kGraphicsCompute, VK_QUEUE_COMPUTE_BIT);

  if (computeQueue == VK_QUEUE_FAMILY_IGNORED) {
    computeQueue = m_queue_mapping.graphics.family;
  }

  m_queue_mapping.transfer.family =
    findQueueFamily(kGraphicsCompute | VK_QUEUE_TRANSFER_BIT, VK_QUEUE_TRANSFER_BIT);

  if (m_queue_mapping.transfer.family == VK_QUEUE_FAMILY_IGNORED) {
    m_queue_mapping.transfer.family = computeQueue;
  }

  // Prefer using the graphics queue as a sparse binding queue if possible
  const auto& graphicsQueue = m_queues_available[m_queue_mapping.graphics.family].core;

  if ((graphicsQueue.queueFamilyProperties.queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) != 0U) {
    m_queue_mapping.sparse.family = m_queue_mapping.graphics.family;
  } else {
    m_queue_mapping.sparse.family =
      findQueueFamily(VK_QUEUE_SPARSE_BINDING_BIT, VK_QUEUE_SPARSE_BINDING_BIT);
  }

  // Actually enable all the queues
  enableQueue(m_queue_mapping.graphics);
  enableQueue(m_queue_mapping.transfer);
  enableQueue(m_queue_mapping.sparse);

  // Fix up queue priority pointers
  uint32t maxQueueCount = 0U;

  for (const VkDeviceQueueCreateInfo& queue : m_queues_enabled) {
    maxQueueCount = dakt::max(maxQueueCount, queue.queueCount);
  }

  m_queue_priorities.resize(maxQueueCount, 1.0F);

  for (VkDeviceQueueCreateInfo& queue : m_queues_enabled) {
    queue.pQueuePriorities = m_queue_priorities.data();
  }
}

void SwvkDeviceCapabilities::enableQueue(SwvkDeviceQueueIndex queue) {
  if (queue.family == VK_QUEUE_FAMILY_IGNORED) {
    return;
  }

  for (VkDeviceQueueCreateInfo& enabled : m_queues_enabled) {
    if (enabled.queueFamilyIndex == queue.family) {
      enabled.queueCount = queue.index + 1U;
      return;
    }
  }

  auto& enabled = m_queues_enabled.emplace_back(
    vk::makeStruct<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO));
  enabled.queueFamilyIndex = queue.family;
  enabled.queueCount       = queue.index + 1U;
}

auto SwvkDeviceCapabilities::findQueueFamily(VkQueueFlags mask, VkQueueFlags flags) const noexcept
  -> uint32t {
  for (uint32t i = 0U; i < m_queues_available.size(); i++) {
    const VkQueueFamilyProperties& family = m_queues_available[i].core.queueFamilyProperties;

    if ((family.queueFlags & mask) == flags && family.queueCount != 0U) {
      return i;
    }
  }

  return VK_QUEUE_FAMILY_IGNORED;
}

auto SwvkDeviceCapabilities::checkCompatibility() -> dakt::optional<dakt::string> {
  if (m_properties.core.properties.apiVersion < kVulkanApiVersion) {
    return str::format("Device does not support Vulkan ",
                       kVulkanApiVersionMajor,
                       ".",
                       kVulkanApiVersionMinor);
  }

  if (m_queue_mapping.graphics.family == VK_QUEUE_FAMILY_IGNORED) {
    return dakt::string("Device does not have a graphics queue");
  }

  for (const FeatureEntry& entry : kFeatures) {
    if (entry.required && entry.feature(m_features_enabled) == VK_FALSE) {
      dakt::string message =
        str::format("Device does not support required feature '", entry.name, "'");

      if (entry.extension != nullptr) {
        message += str::format(" (extension: ",
                               vk::extensionName(m_extensions_enabled.*entry.extension),
                               ")");
      }

      return message;
    }
  }

  if (m_features_enabled.extDescriptorHeap.descriptorHeap == VK_FALSE
      && m_properties.core.properties.limits.maxPushConstantsSize < kMaxTotalPushDataSize) {
    return str::format("Device does not support ", kMaxTotalPushDataSize, " of push data");
  }

  return dakt::nullopt;
}

auto SwvkDeviceCapabilities::decodeDriverVersion(VkDriverId driverId, uint32t version) noexcept
  -> Version {
  // Nvidia: 10 bits major, 8 bits minor, 8 bits patch, 6 bits unused
  constexpr uint32t kNvidiaMajorShift = 22U;
  constexpr uint32t kNvidiaMinorShift = 14U;
  constexpr uint32t kNvidiaPatchShift = 6U;
  constexpr uint32t kNvidiaMajorMask  = 0x3FFU;
  constexpr uint32t kNvidiaMinorMask  = 0xFFU;
  // Intel on Windows: 18 bits major, 14 bits minor
  constexpr uint32t kIntelMajorShift = 14U;
  constexpr uint32t kIntelMinorMask  = 0x3FFFU;
  // Vulkan: 3 bits variant, 7 bits major, 10 bits minor, 12 bits patch
  constexpr uint32t kVulkanMajorShift = 22U;
  constexpr uint32t kVulkanMinorShift = 12U;
  constexpr uint32t kVulkanMajorMask  = 0x7FU;
  constexpr uint32t kVulkanMinorMask  = 0x3FFU;
  constexpr uint32t kVulkanPatchMask  = 0xFFFU;

  switch (driverId) {
    case VK_DRIVER_ID_NVIDIA_PROPRIETARY:
      return {(version >> kNvidiaMajorShift) & kNvidiaMajorMask,
              (version >> kNvidiaMinorShift) & kNvidiaMinorMask,
              (version >> kNvidiaPatchShift) & kNvidiaMinorMask};

    case VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS:
      return {version >> kIntelMajorShift, version & kIntelMinorMask, 0U};

    default:
      return {(version >> kVulkanMajorShift) & kVulkanMajorMask,
              (version >> kVulkanMinorShift) & kVulkanMinorMask,
              version & kVulkanPatchMask};
  }
}

DAKTLIB_END_NAMESPACE_SWVK
