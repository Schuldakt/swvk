/// @file device_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks device creation, device queries and device destruction on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <mutex>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_descriptor_info.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <support/fake_vulkan_queue.hxx>
#include <support/fake_vulkan_shader.hxx>
#include <support/fake_vulkan_shader_ir.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/graphics_state.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <swtor-vk/stats.hxx>
#include <swtor-vk/util.hxx>
#include <sync/signal.hxx>
#include <util/env.hxx>
#include <util/error.hxx>
#include <util/library.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::fake::Device;
using test::fake::driver;
using test::fake::findStruct;
using test::fake::LogicalDevice;
using test::fake::toHandle;

namespace commands        = test::fake::cmd;
namespace descriptor      = test::fake::descriptor;
namespace descriptor_info = test::fake::descriptor_info;
namespace pipeline        = test::fake::pipeline;
namespace submission      = test::fake::queue;

using descriptor::Model;

constexpr VkSampleCountFlags kLocationSampleCounts = VK_SAMPLE_COUNT_2_BIT | VK_SAMPLE_COUNT_4_BIT;

/// @brief Sets the configuration that the next instance reads
void setConfig(const char* config) {
  ::SetEnvironmentVariableA("SWVK_CONFIG", config);
}

/// @returns A queue family with one queue and the given flags
auto queueFamily(VkQueueFlags flags) -> VkQueueFamilyProperties {
  return {
   .queueFlags                  = flags,
   .queueCount                  = 1U,
   .timestampValidBits          = 0U,
   .minImageTransferGranularity = {.width = 1U, .height = 1U, .depth = 1U},
  };
}

/// @returns A driver version the way the Nvidia driver packs it
auto encodeNvidia(uint32t major, uint32t minor, uint32t patch) -> uint32t {
  constexpr uint32t kMajorShift = 22U;
  constexpr uint32t kMinorShift = 14U;
  constexpr uint32t kPatchShift = 6U;

  return (major << kMajorShift) | (minor << kMinorShift) | (patch << kPatchShift);
}

auto makeDevice(VkDriverId driverId, uint32t driverVersion = 0U) -> Device {
  Device device;
  device.driverId      = driverId;
  device.driverVersion = driverVersion;
  return device;
}

/// @brief Turns on the features of the optional extensions, where they are asked for
void enableOptionalFeatures(VkPhysicalDeviceFeatures2& features) {
  if (auto* pLibrary = findStruct<VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT);
      pLibrary != nullptr) {
    pLibrary->graphicsPipelineLibrary = VK_TRUE;
  }

  if (auto* pState = findStruct<VkPhysicalDeviceExtendedDynamicState3FeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT);
      pState != nullptr) {
    pState->extendedDynamicState3SampleLocationsEnable = VK_TRUE;
  }

  if (auto* pBuffer = findStruct<VkPhysicalDeviceDescriptorBufferFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT);
      pBuffer != nullptr) {
    pBuffer->descriptorBuffer = VK_TRUE;
  }

  if (auto* pHeap = findStruct<VkPhysicalDeviceDescriptorHeapFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_FEATURES_EXT);
      pHeap != nullptr) {
    pHeap->descriptorHeap = VK_TRUE;
  }
}

/// @brief Reports the properties that go with the optional features
void enableOptionalProperties(VkPhysicalDeviceProperties2& properties) {
  if (auto* pLibrary = findStruct<VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT>(
        properties.pNext,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT);
      pLibrary != nullptr) {
    pLibrary->graphicsPipelineLibraryIndependentInterpolationDecoration = VK_TRUE;
  }

  if (auto* pLocations = findStruct<VkPhysicalDeviceSampleLocationsPropertiesEXT>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT);
      pLocations != nullptr) {
    pLocations->variableSampleLocations    = VK_TRUE;
    pLocations->sampleLocationSampleCounts = kLocationSampleCounts;
  }

  // The sampler heap needs the size of its descriptors
  descriptor_info::detail::adjustProperties(properties);
}

/// @returns A device with graphics pipeline libraries and sample locations
auto fullDevice() -> Device {
  Device device           = makeDevice(VK_DRIVER_ID_MESA_RADV);
  device.adjustFeatures   = &enableOptionalFeatures;
  device.adjustProperties = &enableOptionalProperties;

  for (const char* szName : dakt::to_array<const char*>({
        VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME,
        VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME,
        VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME,
       })) {
    device.extensions.emplace_back(szName);
  }

  return device;
}

/// Formats that storage images can be read from without a format in the shader
auto untypedLoadFormats() -> dakt::vector<VkFormat>& {
  static dakt::vector<VkFormat> formats;
  return formats;
}

VKAPI_ATTR void VKAPI_CALL getFormatProperties(VkPhysicalDevice     device,
                                               VkFormat             format,
                                               VkFormatProperties2* out) {
  test::fake::detail::getPhysicalDeviceFormatProperties2(device, format, out);

  if (auto* pFormat =
        findStruct<VkFormatProperties3>(out->pNext, VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
      pFormat != nullptr && dakt::ranges::contains(untypedLoadFormats(), format)) {
    pFormat->optimalTilingFeatures |= VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT;
  }
}

VKAPI_ATTR auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  if (dakt::string_view(name) == "vkGetPhysicalDeviceFormatProperties2") {
    return util::functionCast<PFN_vkVoidFunction>(&getFormatProperties);
  }

  return descriptor_info::getInstanceProcAddr(instance, name);
}

/// @brief An instance whose only adapter is the given fake device
struct Setup {
    explicit Setup(const Device& device, const char* config = "") {
      setConfig(config);
      driver().devices = {device};
      instance = makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &getInstanceProcAddr);
      adapter  = instance->enumAdapters(0U);
    }

    Rc<SwvkInstance> instance;
    Rc<SwvkAdapter>  adapter;
};

/// @returns The fake device that was created last
auto lastDevice() -> LogicalDevice& {
  return *driver().logicalDevices.back();
}

/// @returns The performance hints on the given fake device
auto hintsFor(const Device& device, const char* config = "") -> SwvkDevicePerfHints {
  const Setup Fake(device, config);
  return Fake.adapter->createDevice()->perfHints();
}

void checkCreation(test::Checker& checker) {
  const usize Before       = driver().logicalDevices.size();
  const int   iCallsBefore = driver().deviceCreateCalls;
  Device      device       = makeDevice(VK_DRIVER_ID_MESA_RADV);
  device.queues            = {
   queueFamily(VK_QUEUE_GRAPHICS_BIT
               | VK_QUEUE_COMPUTE_BIT
               | VK_QUEUE_TRANSFER_BIT
               | VK_QUEUE_SPARSE_BINDING_BIT),
   queueFamily(VK_QUEUE_COMPUTE_BIT),
   queueFamily(VK_QUEUE_TRANSFER_BIT),
  };

  const Setup            Fake(device);
  const Rc<SwvkDevice>   Created = Fake.adapter->createDevice();
  LogicalDevice&         logical = lastDevice();
  SwvkDeviceCapabilities capabilities(*Fake.instance, Fake.adapter->handle());

  checker.check(
    driver().logicalDevices.size() == Before + 1U && driver().deviceCreateCalls == iCallsBefore + 1,
    "one Vulkan device is created");
  checker.check(toHandle(*logical.physicalDevice) == Fake.adapter->handle(),
                "it is created on the physical device of the adapter");

  const auto Extensions = capabilities.getEnabledExtensions();
  checker.check(!Extensions.empty()
                  && dakt::ranges::equal(
                    logical.enabledExtensions,
                    Extensions,
                    [](const dakt::string& name, const VkExtensionProperties* pExtension) -> bool {
                      return name == vk::extensionName(*pExtension);
                    }),
                "it is created with the extensions of the capabilities");

  dakt::vector<VkStructureType> chain;
  vk::iterChain(capabilities.getFeatures().core.pNext,
                [&chain](const VkBaseInStructure* item) -> void { chain.push_back(item->sType); });
  checker.check(!chain.empty() && logical.featureChain == chain,
                "it is created with the feature structures of the capabilities");
  checker.check(logical.enabledFeatures.geometryShader
                  == VK_TRUE
                  && logical.enabledFeatures.wideLines
                  == VK_FALSE,
                "it is created with the core features of the capabilities");

  checker.check(logical.queues.size()
                  == 2U
                  && logical.queues[0].family
                  == 0U
                  && logical.queues[1].family
                  == 2U
                  && logical.queues[0].priority
                  == 1.0F
                  && logical.queues[1].priority
                  == 1.0F,
                "it is created with the graphics and the transfer queue");

  const SwvkDeviceQueueSet& queues = Created->queues();
  checker.check(queues.graphics.queueHandle
                  == toHandle(logical.queues[0])
                  && queues.graphics.queueFamily
                  == 0U
                  && queues.graphics.queueIndex
                  == 0U
                  && queues.transfer.queueHandle
                  == toHandle(logical.queues[1])
                  && queues.transfer.queueFamily
                  == 2U
                  && queues.transfer.queueIndex
                  == 0U,
                "queue handles and families");
  checker.check(queues.transfer.properties.core.queueFamilyProperties.queueFlags
                  == VK_QUEUE_TRANSFER_BIT,
                "queue family properties");
  checker.check(Created->hasDedicatedTransferQueue(), "a separate transfer queue is dedicated");
  checker.check(Created->getSharingMode().queueFamilies
                  == dakt::array<uint32t, 2>{0U, 2U}
                  && Created->getSharingMode().sharingMode()
                  == VK_SHARING_MODE_CONCURRENT,
                "resources are shared between the two families");

  checker.check(Created->handle()
                  == toHandle(logical)
                  && Created->vkd()->device()
                  == toHandle(logical)
                  && Created->vkd()->vkCreateBuffer
                  != nullptr
                  && Created->vkd()->vkCreateGraphicsPipelines
                  == nullptr,
                "device functions belong to the device, unknown ones are null");
  checker.check(Created->instance()
                  == Fake.instance
                  && Created->adapter()
                  == Fake.adapter
                  && Created->vki()
                  == Fake.instance->vki(),
                "instance and adapter");
  checker.check(&Created->config() != &Fake.instance->options() && Created->debugFlags().isClear(),
                "options are copied, no debug flags by default");
  checker.check(Created->objects().device() == Created.ptr(), "the subsystems know their device");
  checker.check(Created->features().khrSwapchain
                  == VK_TRUE
                  && Created->features().khrMaintenance5.maintenance5
                  == VK_TRUE
                  && Created->properties().vk12.driverID
                  == VK_DRIVER_ID_MESA_RADV,
                "features and properties are those of the capabilities");
}

void checkSharedQueue(test::Checker& checker) {
  const Setup          Fake(makeDevice(VK_DRIVER_ID_MESA_RADV));
  const Rc<SwvkDevice> Created = Fake.adapter->createDevice();

  checker.check(lastDevice().queues.size()
                  == 1U
                  && !Created->hasDedicatedTransferQueue()
                  && Created->queues().transfer.queueHandle
                  == toHandle(lastDevice().queues[0]),
                "with one queue family, transfers use the graphics queue");
  checker.check(Created->getSharingMode().queueFamilies
                  == dakt::array<uint32t, 2>{0U, 0U}
                  && Created->getSharingMode().sharingMode()
                  == VK_SHARING_MODE_EXCLUSIVE,
                "with one queue family, resources are exclusive");
}

void checkForwarding(test::Checker& checker) {
  constexpr auto       kDelta = static_cast<int64t>(test::fake::kGib);

  const Setup          Fake(makeDevice(VK_DRIVER_ID_MESA_RADV));
  const Rc<SwvkDevice> Created = Fake.adapter->createDevice();

  checker.check(Created->getFormatFeatures(VK_FORMAT_R8G8B8A8_UNORM).optimal
                  == VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT
                  && Created->getFormatFeatures(VK_FORMAT_D32_SFLOAT).optimal
                  == 0U,
                "format features");
  checker.check(Created
                    ->getFormatLimits({
                     .format = VK_FORMAT_R8G8B8A8_UNORM,
                     .type   = VK_IMAGE_TYPE_2D,
                     .usage  = VK_IMAGE_USAGE_SAMPLED_BIT,
                    })
                    .has_value()
                  && !Created->getFormatLimits({.format = VK_FORMAT_UNDEFINED}).has_value(),
                "format limits");

  // Memory that is allocated but not used counts as available, so only the used size shows
  Created->notifyMemoryStats(0U, kDelta, kDelta);
  checker.check(Fake.adapter->getMemoryHeapInfo().heaps[0].memoryAllocated == test::fake::kGib,
                "memory statistics reach the adapter");
  Created->notifyMemoryStats(0U, -kDelta, -kDelta);

  Device unified = makeDevice(VK_DRIVER_ID_MESA_RADV);
  unified.heaps.assign(1U, {.size = test::fake::kGib, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT});
  const bool bDiscrete = Created->isUnifiedMemoryArchitecture();
  const bool bUnified  = Setup(unified).adapter->createDevice()->isUnifiedMemoryArchitecture();
  checker.check(!bDiscrete && bUnified, "unified memory");
}

/// @brief Which optional functionality a device ends up using
struct Usable {
    bool               pipelineLibrary                         = false;
    bool               sampleLocations                         = false;
    bool               trackPipelines                          = false;
    bool               descriptorHeap                          = false;
    bool               descriptorBuffer                        = false;

    [[nodiscard]] auto operator==(const Usable&) const -> bool = default;
};

