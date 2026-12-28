/// @file instance_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks instance creation, adapter selection and device capabilities on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device_filter.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/options.hxx>
#include <util/error.hxx>
#include <util/version.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::fake::Device;
using test::fake::driver;
using test::fake::kGib;
using test::fake::toHandle;

// Heaps of the fake devices
constexpr VkDeviceSize kLocalHeapSize         = VkDeviceSize{8U} << 30U;
constexpr VkDeviceSize kSystemHeapSize        = VkDeviceSize{16U} << 30U;
constexpr VkDeviceSize kIntegratedHeapSize    = VkDeviceSize{4U} << 30U;
/// Extensions that the fake devices support and that get enabled
constexpr usize        kEnabledExtensionCount = 6U;

constexpr Version      kNvidiaVersion(600U, 12U, 3U);
constexpr Version      kNvidiaOlder(600U, 0U, 0U);
constexpr Version      kNvidiaNewer(601U, 0U, 0U);
constexpr uint8t       kNvidiaUuidByte = 0xABU;

constexpr VkQueueFlags kAllQueueFlags  = VK_QUEUE_GRAPHICS_BIT
                                         | VK_QUEUE_COMPUTE_BIT
                                         | VK_QUEUE_TRANSFER_BIT
                                         | VK_QUEUE_SPARSE_BINDING_BIT;

/// @returns A queue family with the given flags and queue count
auto queueFamily(VkQueueFlags flags, uint32t count) -> VkQueueFamilyProperties {
  return {
   .queueFlags                  = flags,
   .queueCount                  = count,
   .timestampValidBits          = 0U,
   .minImageTransferGranularity = {.width = 1U, .height = 1U, .depth = 1U},
  };
}

/// @returns A driver version the way the Nvidia driver packs it
auto encodeNvidia(Version version) -> uint32t {
  constexpr uint32t kMajorShift = 22U;
  constexpr uint32t kMinorShift = 14U;
  constexpr uint32t kPatchShift = 6U;

  return (version.major() << kMajorShift)
         | (version.minor() << kMinorShift)
         | (version.patch() << kPatchShift);
}

auto integratedDevice() -> Device {
  Device device;
  device.name     = "Intel Iris";
  device.type     = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
  device.vendorId = static_cast<uint32t>(SwvkGpuVendor::kIntel);
  device.driverId = VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA;
  device.heaps.assign(1U, {.size = kIntegratedHeapSize, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT});
  return device;
}

auto softwareDevice() -> Device {
  Device device;
  device.name     = "llvmpipe";
  device.type     = VK_PHYSICAL_DEVICE_TYPE_CPU;
  device.driverId = VK_DRIVER_ID_MESA_LLVMPIPE;
  return device;
}

auto outdatedDevice() -> Device {
  Device device;
  device.name       = "Old GPU";
  device.apiVersion = VK_API_VERSION_1_0;
  return device;
}

auto discreteDevice() -> Device {
  Device device;
  device.name          = "GeForce Test";
  device.vendorId      = static_cast<uint32t>(SwvkGpuVendor::kNvidia);
  device.driverId      = VK_DRIVER_ID_NVIDIA_PROPRIETARY;
  device.driverVersion = encodeNvidia(kNvidiaVersion);
  device.uuidByte      = kNvidiaUuidByte;
  device.heapUsage     = 3U * kGib;
  device.queues        = {
   queueFamily(kAllQueueFlags, 1U),
   queueFamily(VK_QUEUE_TRANSFER_BIT, 2U),
   queueFamily(VK_QUEUE_COMPUTE_BIT, 1U),
  };
  return device;
}

auto incompleteDevice() -> Device {
  Device device;
  device.name            = "No Depth Clip";
  device.depthClipEnable = false;
  return device;
}

/// @returns An instance on the fake driver
auto makeInstance() -> Rc<SwvkInstance> {
  return makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &test::fake::getInstanceProcAddr);
}

