/// @file context_blit_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the scratch memory of mip map generation, with and without memory for it
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/context_access.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_sampler.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::context {

struct ScratchBuffer {
    using Type = Rc<SwvkBuffer> SwvkContext::*;
    friend auto                 memberOf(ScratchBuffer tag) noexcept -> Type;
};

template struct Expose<ScratchBuffer, &SwvkContext::m_scratch_buffer>;

} // namespace test::context

namespace {

namespace fake            = test::fake;
namespace cmd             = test::fake::cmd;

/// Each one needs a counter, so that the scratch buffer is soon used up
constexpr uint32t kLayers = 1'024U;

/// @brief What the driver was called with
struct DriverState {
    /// Lists that the GPU is done with
    dakt::atomic<uint32t> finished = 0U;
    /// For each time that counters were set to zero, how many lists were done before
    dakt::vector<uint32t> fills;
    /// Whether each debug label of a command buffer ends in the same one
    bool labelsMatch = true;
};

auto driverState() -> DriverState& {
  static DriverState instance;
  return instance;
}

VKAPI_ATTR void VKAPI_CALL fillBuffer(
  VkCommandBuffer commands, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size, uint32t data) {
  driverState().fills.push_back(driverState().finished);
  cmd::detail::record(commands, "FillBuffer", buffer, offset, size, data);
}

/// @brief Takes long enough that a context which does not wait goes on before the list is done
VKAPI_ATTR auto VKAPI_CALL queueSubmit(VkQueue              queue,
                                       uint32t              count,
                                       const VkSubmitInfo2* submits,
                                       VkFence              fence) -> VkResult {
  constexpr dakt::chrono::milliseconds kDuration(50);

  for (const VkSubmitInfo2& submit : dakt::span(submits, count)) {
    for (const VkCommandBufferSubmitInfo& info :
         dakt::span(submit.pCommandBufferInfos, submit.commandBufferInfoCount)) {
      int32t depth = 0;

      for (const dakt::string& line : cmd::commandsOf(info.commandBuffer)) {
        depth                     += line.starts_with("BeginDebugUtilsLabel") ? 1 : 0;
        depth                     -= line.starts_with("EndDebugUtilsLabel") ? 1 : 0;
        driverState().labelsMatch  = driverState().labelsMatch && depth >= 0;
      }

      driverState().labelsMatch = driverState().labelsMatch && depth == 0;
    }
  }

  dakt::this_thread::sleep_for(kDuration);
  driverState().finished += 1U;
  return cmd::detail::queueSubmit(queue, count, submits, fence);
}

VKAPI_ATTR auto VKAPI_CALL createPipelines(VkDevice /*device*/,
                                           VkPipelineCache /*cache*/,
                                           uint32t count,
                                           const VkComputePipelineCreateInfo* /*infos*/,
                                           const VkAllocationCallbacks* /*allocator*/,
                                           VkPipeline* pipelines) -> VkResult {
  dakt::ranges::fill(dakt::span(pipelines, count), cmd::makeHandle<VkPipeline>(1U));
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroyPipeline(VkDevice /*device*/,
                                           VkPipeline /*pipeline*/,
                                           const VkAllocationCallbacks* /*allocator*/) {
}

VKAPI_ATTR void VKAPI_CALL getFormatProperties(VkPhysicalDevice /*device*/,
                                               VkFormat /*format*/,
                                               VkFormatProperties2* out) {
  if (auto* pProperties =
        fake::findStruct<VkFormatProperties3>(out->pNext, VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
      pProperties != nullptr) {
    pProperties->optimalTilingFeatures = ~VkFormatFeatureFlags2{0U};
  }
}

VKAPI_ATTR auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  return dakt::string_view(name) == "vkGetPhysicalDeviceFormatProperties2"
           ? util::functionCast<PFN_vkVoidFunction>(&getFormatProperties)
           : cmd::getInstanceProcAddr(instance, name);
}

/// @brief Turns on what the shader for mip maps needs
void adjustFeatures(VkPhysicalDeviceFeatures2& features) {
  fake::sampler::detail::adjustFeatures(features);

  if (auto* pFeatures =
        fake::findStruct<VkPhysicalDeviceShaderSubgroupUniformControlFlowFeaturesKHR>(
          features.pNext,
          VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_UNIFORM_CONTROL_FLOW_FEATURES_KHR);
      pFeatures != nullptr) {
    pFeatures->shaderSubgroupUniformControlFlow = VK_TRUE;
  }
}

void adjustProperties(VkPhysicalDeviceProperties2& properties) {
  constexpr uint32t      kSharedMemory = 65'536U;
  constexpr VkDeviceSize kAlignment    = 16U;

  fake::sampler::detail::adjustProperties(properties);
  properties.properties.limits.maxComputeSharedMemorySize      = kSharedMemory;
  properties.properties.limits.minStorageBufferOffsetAlignment = kAlignment;
}

/// @brief Creates a device that generates mip maps with a shader
auto createDevice(const char* debug) -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kHeapSize = 256U * fake::memory::kMib;

  cmd::reset();

  fake::Device device;
  fake::descriptor::useModel(device, fake::descriptor::Model::kLegacy, false);
  device.driverId         = VK_DRIVER_ID_NVIDIA_PROPRIETARY;
  device.adjustFeatures   = &adjustFeatures;
  device.adjustProperties = &adjustProperties;
  device.extensions.emplace_back(VK_KHR_SHADER_SUBGROUP_UNIFORM_CONTROL_FLOW_EXTENSION_NAME);

  for (VkMemoryHeap& heap : device.heaps) {
    heap.size = kHeapSize;
  }

  ::SetEnvironmentVariableA("SWVK_CONFIG", "");
  ::SetEnvironmentVariableA("SWVK_DEBUG", debug);
  fake::driver().devices = {device};

  // The device keeps the instance alive
  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @returns A view of all levels of a new image, for which a shader can generate mip maps
auto createMipView(SwvkDevice& device) -> Rc<SwvkImageView> {
  SwvkImageCreateInfo info;
  info.type        = VK_IMAGE_TYPE_2D;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.format      = VK_FORMAT_R8G8B8A8_UNORM;
  info.extent      = {.width = 4U, .height = 4U, .depth = 1U};
  info.numLayers   = kLayers;
  info.mipLevels   = 3U;
  info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
  info.stages      = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  info.access      = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  info.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

  SwvkImageViewKey key;
  key.viewType   = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  key.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
  key.format     = info.format;
  key.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
  key.mipCount   = static_cast<uint8t>(info.mipLevels);
  key.layerCount = static_cast<uint16t>(kLayers);

  return device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)->createView(key);
}

/// @brief Allocates memory of the kind that a buffer needs until there is none left
auto exhaustMemory(SwvkBuffer& buffer) -> dakt::vector<Rc<SwvkResourceAllocation>> {
  // More than any function is called, so that the device cannot get further memory
  constexpr uint32t                        kAlwaysFails = 1'000'000U;
  dakt::vector<Rc<SwvkResourceAllocation>> allocations;

  test::fake::memory::state().allocateFailures = kAlwaysFails;

  while (Rc<SwvkResourceAllocation> allocation = buffer.allocateStorage()) {
    allocations.push_back(dakt::move(allocation));
  }

  return allocations;
}

/// @brief Generates mip maps until the scratch buffer is used up twice
void checkScratchBuffer(test::Checker& checker, bool hasMemory, const char* debug) {
  constexpr VkDeviceSize kCounters = kLayers * sizeof(uint32t);

  const Rc<SwvkDevice>   Device    = createDevice(debug);
  const Rc<SwvkContext>  Context   = Device->createContext();
  Context->beginRecording(Device->createCommandList());

  driverState().finished       = 0U;
  driverState().labelsMatch    = true;

  const Rc<SwvkImageView> View = createMipView(*Device);
  Context->generateMipmaps(View, VK_FILTER_LINEAR);

  // Whatever the context allocated by itself is not part of the count
  driverState().fills.clear();

  const Rc<SwvkBuffer>&            buffer  = (*Context).*memberOf(test::context::ScratchBuffer{});
  const Rc<SwvkResourceAllocation> Storage = buffer->storage();
  const auto                       Slots   = static_cast<uint32t>(buffer->info().size / kCounters);

  dakt::vector<Rc<SwvkResourceAllocation>> hoard;

  if (!hasMemory) {
    hoard = exhaustMemory(*buffer);
    checker.check(!hoard.empty() && buffer->allocateStorage() == nullptr, "no memory is left");
  }

  for (uint32t i = 1U; i < 2U * Slots; i++) {
    Context->generateMipmaps(View, VK_FILTER_LINEAR);
  }

  checker.check((buffer->storage() == Storage) != hasMemory, "new storage if there is memory");

  test::fake::memory::state().allocateFailures = 0U;
  Device->submitCommandList(Context->endRecording(nullptr), 0U);
  Device->waitForIdle();

  // The first use of the first slot is not among them
  dakt::vector<uint32t> expected(Slots - 1U, 0U);
  expected.resize((2U * Slots) - 1U, hasMemory ? 0U : 1U);
  checker.check(driverState().fills == expected,
                "without memory, the GPU is done with the counters before they are used again");
  checker.check(driverState().finished == (hasMemory ? 1U : 2U), "number of submissions");
  checker.check(driverState().labelsMatch, "every debug label ends in its command buffer");
  checker.check(cmd::state().errors == 0U && test::fake::memory::state().errors == 0U,
                "Vulkan is used correctly");
}

void run(test::Checker& checker) {
  using util::functionCast;

  test::fake::addDeviceFunctions(dakt::to_array<test::fake::FunctionEntry>({
   {"vkCreateComputePipelines", functionCast<PFN_vkVoidFunction>(&createPipelines)},
   {       "vkDestroyPipeline", functionCast<PFN_vkVoidFunction>(&destroyPipeline)},
   {         "vkCmdFillBuffer",      functionCast<PFN_vkVoidFunction>(&fillBuffer)},
   {          "vkQueueSubmit2",     functionCast<PFN_vkVoidFunction>(&queueSubmit)},
  }));
  cmd::install();

  for (const char* szDebug : {"", "capture"}) {
    for (const bool bHasMemory : {true, false}) {
      checkScratchBuffer(checker, bHasMemory, szDebug);
    }
  }

  checker.check(cmd::isClean(), "nothing is left");
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::swvk::run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