auto usableFor(const Device& device, const char* config = "") -> Usable {
  const Setup          Fake(device, config);
  const Rc<SwvkDevice> Created = Fake.adapter->createDevice();

  return {
   .pipelineLibrary  = Created->canUseGraphicsPipelineLibrary(),
   .sampleLocations  = Created->canUseSampleLocations(kLocationSampleCounts),
   .trackPipelines   = Created->mustTrackPipelineLifetime(),
   .descriptorHeap   = Created->canUseDescriptorHeap(),
   .descriptorBuffer = Created->canUseDescriptorBuffer(),
  };
}

void checkOptionalFeatures(test::Checker& checker) {
  constexpr Usable kFull = {.pipelineLibrary = true, .sampleLocations = true};

  checker.check(usableFor(makeDevice(VK_DRIVER_ID_MESA_RADV)) == Usable{},
                "nothing optional without the extensions");
  checker.check(usableFor(fullDevice()) == kFull,
                "pipeline libraries and sample locations, pipelines not tracked by default");

  checker.check(
    usableFor(fullDevice(), "swvk.trackPipelineLifetime = True")
      == Usable{.pipelineLibrary = true, .sampleLocations = true, .trackPipelines = true},
    "pipelines are tracked on request");
  checker.check(usableFor(fullDevice(), "swvk.trackPipelineLifetime = False") == kFull,
                "pipelines are not tracked if disabled");
  checker.check(usableFor(fullDevice(),
                          "swvk.trackPipelineLifetime = True;"
                          "swvk.enableGraphicsPipelineLibrary = False")
                  == Usable{.sampleLocations = true},
                "without pipeline libraries there is nothing to track");
  checker.check(usableFor(fullDevice(), "swvk.enableGraphicsPipelineLibrary = True") == kFull,
                "pipeline libraries enabled by option");

  Device noProperties           = fullDevice();
  noProperties.adjustProperties = nullptr;
  checker.check(usableFor(noProperties) == Usable{},
                "pipeline libraries need independent interpolation decorations, sample "
                "locations need to be variable");

  Device noDynamicState = fullDevice();
  dakt::erase(noDynamicState.extensions, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
  checker.check(usableFor(noDynamicState) == Usable{.pipelineLibrary = true},
                "sample locations need the dynamic state");

  {
    const Setup          Fake(fullDevice());
    const Rc<SwvkDevice> Created = Fake.adapter->createDevice();
    checker.check(
      Created->canUseSampleLocations(VK_SAMPLE_COUNT_4_BIT)
        && !Created->canUseSampleLocations(VK_SAMPLE_COUNT_4_BIT | VK_SAMPLE_COUNT_8_BIT),
      "every requested sample count has to support sample locations");
    checker.check(!Created->hasCudaInterop(), "no CUDA interop without the extension");
  }

  Device descriptors = fullDevice();
  descriptors.extensions.emplace_back(VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME);
  checker.check(
    usableFor(descriptors)
      == Usable{.pipelineLibrary = true, .sampleLocations = true, .descriptorBuffer = true},
    "descriptor buffers");

  descriptors.extensions.emplace_back(VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME);
  checker.check(
    usableFor(descriptors)
      == Usable{.pipelineLibrary = true, .sampleLocations = true, .descriptorHeap = true},
    "descriptor heaps replace descriptor buffers");
}

void checkShaderStages(test::Checker& checker) {
  constexpr VkPipelineStageFlags kBase = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                                         | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                                         | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  constexpr VkPipelineStageFlags kTessellation =
    VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT
    | VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT;

  Device device = makeDevice(VK_DRIVER_ID_MESA_RADV);

  {
    const Setup Fake(device);
    checker.check(Fake.adapter->createDevice()->getShaderPipelineStages()
                    == (kBase | VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT | kTessellation),
                  "all shader stages");
  }

  device.adjustFeatures = [](VkPhysicalDeviceFeatures2& features) -> void {
    features.features.tessellationShader = VK_FALSE;
  };

  const Setup Fake(device);
  checker.check(Fake.adapter->createDevice()->getShaderPipelineStages()
                  == (kBase | VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT),
                "no tessellation stages without the feature");
}

void checkPerfHints(test::Checker& checker) {
  constexpr uint32t kRadvFused        = VK_MAKE_API_VERSION(0, 25, 3, 99);
  constexpr uint32t kRadvNotFused     = VK_MAKE_API_VERSION(0, 25, 3, 98);

  const auto        WithStencilExport = [](VkDriverId driverId, uint32t version) -> Device {
    Device device = makeDevice(driverId, version);
    device.extensions.emplace_back(VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME);
    return device;
  };

  // Depth-stencil copies
  checker.check(
    hintsFor(WithStencilExport(VK_DRIVER_ID_MESA_RADV, kRadvNotFused)).preferFbDepthStencilCopy
      && !hintsFor(WithStencilExport(VK_DRIVER_ID_MESA_RADV, kRadvFused)).preferFbDepthStencilCopy
      && !hintsFor(makeDevice(VK_DRIVER_ID_MESA_RADV, kRadvNotFused)).preferFbDepthStencilCopy,
    "RADV up to 25.3.98 prefers framebuffer copies if it can export stencil");
  checker.check(
    hintsFor(WithStencilExport(VK_DRIVER_ID_AMD_OPEN_SOURCE, kRadvFused)).preferFbDepthStencilCopy
      && hintsFor(WithStencilExport(VK_DRIVER_ID_AMD_PROPRIETARY, kRadvFused))
           .preferFbDepthStencilCopy
      && !hintsFor(WithStencilExport(VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, 0U))
            .preferFbDepthStencilCopy,
    "the other AMD drivers always do, other vendors never");

  // Nvidia
  const SwvkDevicePerfHints OldNvidia =
    hintsFor(makeDevice(VK_DRIVER_ID_NVIDIA_PROPRIETARY, encodeNvidia(560U, 28U, 2U)));
  const SwvkDevicePerfHints NewNvidia =
    hintsFor(makeDevice(VK_DRIVER_ID_NVIDIA_PROPRIETARY, encodeNvidia(560U, 28U, 3U)));
  const SwvkDevicePerfHints UntestedNvidia =
    hintsFor(makeDevice(VK_DRIVER_ID_NVIDIA_PROPRIETARY, encodeNvidia(621U, 46U, 0U)));
  const SwvkDevicePerfHints TestedNvidia =
    hintsFor(makeDevice(VK_DRIVER_ID_NVIDIA_PROPRIETARY, encodeNvidia(621U, 47U, 0U)));

  checker.check(OldNvidia.renderPassClearFormatBug && !NewNvidia.renderPassClearFormatBug,
                "Nvidia drivers before 560.28.3 have the clear format bug");
  checker.check(OldNvidia.renderPassResolveFormatBug && NewNvidia.renderPassResolveFormatBug,
                "all Nvidia drivers have the resolve format bug");
  checker.check(NewNvidia.renderPassResolveSrgbBug
                  && UntestedNvidia.renderPassResolveSrgbBug
                  && !TestedNvidia.renderPassResolveSrgbBug
                  && TestedNvidia.renderPassResolveFormatBug,
                "sRGB views are resolved correctly from 621.47 on");
  checker.check(NewNvidia.preferComputeMipGen
                  && !NewNvidia.preferDescriptorByteOffsets
                  && !NewNvidia.preferRenderPassOps
                  && !NewNvidia.preferCachedMemory
                  && !NewNvidia.preferFbDepthStencilCopy,
                "other hints on Nvidia");

  // RADV: the fake device has a subgroup size of 32, as GFX10 and later
  const SwvkDevicePerfHints Radv = hintsFor(makeDevice(VK_DRIVER_ID_MESA_RADV));
  checker.check(Radv.preferComputeMipGen
                  && Radv.preferDescriptorByteOffsets
                  && !Radv.renderPassClearFormatBug
                  && !Radv.renderPassResolveFormatBug
                  && !Radv.renderPassResolveSrgbBug
                  && !Radv.preferRenderPassOps
                  && !Radv.preferCachedMemory,
                "hints on RADV");

  Device oldRadeon           = makeDevice(VK_DRIVER_ID_MESA_RADV);
  oldRadeon.adjustProperties = [](VkPhysicalDeviceProperties2& properties) -> void {
    constexpr uint32t kWave64Size = 64U;

    if (auto* pVk13 = findStruct<VkPhysicalDeviceVulkan13Properties>(
          properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES);
        pVk13 != nullptr) {
      pVk13->minSubgroupSize = kWave64Size;
    }
  };
  checker.check(!hintsFor(oldRadeon).preferComputeMipGen,
                "no compute mip generation on RADV before GFX10");

  const SwvkDevicePerfHints Amd = hintsFor(makeDevice(VK_DRIVER_ID_AMD_PROPRIETARY));
  checker.check(Amd.preferDescriptorByteOffsets && !Amd.preferComputeMipGen,
                "hints on the proprietary AMD driver");

  // Tilers
  constexpr auto kTilers = dakt::to_array<VkDriverId>({
   VK_DRIVER_ID_MESA_TURNIP,
   VK_DRIVER_ID_QUALCOMM_PROPRIETARY,
   VK_DRIVER_ID_MESA_HONEYKRISP,
   VK_DRIVER_ID_MOLTENVK,
   VK_DRIVER_ID_MESA_PANVK,
   VK_DRIVER_ID_ARM_PROPRIETARY,
   VK_DRIVER_ID_MESA_V3DV,
   VK_DRIVER_ID_BROADCOM_PROPRIETARY,
   VK_DRIVER_ID_IMAGINATION_OPEN_SOURCE_MESA,
   VK_DRIVER_ID_IMAGINATION_PROPRIETARY,
   VK_DRIVER_ID_MESA_KOSMICKRISP,
  });

  for (const VkDriverId Driver : kTilers) {
    const SwvkDevicePerfHints Hints = hintsFor(makeDevice(Driver));
    checker.check(
      Hints.preferRenderPassOps && Hints.preferCachedMemory && !Hints.preferComputeMipGen,
      "hints on tilers");
  }

  const SwvkDevicePerfHints Forced =
    hintsFor(makeDevice(VK_DRIVER_ID_MESA_RADV), "swvk.tilerMode = True");
  const SwvkDevicePerfHints Disabled =
    hintsFor(makeDevice(VK_DRIVER_ID_MESA_TURNIP), "swvk.tilerMode = False");
  checker.check(Forced.preferRenderPassOps
                  && Forced.preferCachedMemory
                  && !Disabled.preferRenderPassOps
                  && !Disabled.preferCachedMemory,
                "the option overrides the tiler detection");
}

void checkStatCounters(test::Checker& checker) {
  const Setup          Fake(makeDevice(VK_DRIVER_ID_MESA_RADV));
  const Rc<SwvkDevice> Created = Fake.adapter->createDevice();

  checker.check(Created->getStatCounters().getCtr(SwvkStatCounter::kQueueSubmitCount) == 0U,
                "counters start at zero");

  Created->addStatCtr(SwvkStatCounter::kQueueSubmitCount, 3U);
  Created->addStatCtr(SwvkStatCounter::kQueueSubmitCount, 1U);
  Created->addStatCtr(SwvkStatCounter::kGpuSyncCount, 2U);

  // Reading twice also shows that the lock is released
  checker.check(Created->getStatCounters().getCtr(SwvkStatCounter::kQueueSubmitCount)
                  == 4U
                  && Created->getStatCounters().getCtr(SwvkStatCounter::kGpuSyncCount)
                  == 2U
                  && Created->getStatCounters().getCtr(SwvkStatCounter::kCmdDrawCalls)
                  == 0U,
                "counters add up");
}

void checkLifetime(test::Checker& checker) {
  const int      iInstancesDestroyed = driver().instancesDestroyed;
  Rc<SwvkDevice> device;

  {
    const Setup Fake(makeDevice(VK_DRIVER_ID_MESA_RADV));
    device = Fake.adapter->createDevice();
  }

  LogicalDevice& logical = lastDevice();

  checker.check(driver().instancesDestroyed == iInstancesDestroyed, "a device keeps its instance");

  device->waitForIdle();
  checker.check(logical.waitIdleCalls == 1, "waitForIdle waits for the Vulkan device");

  // Only logged, as upstream
  logical.waitIdleResult = VK_ERROR_DEVICE_LOST;
  device->waitForIdle();
  checker.check(logical.waitIdleCalls == 2 && logical.destroyCalls == 0,
                "a failed wait is not fatal");

  const Rc<SwvkDevice> Second = device;
  device                      = nullptr;
  checker.check(logical.destroyCalls == 0, "a device lives as long as it is referenced");
}

void checkDestruction(test::Checker& checker) {
  const int      iInstancesDestroyed = driver().instancesDestroyed;
  LogicalDevice* pLogical            = nullptr;

  {
    const Setup          Fake(makeDevice(VK_DRIVER_ID_MESA_RADV));
    const Rc<SwvkDevice> Created = Fake.adapter->createDevice();
    pLogical                     = &lastDevice();
  }

  checker.check(pLogical->waitIdleCalls == 1 && pLogical->destroyCalls == 1,
                "the device is waited for and destroyed once");
  checker.check(driver().instancesDestroyed == iInstancesDestroyed + 1,
                "the instance is destroyed with its last user");
}

/// @brief One Vulkan instance stays if the driver is Nvidia's
///
/// This is once per process, so it has to come before every other device with that driver.
void checkKeptInstance(test::Checker& checker) {
  const auto DestroyedWith = [](VkDriverId driverId) -> int {
    const int iBefore = driver().instancesDestroyed;
    static_cast<void>(Setup(makeDevice(driverId)).adapter->createDevice());
    return driver().instancesDestroyed - iBefore;
  };

  {
    const int   iBefore = driver().instancesDestroyed;
    const Setup Unused(makeDevice(VK_DRIVER_ID_NVIDIA_PROPRIETARY));
    checker.check(driver().instancesDestroyed == iBefore, "an instance without a device lives");
  }

  checker.check(DestroyedWith(VK_DRIVER_ID_AMD_PROPRIETARY) == 1,
                "other drivers can stop their threads");
  checker.check(DestroyedWith(VK_DRIVER_ID_NVIDIA_PROPRIETARY) == 0,
                "the first instance with a device of Nvidia's driver stays");
  checker.check(DestroyedWith(VK_DRIVER_ID_NVIDIA_PROPRIETARY) == 1,
                "the second one does not have to");
}

void checkSafeMode(test::Checker& checker) {
  const Setup Fake(makeDevice(VK_DRIVER_ID_MESA_RADV));
  const usize DeviceCount       = driver().logicalDevices.size();

  driver().deviceCreateCalls    = 0;
  driver().deviceCreateFailures = 1;

  {
    const Rc<SwvkDevice> Created = Fake.adapter->createDevice();
    checker.check(Created
                    != nullptr
                    && driver().deviceCreateCalls
                    == 2
                    && driver().logicalDevices.size()
                    == DeviceCount
                    + 1U
                    && Created->handle()
                    == toHandle(lastDevice()),
                  "creation is tried again in safe mode");
  }

  driver().deviceCreateCalls    = 0;
  driver().deviceCreateFailures = 2;

  dakt::string message;

  try {
    const Rc<SwvkDevice> Created = Fake.adapter->createDevice();
  } catch (const SwvkError& error) {
    message = error.msg();
  }

  checker.check(message
                  == "Failed to initialize SWVK device."
                  && driver().deviceCreateCalls
                  == 2
                  && driver().logicalDevices.size()
                  == DeviceCount
                  + 1U,
                "if safe mode fails as well, an error is thrown");
}

/// @brief Checks the sampler pool of the device, with the functions that every fake device has
void checkSamplers(test::Checker& checker) {
  // The fake device has no mapped video memory, so the sampler heap is in a chunk of system memory:
  // its buffer, the memory of the chunk and the global buffer of the chunk
  constexpr usize kHeapObjects = 3U;

  Device          buffer;
  Device          heap;
  descriptor_info::enableBuffer(buffer);
  descriptor_info::enableHeap(heap);

  for (const Device& device : {Device(), buffer, heap}) {
    {
      const Setup          Fake(device);
      const Rc<SwvkDevice> Created = Fake.adapter->createDevice();
      const bool           bHeap   = Created->canUseDescriptorHeap();
      const bool           bLegacy = !bHeap && !Created->canUseDescriptorBuffer();

      checker.check(Created->getSamplerStats().liveCount == 1U, "there is a default sampler");

      SwvkSamplerKey key;
      key.setAniso(4U);

      const Rc<SwvkSampler> Sampler = Created->createSampler(key);
      checker.check(Sampler->key().eq(key)
                      && Created->createSampler(key)
                      == Sampler
                      && Created->objects().samplerPool().createSampler(key)
                      == Sampler
                      && Created->getSamplerStats().liveCount
                      == 2U,
                    "samplers come from the pool of the device");

      const SwvkSamplerDescriptorSet      Set  = Created->getSamplerDescriptorSet();
      const SwvkDescriptorHeapBindingInfo Heap = Created->getSamplerDescriptorHeap();
      checker.check(
        (Set.set != VK_NULL_HANDLE) == bLegacy && (Set.layout == VK_NULL_HANDLE) == bHeap,
        "the sampler set is for the legacy model, its layout not for heaps");
      checker.check((Heap.buffer == VK_NULL_HANDLE)
                      == bLegacy
                      && (Heap.gpuAddress == 0U)
                      == bLegacy
                      && (Heap.bufferSize == 0U)
                      == bLegacy,
                    "the other models have a sampler heap");
      checker.check(lastDevice().allocations.size() == (bLegacy ? 0U : kHeapObjects),
                    "nothing else is allocated for a new device");
    }

    checker.check(lastDevice().allocations.empty(), "the sampler heap is freed with the device");
  }
}

/// @brief What the devices for the shader options report
struct Reported {
    using CoreFeatures                             = VkPhysicalDeviceFeatures;
    using Vk11Features                             = VkPhysicalDeviceVulkan11Features;
    using Vk12Features                             = VkPhysicalDeviceVulkan12Features;
    using Properties                               = VkPhysicalDeviceVulkan12Properties;

    /// Features that are not supported, if not null
    VkBool32 CoreFeatures::* noCoreFeature         = nullptr;
    VkBool32 Vk11Features::* noVk11Feature         = nullptr;
    VkBool32 Vk12Features::* noVk12Feature         = nullptr;
    /// The only float control that is supported, if not null
    VkBool32 Properties::*            floatControl = nullptr;
    VkShaderFloatControlsIndependence rounding     = VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE;
    VkShaderFloatControlsIndependence denorms      = VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE;

    uint32t                           intelArchitecture = 0U;
    uint32t                           uniformBufferSize = 0U;
    /// Per shader stage
    uint32t      uniformBufferCount                     = 0U;
    VkDeviceSize storageBufferAlignment                 = 0U;
};

auto reported() -> Reported& {
  static Reported instance;
  return instance;
}

void adjustShaderFeatures(VkPhysicalDeviceFeatures2& features) {
  const Reported& fake = reported();

  if (fake.noCoreFeature != nullptr) {
    features.features.*fake.noCoreFeature = VK_FALSE;
  }

  if (auto* pVk11 = findStruct<VkPhysicalDeviceVulkan11Features>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES);
      pVk11 != nullptr && fake.noVk11Feature != nullptr) {
    pVk11->*fake.noVk11Feature = VK_FALSE;
  }

  if (auto* pVk12 = findStruct<VkPhysicalDeviceVulkan12Features>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
      pVk12 != nullptr && fake.noVk12Feature != nullptr) {
    pVk12->*fake.noVk12Feature = VK_FALSE;
  }

  if (auto* pChains = findStruct<VkPhysicalDeviceRawAccessChainsFeaturesNV>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAW_ACCESS_CHAINS_FEATURES_NV);
      pChains != nullptr) {
    pChains->shaderRawAccessChains = VK_TRUE;
  }

  if (auto* pControls = findStruct<VkPhysicalDeviceShaderFloatControls2FeaturesKHR>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT_CONTROLS_2_FEATURES_KHR);
      pControls != nullptr) {
    pControls->shaderFloatControls2 = VK_TRUE;
  }

  // Only devices with the extension are asked for this
  descriptor_info::detail::adjustFeatures(features);
}