void checkInstance(test::Checker& checker, const SwvkInstance& instance) {
  checker.check(instance.adapterCount() == 2U, "unusable and software devices are left out");
  checker.check(instance.enumAdapters(0U)->info().deviceName
                  == "GeForce Test"
                  && instance.enumAdapters(1U)->info().deviceName
                  == "Intel Iris",
                "the discrete device comes before the integrated one");
  checker.check(instance.enumAdapters(2U) == nullptr, "no adapter past the end");

  checker.check(driver().instancesCreated
                  == 1
                  && driver().applicationVersion
                  == 1U
                  && driver().engineName
                  == "DXVK",
                "the driver is told the client API and the engine");
  checker.check(
    dakt::ranges::contains(driver().enabledInstanceExtensions, VK_KHR_SURFACE_EXTENSION_NAME)
      && !dakt::ranges::contains(driver().enabledInstanceExtensions,
                                 VK_EXT_DEBUG_UTILS_EXTENSION_NAME),
    "supported extensions are enabled, unsupported ones are not");
  checker.check(instance.extensions().khrSurface.specVersion
                  != 0U
                  && instance.extensions().extDebugUtils.specVersion
                  == 0U
                  && instance.extensions().khrSurfaceMaintenance1.specVersion
                  == 0U,
                "the extension info tells which extensions are enabled");
  checker.check(instance.debugFlags().isClear(), "no debug flags by default");
}

void checkAdapterInfo(test::Checker&     checker,
                      const SwvkAdapter& discrete,
                      const SwvkAdapter& integrated) {
  const SwvkAdapterInfo& info = discrete.info();

  checker.check(info.vendorId
                  == static_cast<uint32t>(SwvkGpuVendor::kNvidia)
                  && info.deviceType
                  == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
                  && info.driverId
                  == VK_DRIVER_ID_NVIDIA_PROPRIETARY
                  && info.driverName
                  == "fake"
                  && info.driverVersion
                  == encodeNvidia(kNvidiaVersion),
                "device and driver identification");
  checker.check(dakt::ranges::all_of(info.deviceUuid,
                                     [](uint8t byte) -> bool { return byte == kNvidiaUuidByte; })
                  && !info.luidIsValid,
                "device UUID and LUID");
  checker.check(info.deviceMemory == kLocalHeapSize && info.systemMemory == kSystemHeapSize,
                "device memory is the largest local heap, system memory the rest");
  checker.check(
    integrated.info().deviceMemory == kIntegratedHeapSize && integrated.info().systemMemory == 0U,
    "a device with only local heaps has no system memory");

  checker.check(discrete.matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY)
                  && !discrete.matchesDriver(VK_DRIVER_ID_MESA_RADV),
                "matchesDriver by driver");
  checker.check(
    discrete.matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY, kNvidiaOlder, Version())
      && !discrete.matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY, kNvidiaNewer, Version())
      && discrete.matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY, kNvidiaVersion, kNvidiaNewer)
      && !discrete.matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY, Version(), kNvidiaVersion)
      && !discrete.matchesDriver(VK_DRIVER_ID_MESA_RADV, Version(), Version()),
    "matchesDriver by version: from the minimum up to, not including, the maximum");

  checker.check(!discrete.isUnifiedMemoryArchitecture() && integrated.isUnifiedMemoryArchitecture(),
                "a device whose heaps are all local has unified memory");
  checker.check(discrete.memoryProperties().memoryHeapCount == 2U, "memory properties");
}

void checkAdapterMemory(test::Checker& checker, SwvkAdapter& adapter) {
  constexpr auto        kAllocated  = static_cast<int64t>(2U * kGib);
  constexpr auto        kUsed       = static_cast<int64t>(kGib);
  constexpr uint32t     kNoSuchHeap = 99U;

  SwvkAdapterMemoryInfo memory      = adapter.getMemoryHeapInfo();

  checker.check(memory.heapCount
                  == 2U
                  && memory.heaps[0].heapSize
                  == kLocalHeapSize
                  && memory.heaps[0].heapFlags
                  == VK_MEMORY_HEAP_DEVICE_LOCAL_BIT
                  && memory.heaps[1].heapSize
                  == kSystemHeapSize,
                "heap sizes and flags");
  checker.check(memory.heaps[0].memoryBudget
                  == kIntegratedHeapSize
                  && memory.heaps[0].memoryAllocated
                  == 3U
                  * kGib,
                "budget and usage come from the driver");

  // The driver's usage of 3 GiB includes the 2 GiB that the allocator holds, of which only 1 GiB
  // is in use
  adapter.notifyMemoryStats(0U, kAllocated, kUsed);
  adapter.notifyMemoryStats(kNoSuchHeap, kAllocated, kUsed);
  memory = adapter.getMemoryHeapInfo();
  checker.check(memory.heaps[0].memoryAllocated == 2U * kGib,
                "memory the allocator holds but does not use is not counted");

  adapter.notifyMemoryStats(0U, -kAllocated, -kUsed);
  checker.check(adapter.getMemoryHeapInfo().heaps[0].memoryAllocated == 3U * kGib,
                "negative deltas are subtracted");
}

