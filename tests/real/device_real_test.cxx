/// @file device_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks instance, adapter and device on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <iostream>
#include <span>
#include <string_view>
#include <utility>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/shader.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::Model;
using test::real::RealDevice;

constexpr VkDeviceSize kMib = VkDeviceSize{1U} << 20U;

void                   checkInstance(test::Checker& checker, const RealDevice& real) {
  const SwvkInstance& instance = *real.instance();

  checker.check(instance.handle() != VK_NULL_HANDLE && instance.adapterCount() != 0U,
                "the instance has adapters");
  checker.check(instance.debugFlags().test(SwvkDebugFlag::kValidation), "validation is requested");
  checker.check(instance.extensions().khrSurface.specVersion
                  != 0U
                  && instance.extensions().extDebugUtils.specVersion
                  != 0U,
                "surfaces and debug utils are enabled");
  checker.check(instance.enumAdapters(static_cast<uint32t>(instance.adapterCount())) == nullptr,
                "there is no adapter past the last");
}

/// @brief Compares the adapter with what the driver answers when it is asked directly
void checkAdapter(test::Checker& checker, const RealDevice& real) {
  SwvkAdapter&           adapter = *real.adapter();
  const SwvkAdapterInfo& info    = adapter.info();

  auto                   vk12    = vk::makeStruct<VkPhysicalDeviceVulkan12Properties>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES);
  auto properties =
    vk::makeStruct<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
  properties.pNext = &vk12;
  adapter.vki()->vkGetPhysicalDeviceProperties2(adapter.handle(), &properties);

  dakt::cout
    << "Adapter: "
    << info.deviceName
    << ", "
    << info.driverName
    << ' '
    << info.driverInfo
    << '\n';

  checker.check(!info.deviceName.empty()
                  && info.deviceName
                  == vk::fixedString(properties.properties.deviceName),
                "device name");
  checker.check(info.vendorId
                  == properties.properties.vendorID
                  && info.deviceId
                  == properties.properties.deviceID
                  && info.deviceType
                  == properties.properties.deviceType
                  && info.driverVersion
                  == properties.properties.driverVersion,
                "device IDs and driver version");
  checker.check(info.driverId
                  == vk12.driverID
                  && info.driverId
                  != VK_DRIVER_ID_MAX_ENUM
                  && adapter.matchesDriver(vk12.driverID)
                  && !info.driverName.empty(),
                "driver");
  checker.check(
    info.luidIsValid
      && dakt::ranges::any_of(info.deviceLuid, [](uint8t value) -> bool { return value != 0U; }),
    "a Windows driver reports a LUID");

  const SwvkAdapterMemoryInfo Memory        = adapter.getMemoryHeapInfo();
  VkDeviceSize                largestDevice = 0U;
  bool                        plausible     = Memory.heapCount != 0U;

  for (const SwvkAdapterMemoryHeapInfo& heap : dakt::span(Memory.heaps).first(Memory.heapCount)) {
    plausible = plausible
                && heap.heapSize
                >= kMib
                && heap.memoryBudget
                != 0U
                && heap.memoryBudget
                <= heap.heapSize;

    if ((heap.heapFlags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U) {
      largestDevice = dakt::max(largestDevice, heap.heapSize);
    }
  }

  checker.check(plausible, "heap sizes and budgets");
  checker.check(largestDevice != 0U && info.deviceMemory == largestDevice, "video memory size");
}