void adjustShaderProperties(VkPhysicalDeviceProperties2& properties) {
  const Reported&         fake               = reported();
  VkPhysicalDeviceLimits& limits             = properties.properties.limits;

  limits.maxUniformBufferRange               = fake.uniformBufferSize;
  limits.maxPerStageDescriptorUniformBuffers = fake.uniformBufferCount;
  limits.minStorageBufferOffsetAlignment     = fake.storageBufferAlignment;

  if (auto* pVk12 = findStruct<VkPhysicalDeviceVulkan12Properties>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES);
      pVk12 != nullptr) {
    pVk12->roundingModeIndependence   = fake.rounding;
    pVk12->denormBehaviorIndependence = fake.denorms;

    if (fake.floatControl != nullptr) {
      pVk12->*fake.floatControl = VK_TRUE;
    }
  }

  if (auto* pIntel = findStruct<VkPhysicalDeviceInfoPropertiesINTEL>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INFO_PROPERTIES_INTEL);
      pIntel != nullptr) {
    pIntel->deviceIpVersionArch = fake.intelArchitecture;
  }

  descriptor_info::detail::adjustProperties(properties);
}

/// @returns The shader options on a device that reports what @ref reported says
auto optionsFor(VkDriverId                 driverId,
                uint32t                    driverVersion = 0U,
                dakt::vector<dakt::string> extensions    = {},
                const char*                config        = "") -> SwvkShaderOptions {
  Device device           = makeDevice(driverId, driverVersion);
  device.adjustFeatures   = &adjustShaderFeatures;
  device.adjustProperties = &adjustShaderProperties;
  device.extensions.insert(device.extensions.end(), extensions.begin(), extensions.end());

  const Setup Fake(device, config);
  return Fake.adapter->createDevice()->getShaderCompileOptions();
}

/// Flags that do not depend on the driver, with every feature of core Vulkan
constexpr SwvkShaderCompileFlags kCommonFlags = {
 SwvkShaderCompileFlag::kSupports16BitArithmetic,
 SwvkShaderCompileFlag::kSupportsSubDwordPushData,
 SwvkShaderCompileFlag::kTypedR32LoadRequiresFormat,
};

/// @brief Checks the flags that depend on the driver and its version
void checkShaderDrivers(test::Checker& checker) {
  using enum SwvkShaderCompileFlag;
  using enum SwvkShaderSpirvFlag;

  struct Case {
      VkDriverId             driverId      = VK_DRIVER_ID_MESA_RADV;
      uint32t                driverVersion = 0U;
      SwvkShaderCompileFlags flags;
      bool                   pointSize = false;
  };

  constexpr uint32t            kAnvBroken = VK_MAKE_API_VERSION(0, 25, 0, 2);
  constexpr uint32t            kAnvFixed  = VK_MAKE_API_VERSION(0, 25, 0, 3);
  const uint32t                OldNvidia  = encodeNvidia(579U, 255U, 0U);
  const uint32t                NewNvidia  = encodeNvidia(580U, 0U, 0U);

  const SwvkShaderCompileFlags Lowered(kLowerFtoI, kLowerF32toF16);

  // clang-format off
  const auto Cases = dakt::to_array<Case>({
    {.driverId = VK_DRIVER_ID_MESA_RADV, .flags = kLowerInBoundsCbvToBda},
    {.driverId = VK_DRIVER_ID_AMD_OPEN_SOURCE, .flags = Lowered | kLowerInBoundsCbvToBda | kLowerConstantArrays},
    {.driverId = VK_DRIVER_ID_AMD_PROPRIETARY, .flags = Lowered | kLowerInBoundsCbvToBda | kLowerConstantArrays},
    {.driverId = VK_DRIVER_ID_NVIDIA_PROPRIETARY, .driverVersion = OldNvidia, .flags = Lowered | kLowerConstantArrays | kLowerItoF},
    {.driverId = VK_DRIVER_ID_NVIDIA_PROPRIETARY, .driverVersion = NewNvidia, .flags = Lowered | kLowerConstantArrays},
    {.driverId = VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, .driverVersion = kAnvBroken, .flags = Lowered | kLowerSinCos, .pointSize = true},
    {.driverId = VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, .driverVersion = kAnvFixed, .flags = Lowered | kLowerSinCos},
    {.driverId = VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, .flags = Lowered | kLowerSinCos | kLowerConstantArrays},
    {.driverId = VK_DRIVER_ID_MESA_NVK, .flags = Lowered},
    {.driverId = VK_DRIVER_ID_MESA_TURNIP, .flags = Lowered},
    {.driverId = VK_DRIVER_ID_MESA_HONEYKRISP, .flags = Lowered},
    {.driverId = VK_DRIVER_ID_MESA_LLVMPIPE, .flags = Lowered},
    {.driverId = VK_DRIVER_ID_QUALCOMM_PROPRIETARY, .flags = Lowered | kLowerConstantArrays},
  });
  // clang-format on

  for (const Case& test : Cases) {
    const SwvkShaderOptions    Options = optionsFor(test.driverId, test.driverVersion);
    const SwvkShaderSpirvFlags Spirv =
      test.pointSize ? SwvkShaderSpirvFlags(kSupportsResourceIndexing, kExportPointSize)
                     : SwvkShaderSpirvFlags(kSupportsResourceIndexing);

    checker.check(Options.flags.raw() == (kCommonFlags | test.flags).raw(),
                  "compile flags of a driver");
    checker.check(Options.spirv.raw() == Spirv.raw(), "SPIR-V flags of a driver");
  }
}

/// @brief Checks the approximation of sin and cos, which Intel GPUs before Xe3 need
void checkSinCos(test::Checker& checker) {
  constexpr uint32t kXe2     = 29U;
  constexpr uint32t kXe3     = 30U;

  const auto        LowersOn = [](VkDriverId driverId, uint32t arch, const char* config) -> bool {
    reported().intelArchitecture = arch;
    return optionsFor(driverId, 0U, {VK_INTEL_DEVICE_INFO_EXTENSION_NAME}, config)
      .flags.test(SwvkShaderCompileFlag::kLowerSinCos);
  };

  for (const VkDriverId Driver :
       {VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS}) {
    checker.check(LowersOn(Driver, kXe2, "") && !LowersOn(Driver, kXe3, ""),
                  "sin and cos are lowered up to Xe2");
    checker.check(!LowersOn(Driver, kXe2, "swvk.lowerSinCos = False")
                    && LowersOn(Driver, kXe3, "swvk.lowerSinCos = True"),
                  "the option overrides the architecture");
  }

  checker.check(!LowersOn(VK_DRIVER_ID_MESA_RADV, kXe2, "")
                  && LowersOn(VK_DRIVER_ID_MESA_RADV, kXe2, "swvk.lowerSinCos = True"),
                "other drivers only lower them on request");

  reported() = {};
}