void checkAdapterFormats(test::Checker& checker, const SwvkAdapter& adapter) {
  constexpr uint32t        kExpectedSize      = 4'096U;
  constexpr uint32t        kExpectedMipLevels = 13U;

  const SwvkFormatFeatures Color              = adapter.getFormatFeatures(VK_FORMAT_R8G8B8A8_UNORM);
  const SwvkFormatFeatures Depth              = adapter.getFormatFeatures(VK_FORMAT_D32_SFLOAT);

  checker.check(Color.optimal
                  == VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT
                  && Depth.optimal
                  == 0U
                  && Color.linear
                  == 0U
                  && Color.buffer
                  == VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT,
                "format features");

  SwvkFormatQuery query = {
   .format = VK_FORMAT_R8G8B8A8_UNORM,
   .type   = VK_IMAGE_TYPE_2D,
   .usage  = VK_IMAGE_USAGE_SAMPLED_BIT,
  };

  const dakt::optional<SwvkFormatLimits> Limits = adapter.getFormatLimits(query);
  checker.check(Limits.has_value()
                  && Limits->maxExtent.width
                  == kExpectedSize
                  && Limits->maxMipLevels
                  == kExpectedMipLevels
                  && Limits->maxResourceSize
                  == kGib
                  && Limits->externalFeatures
                  == 0U,
                "format limits");

  query.handleType                              = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
  const dakt::optional<SwvkFormatLimits> Shared = adapter.getFormatLimits(query);
  checker.check(
    Shared.has_value() && Shared->externalFeatures == VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT,
    "format limits for a shared image");

  query.format = VK_FORMAT_UNDEFINED;
  checker.check(!adapter.getFormatLimits(query).has_value(), "unsupported format");
}