void checkFormats(test::Checker& checker, const RealDevice& real) {
  constexpr VkFormatFeatureFlags2 kTarget        = VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT
                                                   | VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT
                                                   | VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;
  constexpr uint32t               kMinimumExtent = 4'096U;

  const SwvkDevice&               device         = *real.device();

  checker.check((device.getFormatFeatures(VK_FORMAT_B8G8R8A8_UNORM).optimal & kTarget) == kTarget,
                "back buffer format is a render target");

  const auto Limits = device.getFormatLimits({
   .format = VK_FORMAT_B8G8R8A8_UNORM,
   .type   = VK_IMAGE_TYPE_2D,
   .tiling = VK_IMAGE_TILING_OPTIMAL,
   .usage  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
  });
  checker.check(Limits
                  && Limits->maxExtent.width
                  >= kMinimumExtent
                  && (Limits->sampleCounts & VK_SAMPLE_COUNT_4_BIT)
                  != 0U,
                "limits of the back buffer format");

  // Block-compressed formats cannot be render targets
  checker.check(!device
                   .getFormatLimits({
                    .format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
                    .type   = VK_IMAGE_TYPE_2D,
                    .tiling = VK_IMAGE_TILING_OPTIMAL,
                    .usage  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                   })
                   .has_value(),
                "an unsupported combination has no limits");
}

/// @brief Compares the shader options with what the driver answers when it is asked directly
void checkShaderOptions(test::Checker& checker, const RealDevice& real) {
  using enum SwvkShaderCompileFlag;
  using enum SwvkShaderSpirvFlag;

  // What Vulkan guarantees
  constexpr uint32t        kMinUniformBufferSize  = 16'384U;
  constexpr int32t         kMinUniformBufferCount = 12;
  constexpr uint32t        kMaxStorageAlignment   = 256U;

  const SwvkDevice&        device                 = *real.device();
  const SwvkShaderOptions& options                = device.getShaderCompileOptions();
  const auto&              vki                    = real.adapter()->vki();

  auto                     vk12 = vk::makeStruct<VkPhysicalDeviceVulkan12Properties>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES);
  auto properties =
    vk::makeStruct<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
  properties.pNext = &vk12;
  vki->vkGetPhysicalDeviceProperties2(real.adapter()->handle(), &properties);

  const VkPhysicalDeviceLimits& limits = properties.properties.limits;

  checker.check(options.maxUniformBufferSize
                  == limits.maxUniformBufferRange
                  && options.maxUniformBufferSize
                  >= kMinUniformBufferSize,
                "size of uniform buffers");
  checker.check(options.minStorageBufferAlignment
                  == limits.minStorageBufferOffsetAlignment
                  && dakt::has_single_bit(options.minStorageBufferAlignment)
                  && options.minStorageBufferAlignment
                  <= kMaxStorageAlignment,
                "alignment of storage buffers");

  const bool bUnlimited = limits.maxPerStageDescriptorUniformBuffers >= kMaxNumUniformBufferSlots;
  checker.check(bUnlimited ? options.maxUniformBufferCount == -1
                           : options.maxUniformBufferCount
                               >= kMinUniformBufferCount
                               && dakt::cmp_equal(options.maxUniformBufferCount,
                                                  limits.maxPerStageDescriptorUniformBuffers),
                "number of uniform buffers");

  const auto Agrees = [&options](SwvkShaderSpirvFlag flag, VkBool32 supported) -> bool {
    return options.spirv.test(flag) == (supported != VK_FALSE);
  };

  checker.check(Agrees(kSupportsSzInfNanPreserve32, vk12.shaderSignedZeroInfNanPreserveFloat32)
                  && Agrees(kSupportsRte16, vk12.shaderRoundingModeRTEFloat16)
                  && Agrees(kSupportsRte32, vk12.shaderRoundingModeRTEFloat32)
                  && Agrees(kSupportsRtz32, vk12.shaderRoundingModeRTZFloat32)
                  && Agrees(kSupportsDenormFlush32, vk12.shaderDenormFlushToZeroFloat32)
                  && Agrees(kSupportsDenormPreserve64, vk12.shaderDenormPreserveFloat64),
                "float controls");
  checker.check(options.flags.test(kSupports16BitArithmetic)
                  == (device.features().vk12.shaderFloat16 != VK_FALSE),
                "16-bit arithmetic");

  bool untypedLoads = true;

  for (const VkFormat Format : {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT}) {
    auto format3  = vk::makeStruct<VkFormatProperties3>(VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
    auto format2  = vk::makeStruct<VkFormatProperties2>(VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2);
    format2.pNext = &format3;
    vki->vkGetPhysicalDeviceFormatProperties2(real.adapter()->handle(), Format, &format2);

    untypedLoads =
      untypedLoads
      && (format3.optimalTilingFeatures & VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT)
      != 0U;
  }

  checker.check(options.flags.test(kTypedR32LoadRequiresFormat) != untypedLoads,
                "loads without a format");
  checker.check(
    options.spirv.test(kSupportsDescriptorHeap)
      == device.canUseDescriptorHeap()
      && (!device.canUseDescriptorHeap() || options.spirv.test(kSupportsResourceIndexing)),
    "descriptor heaps come with resource indexing");
  checker.check(!options.spirv.test(kZeroScratchMemory), "no game workaround by default");
}