/// @brief Checks the flags that depend on features and formats
void checkShaderFeatures(test::Checker& checker) {
  using enum SwvkShaderCompileFlag;
  using enum SwvkShaderSpirvFlag;
  using Core                   = VkPhysicalDeviceFeatures;
  using Vk11                   = VkPhysicalDeviceVulkan11Features;
  using Vk12                   = VkPhysicalDeviceVulkan12Features;

  constexpr VkDriverId kRadv   = VK_DRIVER_ID_MESA_RADV;

  // Sampled images are left out, since the backend requires that feature
  constexpr auto kCoreIndexing = dakt::to_array<VkBool32 Core::*>({
   &Core::shaderUniformBufferArrayDynamicIndexing,
   &Core::shaderStorageBufferArrayDynamicIndexing,
   &Core::shaderStorageImageArrayDynamicIndexing,
  });
  constexpr auto kVk12Indexing = dakt::to_array<VkBool32 Vk12::*>({
   &Vk12::shaderUniformTexelBufferArrayDynamicIndexing,
   &Vk12::shaderStorageTexelBufferArrayDynamicIndexing,
   &Vk12::shaderUniformBufferArrayNonUniformIndexing,
   &Vk12::shaderSampledImageArrayNonUniformIndexing,
   &Vk12::shaderStorageBufferArrayNonUniformIndexing,
   &Vk12::shaderStorageImageArrayNonUniformIndexing,
   &Vk12::shaderUniformTexelBufferArrayNonUniformIndexing,
   &Vk12::shaderStorageTexelBufferArrayNonUniformIndexing,
  });

  for (VkBool32 Core::* pFeature : kCoreIndexing) {
    reported().noCoreFeature = pFeature;
    checker.check(optionsFor(kRadv).spirv.isClear(), "resource indexing needs every core feature");
  }

  reported() = {};

  for (VkBool32 Vk12::* pFeature : kVk12Indexing) {
    reported().noVk12Feature = pFeature;
    checker.check(optionsFor(kRadv).spirv.isClear(),
                  "resource indexing needs every Vulkan 1.2 feature");
  }

  checker.check(optionsFor(kRadv, 0U, {VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME}).spirv.raw()
                  == SwvkShaderSpirvFlags(kSupportsDescriptorHeap, kSupportsResourceIndexing).raw(),
                "descriptor heaps bring resource indexing with them");

  reported().noVk12Feature = &Vk12::shaderFloat16;
  checker.check(!optionsFor(kRadv).flags.test(kSupports16BitArithmetic), "no 16-bit arithmetic");
  reported().noVk12Feature = &Vk12::storagePushConstant8;
  checker.check(!optionsFor(kRadv).flags.test(kSupportsSubDwordPushData), "no 8-bit push data");
  reported()               = {};
  reported().noVk11Feature = &Vk11::storagePushConstant16;
  checker.check(!optionsFor(kRadv).flags.test(kSupportsSubDwordPushData), "no 16-bit push data");
  reported()                       = {};

  const dakt::vector<VkFormat> R32 = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT};
  untypedLoadFormats()             = R32;
  checker.check(!optionsFor(kRadv).flags.test(kTypedR32LoadRequiresFormat),
                "storage images can be read without a format");

  for (const VkFormat Format : R32) {
    untypedLoadFormats() = R32;
    dakt::erase(untypedLoadFormats(), Format);
    checker.check(optionsFor(kRadv).flags.test(kTypedR32LoadRequiresFormat),
                  "all three formats have to support it");
  }

  untypedLoadFormats().clear();

  const auto SpirvWith = [](const char* extension, const char* config) -> uint32t {
    return optionsFor(kRadv, 0U, {extension}, config).spirv.raw();
  };
  const SwvkShaderSpirvFlags Base = kSupportsResourceIndexing;

  checker.check(
    SpirvWith(VK_NV_RAW_ACCESS_CHAINS_EXTENSION_NAME, "")
      == (Base | kSupportsNvRawAccessChains).raw()
      && SpirvWith(VK_NV_RAW_ACCESS_CHAINS_EXTENSION_NAME, "swvk.enableNvRawAccessChains = False")
      == Base.raw(),
    "raw access chains");
  checker.check(SpirvWith(VK_KHR_SHADER_FLOAT_CONTROLS_2_EXTENSION_NAME, "")
                  == (Base | kSupportsFloatControls2).raw(),
                "float controls 2");
  checker.check(optionsFor(kRadv, 0U, {}, "swvk.zeroShaderScratchMemory = True").spirv.raw()
                  == (Base | kZeroScratchMemory).raw(),
                "scratch memory is cleared on request");
}

/// @brief Checks the flags for float controls, one property at a time
void checkFloatControls(test::Checker& checker) {
  using enum SwvkShaderSpirvFlag;
  using Properties                    = VkPhysicalDeviceVulkan12Properties;

  // In the order of the flags, which starts with this bit
  constexpr uint32t          kFirst   = 2U;
  constexpr auto             kEntries = dakt::to_array<VkBool32 Properties::*>({
   &Properties::shaderSignedZeroInfNanPreserveFloat16,
   &Properties::shaderSignedZeroInfNanPreserveFloat32,
   &Properties::shaderSignedZeroInfNanPreserveFloat64,
   &Properties::shaderRoundingModeRTEFloat16,
   &Properties::shaderRoundingModeRTEFloat32,
   &Properties::shaderRoundingModeRTEFloat64,
   &Properties::shaderRoundingModeRTZFloat16,
   &Properties::shaderRoundingModeRTZFloat32,
   &Properties::shaderRoundingModeRTZFloat64,
   &Properties::shaderDenormFlushToZeroFloat16,
   &Properties::shaderDenormFlushToZeroFloat32,
   &Properties::shaderDenormFlushToZeroFloat64,
   &Properties::shaderDenormPreserveFloat16,
   &Properties::shaderDenormPreserveFloat32,
   &Properties::shaderDenormPreserveFloat64,
  });

  const SwvkShaderSpirvFlags Base     = kSupportsResourceIndexing;

  for (uint32t i = 0U; i < kEntries.size(); i++) {
    reported().floatControl = kEntries[i];
    checker.check(optionsFor(VK_DRIVER_ID_MESA_RADV).spirv.raw()
                    == (Base.raw() | (1U << (kFirst + i))),
                  "a float control sets its own flag");
  }

  reported() = {};

  for (const VkShaderFloatControlsIndependence Mode :
       {VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_32_BIT_ONLY,
        VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_ALL}) {
    reported()          = {};
    reported().rounding = Mode;
    checker.check(optionsFor(VK_DRIVER_ID_MESA_RADV).spirv.raw()
                    == (Base | kIndependentRoundMode).raw(),
                  "independent rounding modes");

    reported()         = {};
    reported().denorms = Mode;
    checker.check(optionsFor(VK_DRIVER_ID_MESA_RADV).spirv.raw()
                    == (Base | kIndependentDenormMode).raw(),
                  "independent denorm modes");
  }

  reported() = {};
}

void checkShaderLimits(test::Checker& checker) {
  constexpr uint32t kSize           = 65'536U;
  constexpr uint32t kAlignment      = 16U;
  constexpr uint32t kSlots          = 128U;

  reported().uniformBufferSize      = kSize;
  reported().storageBufferAlignment = kAlignment;
  reported().uniformBufferCount     = kSlots;

  const SwvkShaderOptions Unlimited = optionsFor(VK_DRIVER_ID_MESA_RADV);
  checker.check(Unlimited.maxUniformBufferSize
                  == kSize
                  && Unlimited.minStorageBufferAlignment
                  == kAlignment
                  && Unlimited.builtInPushDataOffset
                  == 0U,
                "limits are forwarded");
  checker.check(Unlimited.maxUniformBufferCount == -1, "enough uniform buffers for every slot");

  reported().uniformBufferCount = kSlots - 1U;
  checker.check(
    optionsFor(VK_DRIVER_ID_MESA_RADV).maxUniformBufferCount == static_cast<int32t>(kSlots) - 1,
    "fewer uniform buffers than slots");
  reported() = {};
}

/// @brief A shader that only has flags
class FlagShader final : public SwvkShader {

  public:
    explicit FlagShader(SwvkShaderFlags flags)
        : m_flags(flags) {}

    [[nodiscard]] auto getLayout() -> SwvkPipelineLayoutBuilder override {
      return SwvkPipelineLayoutBuilder(VK_SHADER_STAGE_FRAGMENT_BIT);
    }

    [[nodiscard]] auto getShaderMetadata() -> SwvkShaderMetadata override {
      SwvkShaderMetadata result;
      result.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
      result.flags = m_flags;
      return result;
    }

    void               compile() override {}

    [[nodiscard]] auto getCode(const SwvkShaderBindingMap* /*bindings*/,
                               const SwvkShaderLinkage* /*linkage*/) -> SpirvCodeBuffer override {
      return {};
    }

    void               dump(dakt::ostream& /*outputStream*/) override {}

    [[nodiscard]] auto debugName() -> dakt::string override { return "flags"; }

  private:
    SwvkShaderFlags m_flags;
};

void checkMixedSamples(test::Checker& checker) {
  const Rc<SwvkShader> WithMask = makeRc<FlagShader>(SwvkShaderFlag::kUsesSampleMask);
  const Rc<SwvkShader> Without =
    makeRc<FlagShader>(~SwvkShaderFlags(SwvkShaderFlag::kUsesSampleMask));

  for (const char* szExtension : {VK_AMD_MIXED_ATTACHMENT_SAMPLES_EXTENSION_NAME,
                                  VK_NV_FRAMEBUFFER_MIXED_SAMPLES_EXTENSION_NAME}) {
    Device device = makeDevice(VK_DRIVER_ID_MESA_RADV);
    device.extensions.emplace_back(szExtension);

    const Setup          Fake(device);
    const Rc<SwvkDevice> Created = Fake.adapter->createDevice();
    checker.check(Created->canUseMixedSamples(WithMask), "either extension allows mixed samples");
    checker.check(!Created->canUseMixedSamples(Without) && !Created->canUseMixedSamples(nullptr),
                  "only for shaders that use the sample mask");
  }

  const Setup Fake(makeDevice(VK_DRIVER_ID_MESA_RADV));
  checker.check(!Fake.adapter->createDevice()->canUseMixedSamples(WithMask),
                "no mixed samples without an extension");
}

// The pipeline manager and the built-in pipelines. These run with the fakes that record pipelines
// and layouts, which run() installs first.

/// How long to wait for a compiler thread before the test fails
constexpr auto kTimeout = dakt::chrono::seconds(30);

/// All stages of the built-in graphics pipelines
constexpr VkShaderStageFlags kVertexAndFragment =
  VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

constexpr auto kModels = dakt::to_array<Model>({
 Model::kLegacy,
 Model::kBuffer,
 Model::kHeap,
});

/// @brief Set while creating the layout for specialization data fails
auto specLayoutFails() -> bool& {
  static bool instance = false;
  return instance;
}

/// Fails only for the layout of the pipeline manager, not for that of the sampler pool
VKAPI_ATTR auto VKAPI_CALL createSetLayout(VkDevice                               device,
                                           const VkDescriptorSetLayoutCreateInfo* info,
                                           const VkAllocationCallbacks*           allocator,
                                           VkDescriptorSetLayout*                 out) -> VkResult {
  const bool bSpecData =
    info->bindingCount == 1U && info->pBindings->stageFlags == VK_SHADER_STAGE_ALL_GRAPHICS;

  if (bSpecData && specLayoutFails()) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }

  return descriptor::detail::createDescriptorSetLayout(device, info, allocator, out);
}

/// @brief Called before a device is waited for, if it is not empty
auto onWaitIdle() -> dakt::function<void()>& {
  static dakt::function<void()> instance;
  return instance;
}

VKAPI_ATTR auto VKAPI_CALL deviceWaitIdle(VkDevice device) -> VkResult {
  if (onWaitIdle()) {
    onWaitIdle()();
  }

  return test::fake::detail::deviceWaitIdle(device);
}

/// @brief Replaces the functions of the earlier checks by those that record pipelines
void installPipelineFakes() {
  // The first function of a name is the one that is used
  driver().extraDeviceFunctions.clear();

  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {"vkCreateDescriptorSetLayout", util::functionCast<PFN_vkVoidFunction>(&createSetLayout)},
   {           "vkDeviceWaitIdle",  util::functionCast<PFN_vkVoidFunction>(&deviceWaitIdle)},
  }));

  pipeline::install();
}

auto makeShader(VkShaderStageFlagBits stage) -> Rc<SwvkShader> {
  SwvkShaderMetadata metadata;
  metadata.stage = stage;
  metadata.flags = SwvkShaderFlag::kExportsPosition;
  return makeRc<pipeline::TestShader>(metadata);
}

/// @brief Waits until the compiler threads have done @p count tasks
/// @returns Whether that happened in time
auto waitForTasks(SwvkDevice& device, uint64t count) -> bool {
  const auto Deadline = dakt::chrono::steady_clock::now() + kTimeout;

  while (device.getStatCounters().getCtr(SwvkStatCounter::kPipeTasksDone) < count) {
    if (dakt::chrono::steady_clock::now() > Deadline) {
      return false;
    }

    this_thread::yield();
  }

  return true;
}

/// Pipeline counters of a device: graphics, libraries, compute, done and all tasks
constexpr usize kCounterCount = 5U;
using PipelineCounters        = dakt::array<uint64t, kCounterCount>;