void checkCapabilities(test::Checker&      checker,
                       const SwvkInstance& instance,
                       VkPhysicalDevice    handle) {
  SwvkDeviceCapabilities    capabilities(instance, handle);
  const SwvkDeviceFeatures& features = capabilities.getFeatures();

  checker.check(!capabilities.checkCompatibility().has_value(), "a complete device is compatible");

  const SwvkDeviceQueueMapping Mapping = capabilities.getQueueMapping();
  checker.check(Mapping.graphics.family
                  == 0U
                  && Mapping.transfer.family
                  == 1U
                  && Mapping.sparse.family
                  == 0U
                  && Mapping.graphics.index
                  == 0U,
                "a dedicated transfer queue is preferred, sparse binding stays on graphics");

  const auto Queues = capabilities.getEnabledQueues();
  checker.check(Queues.size()
                  == 2U
                  && Queues[0].queueFamilyIndex
                  == 0U
                  && Queues[0].queueCount
                  == 1U
                  && Queues[1].queueFamilyIndex
                  == 1U
                  && Queues[1].queueCount
                  == 1U
                  && *Queues[0].pQueuePriorities
                  == 1.0F
                  && Queues[0].sType
                  == VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                "one queue is created per used family");
  checker.check(capabilities.getQueueProperties(1U).core.queueFamilyProperties.queueCount == 2U,
                "queue family properties");

  const auto Extensions = capabilities.getEnabledExtensions();
  const auto Enabled    = [Extensions](dakt::string_view name) -> bool {
    return dakt::ranges::any_of(Extensions,
                                [name](const VkExtensionProperties* pExtension) -> bool {
                                  return vk::extensionName(*pExtension) == name;
                                });
  };

  checker.check(Enabled(VK_KHR_SWAPCHAIN_EXTENSION_NAME)
                  && Enabled(VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME)
                  && Enabled(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME)
                  && Enabled(VK_KHR_MAINTENANCE_5_EXTENSION_NAME)
                  && Enabled(VK_KHR_MAINTENANCE_6_EXTENSION_NAME)
                  && Enabled(VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME),
                "extensions with a supported feature are enabled");
  checker.check(Extensions.size()
                  == kEnabledExtensionCount
                  && !Enabled(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)
                  && features.extMemoryBudget
                  == VK_TRUE,
                "the memory budget extension is used but not enabled on the device");

  checker.check(features.khrSwapchain
                  == VK_TRUE
                  && features.vk13.dynamicRendering
                  == VK_TRUE
                  && features.extDepthClipEnable.depthClipEnable
                  == VK_TRUE
                  && features.core.features.sparseBinding
                  == VK_TRUE,
                "supported features are enabled");
  checker.check(
    features.khrMaintenance9.maintenance9 == VK_FALSE && features.nvLowLatency2 == VK_FALSE,
    "features of missing extensions stay disabled");
  checker.check(features.vk13.robustImageAccess
                  == VK_FALSE
                  && features.extRobustness2.robustImageAccess2
                  == VK_TRUE,
                "robustness2 replaces the Vulkan 1.3 robust image access");
  checker.check(features.core.features.wideLines == VK_FALSE,
                "wide lines need rectangular line rasterization");

  checker.check(
    vk::scanChain(features.core.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
      == &features.vk13
      && vk::scanChain(features.core.pNext,
                       VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT)
      == &features.extRobustness2,
    "enabled feature structures are chained");
  checker.check(vk::scanChain(features.core.pNext,
                              VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_FEATURES_EXT)
                  == nullptr,
                "feature structures of missing extensions are not chained");

  checker.check(capabilities.getProperties().driverVersion
                  == kNvidiaVersion
                  && capabilities.getProperties().vk12.driverID
                  == VK_DRIVER_ID_NVIDIA_PROPRIETARY
                  && capabilities.getMemoryInfo().core.memoryProperties.memoryHeapCount
                  == 2U,
                "device properties");

  capabilities.logDeviceInfo();

  SwvkDeviceCapabilities safeMode(instance, handle, true);
  checker.check(!safeMode.checkCompatibility().has_value(), "safe mode");
}

void checkIncompatibleDevices(test::Checker& checker, const SwvkInstance& instance) {
  Device outdated   = outdatedDevice();
  Device incomplete = incompleteDevice();

  Device computeOnly;
  computeOnly.queues = {queueFamily(VK_QUEUE_COMPUTE_BIT, 1U)};

  Device noSparse;
  noSparse.queues = {queueFamily(VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT, 1U)};

  checker.check(SwvkDeviceCapabilities(instance, toHandle(outdated)).checkCompatibility()
                  == "Device does not support Vulkan 1.3",
                "a device without Vulkan 1.3");
  checker.check(SwvkDeviceCapabilities(instance, toHandle(incomplete)).checkCompatibility()
                  == "Device does not support required feature 'depthClipEnable' (extension: "
                     "VK_EXT_depth_clip_enable)",
                "a device without a required feature");
  checker.check(SwvkDeviceCapabilities(instance, toHandle(computeOnly)).checkCompatibility()
                  == "Device does not have a graphics queue",
                "a device without a graphics queue");

  SwvkDeviceCapabilities capabilities(instance, toHandle(noSparse));
  checker.check(!capabilities.checkCompatibility().has_value()
                  && capabilities.getQueueMapping().sparse.family
                  == VK_QUEUE_FAMILY_IGNORED
                  && capabilities.getQueueMapping().transfer.family
                  == 0U
                  && capabilities.getFeatures().core.features.sparseBinding
                  == VK_FALSE
                  && capabilities.getFeatures().core.features.sparseResidencyImage3D
                  == VK_FALSE,
                "without a sparse binding queue the sparse features are disabled");
}

void checkFilter(test::Checker& checker, SwvkInstance& instance) {
  SwvkAdapter& discrete   = *instance.enumAdapters(0U);
  SwvkAdapter& integrated = *instance.enumAdapters(1U);

  SwvkOptions  options;
  options.deviceFilter = "Iris";

  const SwvkDeviceFilter ByName(SwvkDeviceFilterFlags{}, options);
  checker.check(ByName.testAdapter(integrated) && !ByName.testAdapter(discrete),
                "the device filter option matches part of the device name");

  Device                 software = softwareDevice();
  const Rc<SwvkAdapter>  Software = makeRc<SwvkAdapter>(instance, toHandle(software));
  const SwvkDeviceFilter SkipCpu(SwvkDeviceFilterFlag::kSkipCpuDevices, SwvkOptions{});
  const SwvkDeviceFilter Everything(SwvkDeviceFilterFlags{}, SwvkOptions{});

  checker.check(!SkipCpu.testAdapter(*Software)
                  && SkipCpu.testAdapter(discrete)
                  && Everything.testAdapter(*Software),
                "software devices are skipped on request");

  options.deviceFilter = "llvm";
  const SwvkDeviceFilter Named(SwvkDeviceFilterFlag::kSkipCpuDevices, options);
  checker.check(Named.testAdapter(*Software), "a device that is asked for by name is not skipped");
}

void checkDeviceSets(test::Checker& checker) {
  driver().devices = {softwareDevice()};

  {
    const Rc<SwvkInstance> Instance = makeInstance();
    checker.check(Instance->adapterCount()
                    == 1U
                    && Instance->enumAdapters(0U)->info().deviceType
                    == VK_PHYSICAL_DEVICE_TYPE_CPU,
                  "a software device is used if there is nothing else");
  }

  driver().devices     = {outdatedDevice(), incompleteDevice()};

  bool         bThrown = false;
  dakt::string message;

  try {
    const Rc<SwvkInstance> Instance = makeInstance();
  } catch (const SwvkError& error) {
    bThrown = true;
    message = error.msg();
  }

  checker.check(bThrown
                  && message
                  == "Failed to initialize SWVK."
                  && driver().instancesCreated
                  == driver().instancesDestroyed,
                "without a usable device, creating the instance fails and cleans up");
}

void checkDriverVersions(test::Checker& checker) {
  constexpr int     kRounds       = 100'000;
  constexpr uint32t kIntelVersion = (101U << 14U) | 5'333U;
  constexpr Version kIntelDecoded(101U, 5'333U, 0U);

  checker.check(SwvkDeviceCapabilities::decodeDriverVersion(VK_DRIVER_ID_NVIDIA_PROPRIETARY,
                                                            encodeNvidia(kNvidiaVersion))
                  == kNvidiaVersion,
                "Nvidia driver version");
  checker.check(SwvkDeviceCapabilities::decodeDriverVersion(VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS,
                                                            kIntelVersion)
                  == kIntelDecoded,
                "Intel Windows driver version");

  // Everything else uses the Vulkan encoding. The step is odd, so the values spread over all
  // bit patterns.
  constexpr uint32t kStep   = 0x9E37'79B1U;

  uint32t           encoded = 0U;
  bool              bSame   = true;

  for (int i = 0; i < kRounds; i++) {
    const Version Decoded =
      SwvkDeviceCapabilities::decodeDriverVersion(VK_DRIVER_ID_MESA_RADV, encoded);

    bSame    = bSame
               && Decoded
               == Version(VK_API_VERSION_MAJOR(encoded),
                          VK_API_VERSION_MINOR(encoded),
                          VK_API_VERSION_PATCH(encoded));
    encoded += kStep;
  }

  checker.check(bSame, "other driver versions match the Vulkan version macros");
}

auto run() -> int {
  test::Checker checker;

  // Listed in an order that the instance has to sort
  driver().devices = {
   integratedDevice(),
   softwareDevice(),
   outdatedDevice(),
   discreteDevice(),
   incompleteDevice(),
  };

  {
    const Rc<SwvkInstance> Instance   = makeInstance();
    const Rc<SwvkAdapter>  Discrete   = Instance->enumAdapters(0U);
    const Rc<SwvkAdapter>  Integrated = Instance->enumAdapters(1U);

    checkInstance(checker, *Instance);

    if (Discrete != nullptr && Integrated != nullptr) {
      checkAdapterInfo(checker, *Discrete, *Integrated);
      checkAdapterMemory(checker, *Discrete);
      checkAdapterFormats(checker, *Discrete);
      checkCapabilities(checker, *Instance, Discrete->handle());
      checkIncompatibleDevices(checker, *Instance);
      checkFilter(checker, *Instance);
    }
  }

  checker.check(driver().instancesDestroyed == 1, "the Vulkan instance is destroyed");

  checkDeviceSets(checker);
  checkDriverVersions(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