void checkQueues(test::Checker& checker, const RealDevice& real) {
  SwvkDevice&               device = *real.device();
  const SwvkDeviceQueueSet& queues = device.queues();
  const auto&               vkd    = device.vkd();

  checker.check(
    queues.graphics.queueHandle != VK_NULL_HANDLE && queues.transfer.queueHandle != VK_NULL_HANDLE,
    "both queues exist");
  checker.check(
    (queues.graphics.properties.core.queueFamilyProperties.queueFlags & VK_QUEUE_GRAPHICS_BIT)
      != 0U,
    "the graphics queue can draw");
  checker.check(vkd->vkQueueWaitIdle(queues.graphics.queueHandle)
                  == VK_SUCCESS
                  && vkd->vkQueueWaitIdle(queues.transfer.queueHandle)
                  == VK_SUCCESS,
                "queues can be waited for");

  test::real::execute(device, test::real::fullBarrier);
  device.waitForIdle();
}

void checkDefaultDevice(test::Checker& checker) {
  RealDevice real(checker);

  dakt::cout
    << "Descriptor model: "
    << test::real::modelName(test::real::modelOf(*real.device()))
    << '\n';

  checkInstance(checker, real);
  checkAdapter(checker, real);
  checkFormats(checker, real);
  checkQueues(checker, real);
  checkShaderOptions(checker, real);

  {
    // The game may create a second device before it destroys the first
    const Rc<SwvkDevice> Second = real.adapter()->createDevice();
    checker.check(Second->handle() != real.device()->handle(), "an adapter can have two devices");
    Second->waitForIdle();
  }

  real.finish();
}

/// @brief Checks that an object that is left behind would be noticed by the other tests
void checkLeakDetection(test::Checker& checker) {
  RealDevice real(checker);
  real.checkMessages("creating the device");

  const auto& vkd   = real.device()->vkd();
  const auto  Info  = vk::makeStruct<VkEventCreateInfo>(VK_STRUCTURE_TYPE_EVENT_CREATE_INFO);
  VkEvent     Event = VK_NULL_HANDLE;
  checker.check(vkd->vkCreateEvent(vkd->device(), &Info, nullptr, &Event) == VK_SUCCESS,
                "an event is created");

  real.destroyDevice();
  checker.check(real.takeMessages().empty() != real.isValidated(),
                "the validation layer reports a leaked object");
  real.finish();
}

/// @brief Checks the debug modes, which enable further extensions
void checkDebugModes(test::Checker& checker) {
  for (const char* szDebug : {"capture", "markers", "hang"}) {
    RealDevice real(checker, {.debug = szDebug});
    checker.check(real.device()->debugFlags().test(SwvkDebugFlag::kCapture), "objects are named");
    checkQueues(checker, real);
    real.finish();
  }
}

void run(test::Checker& checker) {
  checkDefaultDevice(checker);
  checkLeakDetection(checker);
  checkDebugModes(checker);

  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    checkQueues(checker, real);
    checkShaderOptions(checker, real);
  });
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