/// @returns The pipeline counters of a device
auto pipelineCounters(SwvkDevice& device) -> PipelineCounters {
  const SwvkStatCounters Counters = device.getStatCounters();

  return {
   Counters.getCtr(SwvkStatCounter::kPipeCountGraphics),
   Counters.getCtr(SwvkStatCounter::kPipeCountLibrary),
   Counters.getCtr(SwvkStatCounter::kPipeCountCompute),
   Counters.getCtr(SwvkStatCounter::kPipeTasksDone),
   Counters.getCtr(SwvkStatCounter::kPipeTasksTotal),
  };
}

void checkPipelineCounters(test::Checker& checker) {
  const Rc<SwvkDevice> Created = pipeline::makeDevice();
  checker.check(pipelineCounters(*Created) == PipelineCounters{},
                "a new device has not compiled anything");

  const Rc<SwvkShader> Vs = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
  const Rc<SwvkShader> Fs = makeShader(VK_SHADER_STAGE_FRAGMENT_BIT);

  Created->registerShader(Vs);
  Created->registerShader(Fs);
  Created->registerShader(makeShader(VK_SHADER_STAGE_COMPUTE_BIT));
  checker.check(waitForTasks(*Created, 3U), "registered shaders are compiled");
  checker.check(pipelineCounters(*Created) == PipelineCounters{0U, 2U, 1U, 3U, 3U},
                "libraries, compute pipelines and tasks are counted");

  SwvkGraphicsPipelineStateInfo state;
  state.ia = SwvkIaInfo(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE, 0U);
  state.rs = SwvkRsInfo(VK_TRUE,
                        VK_POLYGON_MODE_FILL,
                        0U,
                        VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
                        VK_FALSE,
                        VK_LINE_RASTERIZATION_MODE_DEFAULT);
  state.ms = SwvkMsInfo(VK_SAMPLE_COUNT_1_BIT, 1U, VK_FALSE);

  auto* pPipeline =
    Created->objects().pipelineManager().createGraphicsPipeline({.vs = Vs, .fs = Fs});
  const bool bCreated = pPipeline->getPipelineHandle(state).handle != VK_NULL_HANDLE;
  checker.check(bCreated && waitForTasks(*Created, 4U), "an optimized pipeline is compiled");
  checker.check(pipelineCounters(*Created) == PipelineCounters{1U, 2U, 1U, 4U, 4U},
                "graphics pipelines are counted");

  Created->addStatCtr(SwvkStatCounter::kQueueSubmitCount, 2U);
  checker.check(Created->getStatCounters().getCtr(SwvkStatCounter::kQueueSubmitCount)
                  == 2U
                  && pipelineCounters(*Created)
                  == PipelineCounters{1U, 2U, 1U, 4U, 4U},
                "the other counters are kept next to them");
}

void checkShaderForwarding(test::Checker& checker) {
  for (const Model Used : kModels) {
    const Rc<SwvkDevice> Created = pipeline::makeDevice({.model = Used});
    SwvkPipelineManager& manager = Created->objects().pipelineManager();

    checker.check(Created->getSpecDataSetLayout()
                    == manager.getSpecDataSetLayout()
                    && (Created->getSpecDataSetLayout() == VK_NULL_HANDLE)
                    == (Used == Model::kHeap),
                  "layout for specialization data");

    const DWORD           dwThread = ::GetCurrentThreadId();
    dakt::atomic<uint32t> onWorker = {0U};

    pipeline::state().onCreate     = [&onWorker, dwThread](const pipeline::Record&) -> void {
      onWorker += ::GetCurrentThreadId() != dwThread ? 1U : 0U;
    };

    const Rc<SwvkShader> Registered = makeShader(VK_SHADER_STAGE_VERTEX_BIT);
    const Rc<SwvkShader> Requested  = makeShader(VK_SHADER_STAGE_COMPUTE_BIT);

    Created->registerShader(Registered);
    checker.check(waitForTasks(*Created, 1U) && !Registered->needsCompile(),
                  "a registered shader is compiled");

    Created->requestCompileShader(Requested);
    Created->requestCompileShader(Requested);
    checker.check(waitForTasks(*Created, 2U) && !Requested->needsCompile(),
                  "a requested shader is compiled");
    checker.check(manager.getWorkerStats().tasksTotal == 2U, "it is only requested once");
    checker.check(onWorker == 2U && pipeline::createdCount() == 2U,
                  "shaders are compiled on the worker threads");

    // The library that is there already
    SwvkShaderPipelineLibraryKey key;
    key.addShader(Registered);
    checker.check(manager.createShaderPipelineLibrary(key)->acquirePipelineHandle().handle
                    != VK_NULL_HANDLE
                    && pipeline::createdCount()
                    == 2U,
                  "the shader has reached the manager of the device");

    pipeline::state().onCreate = {};
  }
}

/// @brief Destroys a device while a shader is being compiled and others are waiting
void checkBusyDestruction(test::Checker& checker) {
  constexpr uint32t kShaders = 20U;

  Mutex             mutex;
  ConditionVariable cond;
  bool              started  = false;
  bool              waited   = false;
  bool              timedOut = false;

  {
    const Rc<SwvkDevice> Created = pipeline::makeDevice({.config = "swvk.numCompilerThreads = 1"});

    // The thread is stuck until the device is waited for. If the device stopped its threads
    // first, that would never happen.
    pipeline::state().onCreate   = [&](const pipeline::Record&) -> void {
      dakt::unique_lock lock(mutex);
      started = true;
      cond.notifyAll();
      timedOut =
        !cond.waitFor(lock, kTimeout, [&waited]() noexcept -> bool { return waited; }) || timedOut;
    };

    onWaitIdle() = [&]() -> void {
      const dakt::scoped_lock Lock(mutex);
      waited = true;
      cond.notifyAll();
    };

    for (uint32t i = 0U; i < kShaders; i++) {
      Created->registerShader(makeShader(VK_SHADER_STAGE_VERTEX_BIT));
    }

    dakt::unique_lock lock(mutex);
    checker.check(cond.waitFor(lock, kTimeout, [&started]() noexcept -> bool { return started; })
                    && !waited,
                  "a shader is being compiled");
  }

  onWaitIdle()               = {};
  pipeline::state().onCreate = {};

  checker.check(waited && !timedOut, "the device is idle before the threads are stopped");
  checker.check(
    pipeline::createdCount() != 0U && pipeline::liveCount() == 0U && !pipeline::wasDestroyedTwice(),
    "pipelines are destroyed with the device");
  checker.check(lastDevice().waitIdleCalls == 1 && lastDevice().destroyCalls == 1,
                "the device is destroyed once");
}

/// @returns The message of the error that a function throws, empty if it does not
template <typename Fn> auto messageOf(const Fn& fn) -> dakt::string {
  try {
    static_cast<void>(fn());
  } catch (const SwvkError& error) {
    return error.msg();
  }

  return {};
}

/// @returns Whether every layout that was created is destroyed once
auto layoutsDestroyed() -> bool {
  const auto Destroyed = [](const auto& object) -> bool { return object->destroyCalls == 1; };

  return dakt::ranges::all_of(descriptor::state().setLayouts, Destroyed)
         && dakt::ranges::all_of(descriptor::state().updateTemplates, Destroyed)
         && dakt::ranges::all_of(descriptor::state().pipelineLayouts, Destroyed);
}

/// @brief Checks a device whose pipeline manager cannot be created
void checkManagerFailure(test::Checker& checker) {
  for (const Model Used : kModels) {
    specLayoutFails() = true;
    const dakt::string Message =
      messageOf([Used]() -> Rc<SwvkDevice> { return pipeline::makeDevice({.model = Used}); });
    specLayoutFails() = false;

    checker.check(Message
                    == (Used == Model::kHeap ? ""
                                             : "SWVK: Failed to create spec data fallback layout: "
                                               "VK_ERROR_OUT_OF_HOST_MEMORY"),
                  "a device needs the layout for specialization data");
    checker.check(
      lastDevice().destroyCalls == 1 && lastDevice().allocations.empty() && layoutsDestroyed(),
      "a device that cannot be created leaves nothing behind");
  }
}

using Bindings = dakt::vector<SwvkDescriptorSetLayoutBinding>;

/// @brief Parameters of a built-in pipeline layout
struct LayoutCase {
    SwvkPipelineLayoutFlags flags;
    VkShaderStageFlags      pushStages = 0U;
    uint32t                 pushSize   = 0U;
    Bindings                bindings;
    /// All stages that the layout is for
    VkShaderStageFlags stages = 0U;
};

/// @returns What the meta operations, the swap chain blitter and the HUD use, and corner cases
auto layoutCases() -> dakt::vector<LayoutCase> {
  constexpr VkShaderStageFlags kCompute              = VK_SHADER_STAGE_COMPUTE_BIT;
  constexpr VkShaderStageFlags kFragment             = VK_SHADER_STAGE_FRAGMENT_BIT;
  constexpr VkShaderStageFlags kVertex               = VK_SHADER_STAGE_VERTEX_BIT;
  constexpr auto               kHeap                 = SwvkPipelineLayoutFlag::kUsesSamplerHeap;
  constexpr auto               kSampled              = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  constexpr auto               kStorage              = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  constexpr auto               kBuffer               = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  constexpr auto               kTexel                = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;

  // Sizes of the push data, as in the shaders
  constexpr uint32t                    kCornerPush   = 8U;
  constexpr uint32t                    kBlitPush     = 48U;
  constexpr uint32t                    kCursorPush   = 28U;
  constexpr uint32t                    kMipGenPush   = 16U;
  constexpr uint32t                    kTextPush     = 20U;
  constexpr uint32t                    kMipGenImages = 12U;

  const SwvkDescriptorSetLayoutBinding Image(kSampled, 1U, kFragment);

  // clang-format off
  return {
    {.flags = {}, .bindings = {}},
    {.flags = kHeap, .bindings = {}},
    {.flags = {}, .pushStages = kFragment, .pushSize = 4U, .bindings = {}, .stages = kFragment},
    // The stages do not count without push data
    {.flags = {}, .pushStages = kVertexAndFragment, .bindings = {Image}, .stages = kFragment},
    {.flags = {}, .bindings = {{kStorage, 1U, kCompute}}, .stages = kCompute},
    // Stages of push data and bindings are added up
    {.flags = {}, .pushStages = kVertex, .pushSize = kCornerPush, .bindings = {Image}, .stages = kVertexAndFragment},
    // Swap chain blitter
    {.flags = kHeap, .pushStages = kFragment, .pushSize = kBlitPush, .bindings = {Image, Image, Image, Image}, .stages = kFragment},
    // Cursor
    {.flags = kHeap, .pushStages = kVertexAndFragment, .pushSize = kCursorPush, .bindings = {Image}, .stages = kVertexAndFragment},
    // Mip map generation
    {.flags = kHeap, .pushStages = kCompute, .pushSize = kMipGenPush, .bindings = {{kSampled, 1U, kCompute}, {kStorage, kMipGenImages, kCompute}}, .stages = kCompute},
    // Text of the HUD
    {.flags = kHeap, .pushStages = kVertexAndFragment, .pushSize = kTextPush, .bindings = {{kBuffer, 1U, kVertex}, {kBuffer, 1U, kVertex}, {kTexel, 1U, kVertex}, Image}, .stages = kVertexAndFragment},
  };
  // clang-format on
}

/// @brief Compares a descriptor set layout with the bindings it was requested with
auto matchesBindings(const descriptor::SetLayout& layout, const Bindings& bindings) -> bool {
  bool equal = layout.bindings.size() == bindings.size();

  for (uint32t i = 0U; equal && i < bindings.size(); i++) {
    const VkDescriptorSetLayoutBinding& actual = layout.bindings[i];

    equal                                      = actual.binding
                                                 == i
                                                 && actual.descriptorType
                                                 == bindings[i].getDescriptorType()
                                                 && actual.descriptorCount
                                                 == bindings[i].getDescriptorCount()
                                                 && actual.stageFlags
                                                 == bindings[i].getStageMask();
  }

  return equal;
}

/// @brief Compares the Vulkan pipeline layout with the parameters
auto matchesLayout(SwvkDevice& device, const SwvkPipelineLayout& layout, const LayoutCase& test)
  -> bool {
  using descriptor::detail::objectOf;

  const auto& actual = objectOf<descriptor::PipelineLayout>(layout.getPipelineLayout());
  dakt::vector<VkDescriptorSetLayout> sets;

  // The global sampler set is in front of the only set
  if (test.flags.test(SwvkPipelineLayoutFlag::kUsesSamplerHeap)) {
    sets.push_back(device.getSamplerDescriptorSet().layout);
  }

  if (!test.bindings.empty()) {
    sets.push_back(layout.getDescriptorSetLayout(0U)->getSetLayout());

    if (!matchesBindings(objectOf<descriptor::SetLayout>(sets.back()), test.bindings)) {
      return false;
    }
  }

  const bool bRange = test.pushSize != 0U ? actual.pushConstants.size()
                                              == 1U
                                              && actual.pushConstants.front().stageFlags
                                              == test.pushStages
                                              && actual.pushConstants.front().offset
                                              == 0U
                                              && actual.pushConstants.front().size
                                              == test.pushSize
                                          : actual.pushConstants.empty();

  return bRange && actual.flags == 0U && actual.setLayouts == sets;
}

void checkBuiltInLayouts(test::Checker& checker) {
  for (const Model Used : kModels) {
    const Rc<SwvkDevice>                    Created = pipeline::makeDevice({.model = Used});
    const usize                             Before  = descriptor::state().pipelineLayouts.size();
    dakt::vector<const SwvkPipelineLayout*> layouts;

    const auto Create = [&Created](const LayoutCase& test) -> const SwvkPipelineLayout* {
      return Created->createBuiltInPipelineLayout(
        test.flags, test.pushStages, test.pushSize, test.bindings);
    };

    for (const LayoutCase& test : layoutCases()) {
      const SwvkPipelineLayout* pLayout = Create(test);

      checker.check(!dakt::ranges::contains(layouts, pLayout) && Create(test) == pLayout,
                    "one layout for the same parameters");
      layouts.push_back(pLayout);

      const SwvkPushDataBlock Block = pLayout->getPushData();
      checker.check(Block.getSize()
                      == test.pushSize
                      && Block.getStageMask()
                      == (test.pushSize != 0U ? test.pushStages : 0U)
                      && Block.getResourceDwordMask()
                      == 0U,
                    "push data without resources");
      checker.check(pLayout->getShaderStageMask()
                      == test.stages
                      && pLayout->usesSamplerHeap()
                      == test.flags.test(SwvkPipelineLayoutFlag::kUsesSamplerHeap)
                      && pLayout->getSpecDataMemorySize()
                      == 0U,
                    "stages, samplers and no specialization data");
      checker.check((pLayout->getDescriptorSetLayout(0U) != nullptr)
                      == !test.bindings.empty()
                      && pLayout->getDescriptorSetLayout(1U)
                      == nullptr
                      && (test.bindings.empty()
                          || pLayout->getDescriptorSetLayout(0U)->getBindingCount()
                          == test.bindings.size()),
                    "at most one descriptor set");
      checker.check(Used == Model::kHeap ? pLayout->getPipelineLayout() == VK_NULL_HANDLE
                                         : matchesLayout(*Created, *pLayout, test),
                    "Vulkan pipeline layout");

      // One for the samplers, one for each binding and one for the push data
      const usize Mappings = (pLayout->usesSamplerHeap() ? 1U : 0U) + test.bindings.size();
      checker.check(Used != Model::kHeap || pLayout->getMappingInfo().mappingCount == Mappings,
                    "mapping of the bindings to the heap");
    }

    checker.check(descriptor::state().pipelineLayouts.size()
                    - Before
                    == (Used == Model::kHeap ? 0U : layouts.size()),
                  "nothing is created twice");
  }

  checker.check(layoutsDestroyed(), "layouts are destroyed with the device");
}

void checkBuiltInLayoutFailure(test::Checker& checker) {
  const Rc<SwvkDevice> Created = pipeline::makeDevice();

  const Bindings       Image   = {
   {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT}
  };
  const auto Create = [&]() -> const SwvkPipelineLayout* {
    return Created->createBuiltInPipelineLayout({}, VK_SHADER_STAGE_COMPUTE_BIT, 4U, Image);
  };

  descriptor::state().failures.createSetLayout      = 1;
  const bool bSetThrows                             = !messageOf(Create).empty();
  descriptor::state().failures.createPipelineLayout = 1;
  const bool bLayoutThrows                          = !messageOf(Create).empty();

  checker.check(bSetThrows && bLayoutThrows, "a layout that cannot be created throws");
  checker.check(Create()->getPipelineLayout() != VK_NULL_HANDLE, "it can be created later");
}

/// @returns The flag that every pipeline has with a descriptor model
auto modelFlags(Model model) -> VkPipelineCreateFlags2 {
  switch (model) {
    case Model::kBuffer: return VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT;
    case Model::kHeap  : return VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
    default            : return 0U;
  }
}

// Code of the stages. The fake driver does not look at it.
constexpr dakt::array<uint32t, 3U> kVertexCode   = {1U, 2U, 3U};
constexpr dakt::array<uint32t, 2U> kGeometryCode = {4U, 5U};
constexpr dakt::array<uint32t, 4U> kFragmentCode = {6U, 7U, 8U, 9U};
constexpr dakt::array<uint32t, 5U> kComputeCode  = {1U, 1U, 2U, 3U, 5U};

/// Specialization constants, with IDs that differ from their position
constexpr auto kSpecData                         = dakt::to_array<uint32t>({11U, 22U});
constexpr auto kSpecMap                          = dakt::to_array<VkSpecializationMapEntry>({
 {.constantID = 7U, .offset = 0U, .size = sizeof(uint32t)},
 {.constantID = 3U, .offset = 4U, .size = sizeof(uint32t)},
});

auto           makeSpecInfo() noexcept -> VkSpecializationInfo {
  return {
   .mapEntryCount = static_cast<uint32t>(kSpecMap.size()),
   .pMapEntries   = kSpecMap.data(),
   .dataSize      = sizeof(kSpecData),
   .pData         = kSpecData.data(),
  };
}

/// @brief Compares a stage of a pipeline with what it was created from
auto matchesStage(const test::fake::shader::Stage& stage,
                  VkShaderStageFlagBits            expected,
                  dakt::span<const uint32t>        code,
                  bool                             hasSpecInfo,
                  Model                            model) -> bool {
  return stage.stage
         == expected
         && stage.entryPoint
         == "main"
         && dakt::ranges::equal(stage.code, code)
         && stage.identifier.empty()
         && stage.hasSpecInfo
         == hasSpecInfo
         && stage.hasMapping
         == (model == Model::kHeap);
}

void checkBuiltInCompute(test::Checker& checker) {
  const VkSpecializationInfo    SpecInfo      = makeSpecInfo();
  const pipeline::SpecConstants SpecConstants = {
   {7U, 11U},
   {3U, 22U}
  };

  for (const Model Used : kModels) {
    const Rc<SwvkDevice>      Created = pipeline::makeDevice({.model = Used});
    const auto&               vkd     = Created->vkd();
    const SwvkPipelineLayout* pLayout =
      Created->createBuiltInPipelineLayout({}, VK_SHADER_STAGE_COMPUTE_BIT, 4U, {});

    for (const bool bSpec : {false, true}) {
      VkPipeline Handle = Created->createBuiltInComputePipeline(
        pLayout, util::SwvkBuiltInShaderStage(kComputeCode, bSpec ? &SpecInfo : nullptr));

      const pipeline::Record&       record = pipeline::recordOf(Handle);
      const auto&                   stages = test::fake::shader::pipelineOf(Handle).stages;

      dakt::vector<VkStructureType> chain;

      if (Used != Model::kLegacy) {
        chain.push_back(VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
      }

      checker.check(record.bindPoint
                      == VK_PIPELINE_BIND_POINT_COMPUTE
                      && record.layout
                      == pLayout->getPipelineLayout()
                      && record.baseIndex
                      == -1,
                    "compute pipeline");
      checker.check(record.chain == chain && record.flags == modelFlags(Used),
                    "flags of the descriptor model");
      checker.check(
        stages.size()
          == 1U
          && matchesStage(stages.front(), VK_SHADER_STAGE_COMPUTE_BIT, kComputeCode, bSpec, Used)
          && record.stages.front().second
          == (bSpec ? SpecConstants : pipeline::SpecConstants{}),
        "compute stage");

      vkd->vkDestroyPipeline(vkd->device(), Handle, nullptr);
    }

    pipeline::state().shouldFail = [](const pipeline::Record&) -> bool { return true; };
    checker.check(messageOf([&]() -> VkPipeline {
                    return Created->createBuiltInComputePipeline(
                      pLayout, util::SwvkBuiltInShaderStage(kComputeCode));
                  }) == "Failed to create built-in compute pipeline: VK_ERROR_OUT_OF_HOST_MEMORY",
                  "a compute pipeline that cannot be created throws");
    pipeline::state().shouldFail = {};
    checker.check(pipelineCounters(*Created) == PipelineCounters{},
                  "built-in pipelines are not counted");
  }
}

/// @brief A device with a layout for graphics pipelines
struct GraphicsSetup {
    explicit GraphicsSetup(Model model)
        : device(pipeline::makeDevice({.model = model}))
        , layout(device->createBuiltInPipelineLayout({}, kVertexAndFragment, 4U, {})) {}

    /// @brief Creates a pipeline and destroys it again
    /// @returns What it was created with
    [[nodiscard]] auto create(const util::SwvkBuiltInGraphicsState& state) const
      -> pipeline::Record {
      const auto& vkd    = device->vkd();
      VkPipeline  Handle = device->createBuiltInGraphicsPipeline(layout, state);
      vkd->vkDestroyPipeline(vkd->device(), Handle, nullptr);
      return pipeline::recordOf(Handle);
    }

    Rc<SwvkDevice>            device;
    const SwvkPipelineLayout* layout = nullptr;
};

/// @returns A state with a vertex and a fragment shader that renders to one color attachment
auto makeGraphicsState() -> util::SwvkBuiltInGraphicsState {
  util::SwvkBuiltInGraphicsState state;
  state.vs               = util::SwvkBuiltInShaderStage(kVertexCode);
  state.fs               = util::SwvkBuiltInShaderStage(kFragmentCode);
  state.colorFormats[0U] = VK_FORMAT_B8G8R8A8_UNORM;
  return state;
}

void checkBuiltInStages(test::Checker& checker) {
  const VkSpecializationInfo SpecInfo = makeSpecInfo();

  for (const Model Used : kModels) {
    const GraphicsSetup Fake(Used);

    for (uint32t mask = 0U; mask < 4U; mask++) {
      const bool                     bGeometry = (mask & 1U) != 0U;
      const bool                     bFragment = (mask & 2U) != 0U;

      util::SwvkBuiltInGraphicsState state     = makeGraphicsState();
      state.gs = util::SwvkBuiltInShaderStage(bGeometry ? dakt::span<const uint32t>(kGeometryCode)
                                                        : dakt::span<const uint32t>());
      state.fs = util::SwvkBuiltInShaderStage(bFragment ? dakt::span<const uint32t>(kFragmentCode)
                                                        : dakt::span<const uint32t>(),
                                              &SpecInfo);

      const pipeline::Record        Record = Fake.create(state);
      const auto&                   stages = test::fake::shader::state().pipelines.back()->stages;

      dakt::vector<VkStructureType> chain;

      if (Used != Model::kLegacy) {
        chain.push_back(VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
      }

      chain.push_back(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);

      checker.check(Record.bindPoint
                      == VK_PIPELINE_BIND_POINT_GRAPHICS
                      && Record.layout
                      == Fake.layout->getPipelineLayout()
                      && Record.baseIndex
                      == -1
                      && Record.chain
                      == chain
                      && Record.flags
                      == modelFlags(Used)
                      && Record.libraryFlags
                      == 0U
                      && !Record.isLinked(),
                    "a complete graphics pipeline");

      const usize Count = 1U + (bGeometry ? 1U : 0U) + (bFragment ? 1U : 0U);
      checker.check(
        stages.size()
          == Count
          && matchesStage(stages.front(), VK_SHADER_STAGE_VERTEX_BIT, kVertexCode, false, Used)
          && (!bGeometry
              || matchesStage(stages[1U], VK_SHADER_STAGE_GEOMETRY_BIT, kGeometryCode, false, Used))
          && (!bFragment
              || matchesStage(
                stages.back(), VK_SHADER_STAGE_FRAGMENT_BIT, kFragmentCode, true, Used)),
        "stages that have a shader, in the order of the pipeline");
    }
  }
}

/// @brief Checks the states that do not depend on the attachments
void checkBuiltInDefaults(test::Checker& checker) {
  const GraphicsSetup    Fake(Model::kLegacy);
  const pipeline::Record Record = Fake.create(makeGraphicsState());

  checker.check(
    Record.vertexInput.has_value() && Record.bindings.empty() && Record.attributes.empty(),
    "no vertex buffers");
  checker.check(Record.inputAssembly
                  && Record.inputAssembly->topology
                  == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
                  && Record.inputAssembly->primitiveRestartEnable
                  == VK_FALSE,
                "triangle list");

  const VkPipelineRasterizationStateCreateInfo Raster = Record.rasterizationState();
  checker.check(Record.rasterization
                  && Raster.pNext
                  == nullptr
                  && Raster.cullMode
                  == VK_CULL_MODE_NONE
                  && Raster.frontFace
                  == VK_FRONT_FACE_COUNTER_CLOCKWISE
                  && Raster.polygonMode
                  == VK_POLYGON_MODE_FILL
                  && Raster.lineWidth
                  == 1.0F
                  && Raster.depthClampEnable
                  == VK_FALSE
                  && Raster.rasterizerDiscardEnable
                  == VK_FALSE
                  && Raster.depthBiasEnable
                  == VK_FALSE,
                "rasterization without culling");
  checker.check(Record.hasViewport
                  && !Record.hasTessellation
                  && Record.dynamicStates
                  == dakt::vector<VkDynamicState>{VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
                                                  VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT},
                "viewports and scissors are dynamic");

  constexpr auto kSampleCounts = dakt::to_array<dakt::pair<VkSampleCountFlagBits, VkSampleMask>>({
   { VK_SAMPLE_COUNT_1_BIT,    0x1U},
   { VK_SAMPLE_COUNT_2_BIT,    0x3U},
   { VK_SAMPLE_COUNT_4_BIT,    0xFU},
   { VK_SAMPLE_COUNT_8_BIT,   0xFFU},
   {VK_SAMPLE_COUNT_16_BIT, 0xFFFFU},
  });

  for (const auto& [count, mask] : kSampleCounts) {
    util::SwvkBuiltInGraphicsState state              = makeGraphicsState();
    state.sampleCount                                 = count;

    const pipeline::Record                     Sample = Fake.create(state);
    const VkPipelineMultisampleStateCreateInfo Info   = Sample.multisampleState();
    checker.check(Info.rasterizationSamples
                    == count
                    && Sample.sampleMask
                    == mask
                    && Info.sampleShadingEnable
                    == VK_FALSE
                    && Info.minSampleShading
                    == 1.0F
                    && Info.alphaToCoverageEnable
                    == VK_FALSE
                    && Info.alphaToOneEnable
                    == VK_FALSE,
                  "all samples are written");
  }
}

/// @returns Whether a stencil test replaces every bit
auto replacesStencil(const VkStencilOpState& state) -> bool {
  return state.failOp
         == VK_STENCIL_OP_REPLACE
         && state.passOp
         == VK_STENCIL_OP_REPLACE
         && state.depthFailOp
         == VK_STENCIL_OP_REPLACE
         && state.compareOp
         == VK_COMPARE_OP_ALWAYS
         && state.compareMask
         == ~0U
         && state.writeMask
         == ~0U
         && state.reference
         == 0U;
}

/// @returns Whether a stencil state has not been set
auto isDefaultStencil(const VkStencilOpState& state) -> bool {
  return state.failOp
         == VK_STENCIL_OP_KEEP
         && state.passOp
         == VK_STENCIL_OP_KEEP
         && state.depthFailOp
         == VK_STENCIL_OP_KEEP
         && state.compareOp
         == VK_COMPARE_OP_NEVER
         && state.compareMask
         == 0U
         && state.writeMask
         == 0U
         && state.reference
         == 0U;
}

void checkBuiltInDepthStencil(test::Checker& checker) {
  struct Case {
      VkFormat format  = VK_FORMAT_UNDEFINED;
      bool     depth   = false;
      bool     stencil = false;
  };

  constexpr auto      kCases = dakt::to_array<Case>({
   {         .format = VK_FORMAT_D16_UNORM,  .depth = true, .stencil = false},
   {        .format = VK_FORMAT_D32_SFLOAT,  .depth = true, .stencil = false},
   {.format = VK_FORMAT_D32_SFLOAT_S8_UINT,  .depth = true,  .stencil = true},
   { .format = VK_FORMAT_D24_UNORM_S8_UINT,  .depth = true,  .stencil = true},
   {           .format = VK_FORMAT_S8_UINT, .depth = false,  .stencil = true},
  });

  const GraphicsSetup Fake(Model::kLegacy);

  for (const Case& test : kCases) {
    util::SwvkBuiltInGraphicsState state = makeGraphicsState();
    state.colorFormats                   = {};
    state.depthFormat                    = test.format;

    const pipeline::Record Record        = Fake.create(state);

    checker.check(Record.rendering
                    && Record.rendering->viewMask
                    == 0U
                    && Record.rendering->colorAttachmentCount
                    == 0U
                    && Record.rendering->pColorAttachmentFormats
                    == nullptr
                    && Record.rendering->depthAttachmentFormat
                    == (test.depth ? test.format : VK_FORMAT_UNDEFINED)
                    && Record.rendering->stencilAttachmentFormat
                    == (test.stencil ? test.format : VK_FORMAT_UNDEFINED),
                  "formats of the aspects that exist");
    checker.check(!Record.colorBlend, "no blend state without color attachments");
    checker.check(Record.rasterizationState().depthClampEnable == VK_TRUE,
                  "depth is clamped, for any depth-stencil format");
    checker.check(Record.depthStencil.has_value(), "there is a depth-stencil state");

    if (Record.depthStencil) {
      const VkPipelineDepthStencilStateCreateInfo& info    = *Record.depthStencil;
      const VkBool32                               Enabled = test.depth ? VK_TRUE : VK_FALSE;

      checker.check(info.depthTestEnable
                      == Enabled
                      && info.depthWriteEnable
                      == Enabled
                      && info.depthCompareOp
                      == (test.depth ? VK_COMPARE_OP_ALWAYS : VK_COMPARE_OP_NEVER)
                      && info.depthBoundsTestEnable
                      == VK_FALSE
                      && info.minDepthBounds
                      == 0.0F
                      && info.maxDepthBounds
                      == 0.0F,
                    "depth is written through");
      checker.check(info.stencilTestEnable
                      == (test.stencil ? VK_TRUE : VK_FALSE)
                      && (test.stencil
                            ? replacesStencil(info.front) && replacesStencil(info.back)
                            : isDefaultStencil(info.front) && isDefaultStencil(info.back)),
                    "stencil is written through");
    }
  }
}

/// @returns Whether an attachment writes all components without blending
auto isPlainAttachment(const VkPipelineColorBlendAttachmentState& state) -> bool {
  constexpr VkColorComponentFlags kAll = VK_COLOR_COMPONENT_R_BIT
                                         | VK_COLOR_COMPONENT_G_BIT
                                         | VK_COLOR_COMPONENT_B_BIT
                                         | VK_COLOR_COMPONENT_A_BIT;

  return state.blendEnable == VK_FALSE && state.colorWriteMask == kAll;
}

void checkBuiltInColor(test::Checker& checker) {
  constexpr VkFormat  kFirst = VK_FORMAT_B8G8R8A8_UNORM;
  constexpr VkFormat  kOther = VK_FORMAT_R16G16B16A16_SFLOAT;

  const GraphicsSetup Fake(Model::kLegacy);

  // Every set of attachments. Holes keep their place, and those behind the last one do not count.
  for (uint32t mask = 0U; mask < (1U << kMaxNumRenderTargets); mask++) {
    util::SwvkBuiltInGraphicsState state = makeGraphicsState();
    dakt::vector<VkFormat>         formats;

    for (uint32t i = 0U; i < kMaxNumRenderTargets; i++) {
      const bool bUsed      = (mask & (1U << i)) != 0U;
      state.colorFormats[i] = VK_FORMAT_UNDEFINED;

      if (bUsed) {
        state.colorFormats[i] = i == 0U ? kFirst : kOther;
        formats.resize(i + 1U);
        dakt::ranges::copy(dakt::span(state.colorFormats).first(i + 1U), formats.begin());
      }
    }

    const pipeline::Record Record = Fake.create(state);

    checker.check(Record.rendering
                    && Record.colorFormats
                    == formats
                    && (Record.rendering->pColorAttachmentFormats == nullptr)
                    == formats.empty()
                    && Record.rendering->depthAttachmentFormat
                    == VK_FORMAT_UNDEFINED
                    && Record.rendering->stencilAttachmentFormat
                    == VK_FORMAT_UNDEFINED,
                  "color attachment formats");
    checker.check(!Record.depthStencil, "no depth-stencil state without a format");
    checker.check(Record.colorBlend.has_value()
                    == !formats.empty()
                    && Record.attachments.size()
                    == formats.size()
                    && dakt::ranges::all_of(Record.attachments, isPlainAttachment),
                  "all components are written without blending");
    checker.check(!Record.colorBlend || Record.colorBlend->logicOpEnable == VK_FALSE,
                  "no logic operation");
  }
}

/// @brief Checks that every state that is given replaces the default
void checkBuiltInOverrides(test::Checker& checker) {
  constexpr uint32t                     kStride    = 24U;
  constexpr float                       kLineWidth = 2.0F;
  const GraphicsSetup                   Fake(Model::kLegacy);

  const VkVertexInputBindingDescription Binding = {
   .binding = 1U, .stride = kStride, .inputRate = VK_VERTEX_INPUT_RATE_INSTANCE};
  auto viState = vk::makeStruct<VkPipelineVertexInputStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
  viState.vertexBindingDescriptionCount = 1U;
  viState.pVertexBindingDescriptions    = &Binding;

  auto iaState                          = vk::makeStruct<VkPipelineInputAssemblyStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
  iaState.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

  auto rsState     = vk::makeStruct<VkPipelineRasterizationStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
  rsState.cullMode  = VK_CULL_MODE_BACK_BIT;
  rsState.lineWidth = kLineWidth;

  auto dsState      = vk::makeStruct<VkPipelineDepthStencilStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
  dsState.depthTestEnable                                          = VK_TRUE;
  dsState.depthCompareOp                                           = VK_COMPARE_OP_LESS;

  dakt::array<VkPipelineColorBlendAttachmentState, 2U> attachments = {};
  attachments[0U].blendEnable                                      = VK_TRUE;
  attachments[0U].dstColorBlendFactor                              = VK_BLEND_FACTOR_ONE;
  attachments[1U].colorWriteMask                                   = VK_COLOR_COMPONENT_G_BIT;

  constexpr auto                 kDynamic = dakt::to_array<VkDynamicState>({
   VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
   VK_DYNAMIC_STATE_STENCIL_REFERENCE,
   VK_DYNAMIC_STATE_BLEND_CONSTANTS,
  });

  util::SwvkBuiltInGraphicsState state    = makeGraphicsState();
  state.colorFormats[1U]                  = VK_FORMAT_R8_UNORM;
  state.depthFormat                       = VK_FORMAT_D32_SFLOAT_S8_UINT;
  state.viState                           = &viState;
  state.iaState                           = &iaState;
  state.rsState                           = &rsState;
  state.dsState                           = &dsState;
  state.cbAttachment                      = attachments.data();
  state.dynamicStates                     = kDynamic;

  const pipeline::Record Record           = Fake.create(state);

  checker.check(Record.bindings.size()
                  == 1U
                  && Record.bindings.front().stride
                  == kStride
                  && Record.inputAssembly
                  && Record.inputAssembly->topology
                  == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                "vertex input and topology");
  checker.check(Record.rasterizationState().cullMode
                  == VK_CULL_MODE_BACK_BIT
                  && Record.rasterizationState().lineWidth
                  == kLineWidth
                  && Record.rasterizationState().depthClampEnable
                  == VK_FALSE,
                "rasterization");
  checker.check(Record.depthStencil
                  && Record.depthStencil->depthCompareOp
                  == VK_COMPARE_OP_LESS
                  && Record.depthStencil->depthWriteEnable
                  == VK_FALSE
                  && Record.depthStencil->stencilTestEnable
                  == VK_FALSE,
                "depth-stencil");
  checker.check(Record.attachments.size()
                  == 2U
                  && Record.attachments[0U].blendEnable
                  == VK_TRUE
                  && Record.attachments[0U].dstColorBlendFactor
                  == VK_BLEND_FACTOR_ONE
                  && Record.attachments[0U].colorWriteMask
                  == 0U
                  && Record.attachments[1U].colorWriteMask
                  == VK_COLOR_COMPONENT_G_BIT,
                "blending");
  checker.check(Record.dynamicStates
                  == dakt::vector<VkDynamicState>{VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
                                                  VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
                                                  VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
                                                  VK_DYNAMIC_STATE_STENCIL_REFERENCE,
                                                  VK_DYNAMIC_STATE_BLEND_CONSTANTS},
                "dynamic states are added to the two that are always there");

  state.depthFormat = VK_FORMAT_UNDEFINED;
  checker.check(!Fake.create(state).depthStencil,
                "without a depth format, the depth-stencil state is ignored");

  state.colorFormats = {};
  checker.check(!Fake.create(state).colorBlend,
                "without a color format, the blend state is ignored");
}

void checkBuiltInGraphicsFailure(test::Checker& checker) {
  const GraphicsSetup Fake(Model::kLegacy);

  pipeline::state().shouldFail = [](const pipeline::Record&) -> bool { return true; };
  checker.check(messageOf([&Fake]() -> VkPipeline {
                  return Fake.device->createBuiltInGraphicsPipeline(Fake.layout,
                                                                    makeGraphicsState());
                }) == "Failed to create built-in graphics pipeline: VK_ERROR_OUT_OF_HOST_MEMORY",
                "a graphics pipeline that cannot be created throws");
  pipeline::state().shouldFail = {};
}

/// @brief Empties a command list the way the submission queue does it
void retire(SwvkDevice& device, const Rc<SwvkCommandList>& list) {
  list->notifyObjects();
  list->reset();
  device.recycleCommandList(list);
}

/// @brief Checks that the device creates, recycles and destroys command lists
void checkCommandLists(test::Checker& checker) {
  for (const Model Used : kModels) {
    commands::reset();

    {
      const Rc<SwvkDevice> Created = commands::createDevice({.model = Used});
      checker.check(commands::state().pools.empty() && commands::state().queryPools.empty(),
                    "a new device has no command lists or queries");

      const Rc<SwvkFence>         Graphics = Created->createFence({});
      const Rc<SwvkFence>         Transfer = Created->createFence({});
      Rc<SwvkCommandList>         first    = Created->createCommandList();
      Rc<SwvkCommandList>         second   = Created->createCommandList();
      const auto*                 pFirst   = first.ptr();
      const auto*                 pSecond  = second.ptr();
      SwvkTimelineSemaphoreValues timelines;

      // One pool for each queue
      checker.check(pFirst != pSecond && commands::state().pools.size() == 4U,
                    "without a recycled list, there is a new one");

      first->init();
      first->finalize();
      checker.check(
        first->submit({.graphics = Graphics->handle(), .transfer = Transfer->handle()}, timelines)
          == VK_SUCCESS
          && commands::state().submissions.size()
          == 1U,
        "a command list can be submitted");

      retire(*Created, first);
      retire(*Created, second);
      first  = nullptr;
      second = nullptr;

      first  = Created->createCommandList();
      second = Created->createCommandList();
      checker.check(
        first.ptr() == pSecond && second.ptr() == pFirst && commands::state().pools.size() == 4U,
        "recycled lists are handed out again");

      second->init();
      second->finalize();
      checker.check(
        second->submit({.graphics = Graphics->handle(), .transfer = Transfer->handle()}, timelines)
          == VK_SUCCESS,
        "a recycled list can be used again");

      const Rc<SwvkCommandList> Third = Created->createCommandList();
      checker.check(commands::state().pools.size() == usize{3U} * 2U,
                    "a list is only handed out once");

      // The device is destroyed with two lists in the recycler
      retire(*Created, first);
      retire(*Created, second);
    }

    checker.check(commands::isClean(), "nothing is left of the lists");
  }
}

/// @brief Recycles more lists than the device keeps
void checkCommandListLimit(test::Checker& checker) {
  constexpr usize kExtra = 3U;
  commands::reset();

  const Rc<SwvkDevice>              Created = commands::createDevice({.transferQueue = false});
  dakt::vector<Rc<SwvkCommandList>> lists;

  while (lists.size() < kMaxNumQueuedCommandBuffers + kExtra) {
    lists.push_back(Created->createCommandList());
  }

  for (const Rc<SwvkCommandList>& list : lists) {
    retire(*Created, list);
  }

  lists.clear();
  checker.check(
    dakt::ranges::count_if(commands::state().pools,
                           [](const auto& pool) -> bool { return pool->destroyCalls == 0; })
      == static_cast<ptrdifft>(kMaxNumQueuedCommandBuffers),
    "lists that do not fit in the recycler are destroyed");
}

/// @returns A command list that counts @p draws draw calls and notifies @p signal
auto recordList(SwvkDevice& device, const Rc<sync::Signal>& signal, uint64t value, uint64t draws)
  -> Rc<SwvkCommandList> {
  Rc<SwvkCommandList> list = device.createCommandList();
  list->init();
  list->addStatCtr(SwvkStatCounter::kCmdDrawCalls, draws);
  list->queueSignal(signal, value);
  list->finalize();
  return list;
}

/// @brief Checks what the device adds to its submission queue, which has a test of its own
void checkSubmission(test::Checker& checker) {
  constexpr uint64t kDraws = 7U;
  submission::reset();

  {
    const Rc<SwvkDevice>  Created = submission::createDevice();
    const Rc<sync::Fence> Signal  = makeRc<sync::Fence>();
    const auto            Counter = [&Created](SwvkStatCounter counter) -> uint64t {
      return Created->getStatCounters().getCtr(counter);
    };

    checker.check(Created->getDeviceStatus() == VK_SUCCESS && Created->getCurrentFrameId() == 0U,
                  "a new device has no error and no frames");

    // The queue empties the lists, but their counters are added to those of the device
    for (uint64t i = 1U; i <= 3U; i++) {
      Created->submitCommandList(recordList(*Created, Signal, i, kDraws), i);
      checker.check(Counter(SwvkStatCounter::kCmdDrawCalls) == i * kDraws,
                    "the counters of a list are added when it is submitted");
    }

    Created->waitForSubmission(3U);
    checker.check(submission::submissionCount() == 3U, "all lists are submitted");
    checker.check(Counter(SwvkStatCounter::kQueueSubmitCount) == 3U, "submissions are counted");

    Created->waitForIdle();
    checker.check(Signal->value() == 3U, "waiting for the device waits for the queue first");
    checker.check(submission::takeLog().back() == "idle", "the Vulkan device is waited for last");

    // Presents are only counted by the device
    const Rc<Presenter> Window = makeRc<Presenter>(
      Created, nullptr, PresenterDesc{.deferSurfaceCreation = true}, PresenterSurfaceProc());

    Created->lockSubmission();
    submission::access(
      [](submission::State&) -> void { commands::state().submitResults = {VK_ERROR_DEVICE_LOST}; });
    Created->submitCommandList(recordList(*Created, Signal, 4U, 0U), 0U);
    Created->presentImage(Window, 1U);
    Created->presentImage(Window, 2U);
    checker.check(Created->getDeviceStatus() == VK_SUCCESS, "nothing is submitted yet");
    Created->unlockSubmission();
    Created->waitForIdle();

    checker.check(Created->getDeviceStatus() == VK_ERROR_DEVICE_LOST, "the device is lost");
    checker.check(
      Created->getCurrentFrameId() == 2U && Counter(SwvkStatCounter::kQueuePresentCount) == 2U,
      "every image that is queued is a frame");

    checker.check(Counter(SwvkStatCounter::kGpuSyncCount) == 0U, "nothing was waited for");
    Created->waitForFence(*Signal, 4U);
    checker.check(Counter(SwvkStatCounter::kGpuSyncCount) == 0U,
                  "a fence that is signaled is not waited for");
  }

  checker.check(submission::isClean(), "nothing is left of the submissions");
}

void checkQueries(test::Checker& checker) {
  commands::reset();

  {
    const Rc<SwvkDevice> Created = commands::createDevice({});
    const Rc<SwvkQuery>  Query =
      Created->createGpuQuery(VK_QUERY_TYPE_OCCLUSION, VK_QUERY_CONTROL_PRECISE_BIT);
    checker.check(Query->type()
                    == VK_QUERY_TYPE_OCCLUSION
                    && Query->flags()
                    == VK_QUERY_CONTROL_PRECISE_BIT
                    && commands::state().queryPools.empty(),
                  "a query does not need a Vulkan query yet");

    for (const VkQueryType Type : {VK_QUERY_TYPE_OCCLUSION, VK_QUERY_TYPE_TIMESTAMP}) {
      const Rc<SwvkGpuQuery> First  = Created->createRawQuery(Type);
      const Rc<SwvkGpuQuery> Second = Created->objects().queryPool().allocQuery(Type);
      checker.check(First
                      != nullptr
                      && Second
                      != nullptr
                      && First->getQuery().first
                      == Second->getQuery().first
                      && First->getQuery().second
                      != Second->getQuery().second
                      && commands::state().queryPools.back()->type
                      == Type,
                    "Vulkan queries come from the pool of the device");
    }

    checker.check(commands::state().queryPools.size() == 2U, "one Vulkan pool for each type");
    checker.check(Created->createRawQuery(VK_QUERY_TYPE_PIPELINE_STATISTICS) == nullptr,
                  "other types are not supported");
  }

  checker.check(commands::isClean(), "query pools are destroyed with the device");

  commands::reset();
  {
    const Rc<SwvkDevice> Created               = commands::createDevice({});
    commands::state().failures.createQueryPool = 1;
    commands::state().failures.createPool      = 1;
    checker.check(Created->createRawQuery(VK_QUERY_TYPE_OCCLUSION) == nullptr,
                  "there is no query if the pool cannot be created");
    checker.check(!messageOf([&Created]() -> Rc<SwvkCommandList> {
                     return Created->createCommandList();
                   }).empty(),
                  "a command list needs a command pool");
    checker.check(Created->createCommandList() != nullptr, "it can be created later");
  }
  checker.check(commands::isClean(), "failures leave nothing behind");
}

/// @brief A folder for cache files next to the test program, which goes away with the object
class CacheFolder {

  public:
    /// @param enabled Whether devices use the cache
    explicit CacheFolder(bool enabled)
        : m_path(dakt::filesystem::path(env::getExePath()).parent_path()
                 / str::format("device_test_cache_", ::GetCurrentProcessId())) {
      ::SetEnvironmentVariableA("SWVK_SHADER_CACHE_PATH", m_path.string().c_str());
      ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", enabled ? "1" : "0");
    }

    ~CacheFolder() {
      try {
        ::SetEnvironmentVariableA("SWVK_SHADER_CACHE_PATH", nullptr);
        ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", "0");

        dakt::error_code error;
        dakt::filesystem::remove_all(m_path, error);
      } catch (...) {
        dakt::terminate();
      }
    }

    CacheFolder(const CacheFolder&)                                  = delete;
    CacheFolder(CacheFolder&&)                                       = delete;
    auto               operator=(const CacheFolder&) -> CacheFolder& = delete;
    auto               operator=(CacheFolder&&) -> CacheFolder&      = delete;

    [[nodiscard]] auto exists() const -> bool { return dakt::filesystem::exists(m_path); }

  private:
    dakt::filesystem::path m_path;
};

auto makeConverter(test::shader_ir::ConverterState& state) -> Rc<SwvkIrShaderConverter> {
  return makeRc<test::shader_ir::Sm3Converter>(
    test::shader_ir::makeVertexShader(), dakt::string("vs"), &state);
}

/// @returns The code of a shader before its bindings are mapped
auto codeOf(SwvkShader& shader) -> dakt::vector<uint32t> {
  const SpirvCodeBuffer Code = shader.getCode(nullptr, nullptr);
  const dakt::span      Words(Code.data(), Code.dwords());
  return {Words.begin(), Words.end()};
}

void checkShaderCacheDisabled(test::Checker& checker) {
  const CacheFolder               Folder(false);
  test::shader_ir::ConverterState state;
  const SwvkIrShaderCreateInfo    Info = test::shader_ir::makeCreateInfo();

  {
    const Rc<SwvkDevice> Created = pipeline::makeDevice();
    checker.check(Created->createCachedShader("vs", Info, nullptr) == nullptr,
                  "without a cache and a converter there is no shader");

    const Rc<SwvkShader> Shader = Created->createCachedShader("vs", Info, makeConverter(state));
    checker.check(Shader != nullptr && Shader->debugName() == "vs" && state.conversions == 0U,
                  "a shader is created, but not converted yet");
    checker.check(!codeOf(*Shader).empty() && state.conversions == 1U, "it can be used");
    checker.check(Created->createCachedShader("vs", Info, nullptr) == nullptr,
                  "it is not remembered");
  }

  checker.check(!Folder.exists(), "nothing is written if the cache is turned off");
}

void checkShaderCache(test::Checker& checker) {
  const CacheFolder               Folder(true);
  test::shader_ir::ConverterState state;
  const SwvkIrShaderCreateInfo    Info = test::shader_ir::makeCreateInfo();
  dakt::vector<uint32t>           code;

  {
    const Rc<SwvkDevice> Created = pipeline::makeDevice();
    checker.check(!Folder.exists(), "a device does not open the files before they are needed");
    checker.check(Created->createCachedShader("vs", Info, nullptr) == nullptr,
                  "a shader that is not cached");

    const Rc<SwvkShader> Shader = Created->createCachedShader("vs", Info, makeConverter(state));
    code                        = codeOf(*Shader);
    checker.check(!code.empty() && Folder.exists(), "a new shader is created and added");
  }

  checker.check(state.conversions == 1U && state.alive == 0U,
                "the cache is written and closed with the device");

  {
    const Rc<SwvkDevice> Created = pipeline::makeDevice();
    const Rc<SwvkShader> Shader  = Created->createCachedShader("vs", Info, nullptr);
    checker.check(Shader != nullptr && Shader->debugName() == "vs" && codeOf(*Shader) == code,
                  "the next device finds the shader");
    checker.check(state.conversions == 1U, "it is not converted again");

    SwvkIrShaderCreateInfo other = Info;
    other.flatShadingInputs      = 1U;
    checker.check(Created->createCachedShader("ps", Info, nullptr)
                    == nullptr
                    && Created->createCachedShader("vs", other, nullptr)
                    == nullptr,
                  "name and options have to match");

    // As upstream: whoever has the source has looked for the shader before
    const Rc<SwvkShader> Again = Created->createCachedShader("vs", Info, makeConverter(state));
    checker.check(Again != Shader && codeOf(*Again) == code && state.conversions == 2U,
                  "with a converter, the cache is not asked");
  }
}

auto run() -> int {
  test::Checker checker;

  // First, see there
  checkKeptInstance(checker);

  // Devices with descriptor heaps or buffers ask for null descriptors when they are created
  test::fake::descriptor_info::install();

  checkCreation(checker);
  checkSharedQueue(checker);
  checkForwarding(checker);
  checkOptionalFeatures(checker);
  checkShaderStages(checker);
  checkPerfHints(checker);
  checkSamplers(checker);
  checkShaderDrivers(checker);
  checkSinCos(checker);
  checkShaderFeatures(checker);
  checkFloatControls(checker);
  checkShaderLimits(checker);
  checkMixedSamples(checker);
  checkStatCounters(checker);
  checkLifetime(checker);
  checkDestruction(checker);
  checkSafeMode(checker);

  installPipelineFakes();

  checkPipelineCounters(checker);
  checkShaderForwarding(checker);
  checkBusyDestruction(checker);
  checkManagerFailure(checker);
  checkBuiltInLayouts(checker);
  checkBuiltInLayoutFailure(checker);
  checkBuiltInCompute(checker);
  checkBuiltInStages(checker);
  checkBuiltInDefaults(checker);
  checkBuiltInDepthStencil(checker);
  checkBuiltInColor(checker);
  checkBuiltInOverrides(checker);
  checkBuiltInGraphicsFailure(checker);

  checkShaderCacheDisabled(checker);
  checkShaderCache(checker);

  // These bring their own memory functions
  driver().extraDeviceFunctions.clear();
  commands::install();
  checkCommandLists(checker);
  checkCommandListLimit(checker);
  checkQueries(checker);

  driver().extraDeviceFunctions.clear();
  submission::install();
  checkSubmission(checker);

  checker.check(dakt::ranges::all_of(driver().logicalDevices,
                                     [](const auto& device) -> bool {
                                       return device->destroyCalls
                                              == 1
                                              && device->allocations.empty();
                                     }),
                "every Vulkan device is destroyed exactly once, after its buffers and memory");
  checker.check(driver().instancesCreated == driver().instancesDestroyed + 1,
                "every Vulkan instance is destroyed, except for the one that has to stay");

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
