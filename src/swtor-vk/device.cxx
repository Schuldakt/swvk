/// @file device.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The logical Vulkan device and everything that exists once per device
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <config/config.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/pipemanager.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/queue.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_cache.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <swtor-vk/stats.hxx>
#include <swtor-vk/util.hxx>
#include <sync/signal.hxx>
#include <util/env.hxx>
#include <util/error.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <util/version.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// First RADV version that fuses depth-stencil copies by itself
constexpr Version kRadvFusedCopyVersion(25U, 3U, 99U);
/// First Nvidia driver that clears render passes with the right format
constexpr Version kNvidiaClearFormatVersion(560U, 28U, 3U);
/// First Nvidia driver on which resolve attachments with sRGB views of linear images are known to
/// work
constexpr Version kNvidiaSrgbResolveVersion(621U, 47U, 0U);
/// Smallest subgroup size of the AMD GPUs (GFX10 and later) on which compute mip generation is
/// known to work
constexpr uint32t kAmdWave32Size = 32U;
/// First Nvidia driver that converts unsigned integers to unsigned floats
constexpr Version kNvidiaItoFVersion(580U, 0U, 0U);
/// First ANV version that works with shaders that do not write the point size
constexpr Version kAnvPointSizeVersion(25U, 0U, 3U);
/// First Intel GPU architecture (Xe3) on which sin and cos are precise close to zero
constexpr uint32t kIntelXe3Arch        = 30U;

/// Drivers of tile-based GPUs
constexpr auto kTilerDriverIds         = dakt::to_array<VkDriverId>({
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

/// Drivers that optimize large constant arrays to a buffer by themselves
constexpr auto kConstantArrayDriverIds = dakt::to_array<VkDriverId>({
 VK_DRIVER_ID_MESA_RADV,
 VK_DRIVER_ID_MESA_NVK,
 VK_DRIVER_ID_MESA_TURNIP,
 VK_DRIVER_ID_MESA_HONEYKRISP,
 VK_DRIVER_ID_MESA_LLVMPIPE,
 VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA,
});

/// @brief A property of the device and the flag that tells the shader compiler about it
struct FloatControl {
    VkBool32 VkPhysicalDeviceVulkan12Properties::* property = nullptr;
    SwvkShaderSpirvFlags                           flag;
};

// clang-format off
constexpr auto kFloatControls = dakt::to_array<FloatControl>({
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderSignedZeroInfNanPreserveFloat16, .flag = SwvkShaderSpirvFlag::kSupportsSzInfNanPreserve16},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderSignedZeroInfNanPreserveFloat32, .flag = SwvkShaderSpirvFlag::kSupportsSzInfNanPreserve32},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderSignedZeroInfNanPreserveFloat64, .flag = SwvkShaderSpirvFlag::kSupportsSzInfNanPreserve64},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderRoundingModeRTEFloat16, .flag = SwvkShaderSpirvFlag::kSupportsRte16},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderRoundingModeRTEFloat32, .flag = SwvkShaderSpirvFlag::kSupportsRte32},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderRoundingModeRTEFloat64, .flag = SwvkShaderSpirvFlag::kSupportsRte64},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderRoundingModeRTZFloat16, .flag = SwvkShaderSpirvFlag::kSupportsRtz16},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderRoundingModeRTZFloat32, .flag = SwvkShaderSpirvFlag::kSupportsRtz32},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderRoundingModeRTZFloat64, .flag = SwvkShaderSpirvFlag::kSupportsRtz64},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderDenormFlushToZeroFloat16, .flag = SwvkShaderSpirvFlag::kSupportsDenormFlush16},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderDenormFlushToZeroFloat32, .flag = SwvkShaderSpirvFlag::kSupportsDenormFlush32},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderDenormFlushToZeroFloat64, .flag = SwvkShaderSpirvFlag::kSupportsDenormFlush64},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderDenormPreserveFloat16, .flag = SwvkShaderSpirvFlag::kSupportsDenormPreserve16},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderDenormPreserveFloat32, .flag = SwvkShaderSpirvFlag::kSupportsDenormPreserve32},
  {.property = &VkPhysicalDeviceVulkan12Properties::shaderDenormPreserveFloat64, .flag = SwvkShaderSpirvFlag::kSupportsDenormPreserve64},
});
// clang-format on

/// @returns The flags for the float controls that the device supports
auto floatControlFlags(const VkPhysicalDeviceVulkan12Properties& vk12) noexcept
  -> SwvkShaderSpirvFlags {
  SwvkShaderSpirvFlags result;

  for (const FloatControl& control : kFloatControls) {
    if (vk12.*control.property != VK_FALSE) {
      result.set(control.flag);
    }
  }

  if (vk12.roundingModeIndependence != VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE) {
    result.set(SwvkShaderSpirvFlag::kIndependentRoundMode);
  }

  if (vk12.denormBehaviorIndependence != VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE) {
    result.set(SwvkShaderSpirvFlag::kIndependentDenormMode);
  }

  return result;
}

/// @returns Whether arrays of every type of resource can be indexed with any value
auto supportsResourceIndexing(const SwvkDeviceFeatures& features) noexcept -> bool {
  const VkPhysicalDeviceFeatures&         core     = features.core.features;
  const VkPhysicalDeviceVulkan12Features& vk12     = features.vk12;

  const auto                              Required = dakt::to_array<VkBool32>({
   core.shaderUniformBufferArrayDynamicIndexing,
   core.shaderSampledImageArrayDynamicIndexing,
   core.shaderStorageBufferArrayDynamicIndexing,
   core.shaderStorageImageArrayDynamicIndexing,
   vk12.shaderUniformTexelBufferArrayDynamicIndexing,
   vk12.shaderStorageTexelBufferArrayDynamicIndexing,
   vk12.shaderUniformBufferArrayNonUniformIndexing,
   vk12.shaderSampledImageArrayNonUniformIndexing,
   vk12.shaderStorageBufferArrayNonUniformIndexing,
   vk12.shaderStorageImageArrayNonUniformIndexing,
   vk12.shaderUniformTexelBufferArrayNonUniformIndexing,
   vk12.shaderStorageTexelBufferArrayNonUniformIndexing,
  });

  return !dakt::ranges::contains(Required, VkBool32{VK_FALSE});
}

/// @returns The flags that every pipeline needs with the descriptor model of the device
auto getBindingModelFlags(const SwvkDevice& device) noexcept -> VkPipelineCreateFlags2CreateInfo {
  auto result = vk::makeStruct<VkPipelineCreateFlags2CreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);

  if (device.canUseDescriptorHeap()) {
    result.flags |= VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
  }

  if (device.canUseDescriptorBuffer()) {
    result.flags |= VK_PIPELINE_CREATE_2_DESCRIPTOR_BUFFER_BIT_EXT;
  }

  return result;
}

/// @returns Rasterization of built-in pipelines without culling
auto getDefaultRasterizationState(bool hasDepth) noexcept
  -> VkPipelineRasterizationStateCreateInfo {
  auto result = vk::makeStruct<VkPipelineRasterizationStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
  result.cullMode         = VK_CULL_MODE_NONE;
  result.frontFace        = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  result.polygonMode      = VK_POLYGON_MODE_FILL;
  result.depthClampEnable = hasDepth ? VK_TRUE : VK_FALSE;
  result.lineWidth        = 1.0F;
  return result;
}

/// @param aspects Aspects of the depth-stencil format
/// @returns A state that writes depth and stencil through
auto getDefaultDepthStencilState(VkImageAspectFlags aspects) noexcept
  -> VkPipelineDepthStencilStateCreateInfo {
  auto result = vk::makeStruct<VkPipelineDepthStencilStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);

  if ((aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
    result.depthTestEnable  = VK_TRUE;
    result.depthWriteEnable = VK_TRUE;
    result.depthCompareOp   = VK_COMPARE_OP_ALWAYS;
  }

  if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
    constexpr VkStencilOpState kReplace = {
     .failOp      = VK_STENCIL_OP_REPLACE,
     .passOp      = VK_STENCIL_OP_REPLACE,
     .depthFailOp = VK_STENCIL_OP_REPLACE,
     .compareOp   = VK_COMPARE_OP_ALWAYS,
     .compareMask = ~0U,
     .writeMask   = ~0U,
     .reference   = 0U,
    };

    result.stencilTestEnable = VK_TRUE;
    result.front             = kReplace;
    result.back              = kReplace;
  }

  return result;
}

/// @returns Blend state that writes all components without blending
auto getDefaultBlendAttachments() noexcept
  -> dakt::array<VkPipelineColorBlendAttachmentState, kMaxNumRenderTargets> {
  VkPipelineColorBlendAttachmentState attachment = {};
  attachment.colorWriteMask                      = VK_COLOR_COMPONENT_R_BIT
                                                   | VK_COLOR_COMPONENT_G_BIT
                                                   | VK_COLOR_COMPONENT_B_BIT
                                                   | VK_COLOR_COMPONENT_A_BIT;

  dakt::array<VkPipelineColorBlendAttachmentState, kMaxNumRenderTargets> result = {};
  result.fill(attachment);
  return result;
}

/// @returns One past the index of the last color attachment that has a format
auto getColorAttachmentCount(dakt::span<const VkFormat> formats) noexcept -> uint32t {
  uint32t result = 0U;

  for (uint32t i = 0U; i < formats.size(); i++) {
    if (formats[i] != VK_FORMAT_UNDEFINED) {
      result = i + 1U;
    }
  }

  return result;
}

/// @returns The formats that a built-in pipeline renders to. Points into @p state.
auto getRenderingInfo(const util::SwvkBuiltInGraphicsState& state,
                      VkImageAspectFlags depthAspects) noexcept -> VkPipelineRenderingCreateInfo {
  auto result =
    vk::makeStruct<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);

  if (const uint32t Count = getColorAttachmentCount(state.colorFormats); Count != 0U) {
    result.colorAttachmentCount    = Count;
    result.pColorAttachmentFormats = state.colorFormats.data();
  }

  if ((depthAspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
    result.depthAttachmentFormat = state.depthFormat;
  }

  if ((depthAspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
    result.stencilAttachmentFormat = state.depthFormat;
  }

  return result;
}

/// @brief Adds a shader stage to a built-in pipeline, if it has a shader
void addBuiltInStage(SwvkShaderStageInfo&                stages,
                     VkShaderStageFlagBits               stage,
                     const util::SwvkBuiltInShaderStage& shader) {
  if (!shader.code.empty()) {
    stages.addStage(stage, SpirvCodeBuffer(shader.code), shader.spec);
  }
}

/// @returns The time since @p start in microseconds
auto getElapsedTicks(HighResolutionClock::time_point start) -> uint64t {
  const auto Elapsed =
    dakt::chrono::duration_cast<dakt::chrono::microseconds>(HighResolutionClock::now() - start);
  return static_cast<uint64t>(Elapsed.count());
}

} // namespace

SwvkDevice::SwvkDevice(Rc<SwvkInstance>              instance,
                       Rc<SwvkAdapter>               adapter,
                       Rc<vk::DeviceFn>              vkd,
                       const SwvkDeviceCapabilities& caps,
                       const SwvkDeviceQueueSet&     queues,
                       SwvkQueueCallback             queueCallback)
    : m_options(instance->options())
    , m_instance(dakt::move(instance))
    , m_adapter(dakt::move(adapter))
    , m_vkd(dakt::move(vkd))
    , m_debug_flags(m_instance->debugFlags())
    , m_queues(queues)
    , m_features(caps.getFeatures())
    , m_properties(caps.getProperties())
    , m_perf_hints(getPerfHints())
    , m_fine_timer(static_cast<uint32t>(config().timerPeriod))
    , m_diagnostics(
        SwvkFrameDiagnostics::create(vk::fixedString(m_properties.core.properties.deviceName),
                                     m_properties.driverVersion.toString()))
    , m_objects(this)
    , m_checkpoints(this)
    , m_shader_options(determineShaderOptions())
    , m_submission_queue(this, dakt::move(queueCallback)) {
  // Cached shaders are not converted, so there would be nothing to dump
  if (env::getEnvVar("SWVK_SHADER_CACHE") != "0" && SwvkShader::getShaderDumpPath().empty()) {
    m_shader_cache = SwvkShaderCache::getInstance();
  }

  if (m_fine_timer.isActive()) {
    Logger::info(str::format("Timer period: ", config().timerPeriod, " ms"));
  }

  logBindingModel();
}

SwvkDevice::~SwvkDevice() {
  // If we are being destroyed during/after DLL process detachment from TerminateProcess, etc, our
  // CS threads are already destroyed and we cannot synchronize against them. The best we can do
  // is just wait for the Vulkan device to be idle.
  if (this_thread::isInModuleDetachment()) {
    return;
  }

  // Wait for all pending Vulkan commands to be executed before we destroy any resources.
  try {
    waitForIdle();

    // Stop workers explicitly in order to prevent access to structures that are being destroyed.
    m_objects.pipelineManager().stopWorkerThreads();
  } catch (...) {
    // Only writing the error to the log and joining a thread can throw
    dakt::terminate();
  }
}

auto SwvkDevice::canUseGraphicsPipelineLibrary() const noexcept -> bool {
  // Without graphicsPipelineLibraryIndependentInterpolationDecoration, we cannot use this
  // effectively in many games since no client API provides interpolation qualifiers in vertex
  // shaders.
  return m_features.extGraphicsPipelineLibrary.graphicsPipelineLibrary
         != VK_FALSE
         && m_properties.extGraphicsPipelineLibrary
              .graphicsPipelineLibraryIndependentInterpolationDecoration
         != VK_FALSE
         && m_options.enableGraphicsPipelineLibrary
         != Tristate::kFalse;
}

auto SwvkDevice::canUseSampleLocations(VkSampleCountFlags samples) const noexcept -> bool {
  return m_features.extSampleLocations
         != VK_FALSE
         && m_features.extExtendedDynamicState3.extendedDynamicState3SampleLocationsEnable
         != VK_FALSE
         && m_properties.extSampleLocations.variableSampleLocations
         != VK_FALSE
         && (m_properties.extSampleLocations.sampleLocationSampleCounts & samples)
         == samples;
}

auto SwvkDevice::canUseMixedSamples(const Rc<SwvkShader>& shader) const -> bool {
  if (shader == nullptr || !shader->metadata().flags.test(SwvkShaderFlag::kUsesSampleMask)) {
    return false;
  }

  return m_features.amdMixedAttachmentSamples
         != VK_FALSE
         || m_features.nvFramebufferMixedSamples
         != VK_FALSE;
}

auto SwvkDevice::mustTrackPipelineLifetime() const noexcept -> bool {
  // Pipelines are only tracked by default to save address space in 32-bit processes
  return m_options.trackPipelineLifetime == Tristate::kTrue && canUseGraphicsPipelineLibrary();
}

auto SwvkDevice::getDefaultFramebufferSize() const noexcept -> SwvkFramebufferSize {
  const VkPhysicalDeviceLimits& limits = m_properties.core.properties.limits;

  return SwvkFramebufferSize{
   .width  = limits.maxFramebufferWidth,
   .height = limits.maxFramebufferHeight,
   .layers = limits.maxFramebufferLayers,
  };
}

auto SwvkDevice::getShaderPipelineStages() const noexcept -> VkPipelineStageFlags {
  VkPipelineStageFlags result = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                                | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                                | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;

  if (m_features.core.features.geometryShader != VK_FALSE) {
    result |= VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT;
  }

  if (m_features.core.features.tessellationShader != VK_FALSE) {
    result |= VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT
              | VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT;
  }

  return result;
}

auto SwvkDevice::createBuffer(const SwvkBufferCreateInfo& createInfo,
                              VkMemoryPropertyFlags       memoryType) -> Rc<SwvkBuffer> {
  const int64t   Start = SwvkFrameLog::now();
  Rc<SwvkBuffer> buffer =
    makeRc<SwvkBuffer>(this, createInfo, m_objects.memoryManager(), memoryType);

  m_frame_log.addWait(SwvkFrameWait::kCreation, Start);
  return buffer;
}

auto SwvkDevice::createImage(const SwvkImageCreateInfo& createInfo,
                             VkMemoryPropertyFlags      memoryType) -> Rc<SwvkImage> {
  const int64t  Start = SwvkFrameLog::now();
  Rc<SwvkImage> image = makeRc<SwvkImage>(this, createInfo, m_objects.memoryManager(), memoryType);

  m_frame_log.addWait(SwvkFrameWait::kCreation, Start);
  return image;
}

auto SwvkDevice::importImage(const SwvkImageCreateInfo& createInfo,
                             VkImage                    image,
                             VkMemoryPropertyFlags      memoryType) -> Rc<SwvkImage> {
  return makeRc<SwvkImage>(this, createInfo, image, m_objects.memoryManager(), memoryType);
}

auto SwvkDevice::createFence(const SwvkFenceCreateInfo& info) -> Rc<SwvkFence> {
  return makeRc<SwvkFence>(this, info);
}

auto SwvkDevice::createContext() -> Rc<SwvkContext> {
  return makeRc<SwvkContext>(Rc<SwvkDevice>(this));
}

auto SwvkDevice::createGpuEvent() -> Rc<SwvkEvent> {
  return makeRc<SwvkEvent>(Rc<SwvkDevice>(this));
}

auto SwvkDevice::createGpuQuery(VkQueryType type, VkQueryControlFlags flags) -> Rc<SwvkQuery> {
  return makeRc<SwvkQuery>(Rc<SwvkDevice>(this), type, flags);
}

auto SwvkDevice::createRawQuery(VkQueryType type) -> Rc<SwvkGpuQuery> {
  return m_objects.queryPool().allocQuery(type);
}

auto SwvkDevice::createCommandList() -> Rc<SwvkCommandList> {
  return m_recycled_command_lists.retrieveObject(this);
}

auto SwvkDevice::createSampler(const SwvkSamplerKey& key) -> Rc<SwvkSampler> {
  return m_objects.samplerPool().createSampler(key);
}

auto SwvkDevice::createAllocationCache(VkBufferUsageFlags    bufferUsage,
                                       VkMemoryPropertyFlags propertyFlags)
  -> SwvkLocalAllocationCache {
  return m_objects.memoryManager().createAllocationCache(bufferUsage, propertyFlags);
}

auto SwvkDevice::getMemoryStats(uint32t heap) -> SwvkMemoryStats {
  return m_objects.memoryManager().getMemoryStats(heap);
}

auto SwvkDevice::getMemoryAllocationStats(SwvkMemoryAllocationStats& stats)
  -> SwvkSharedAllocationCacheStats {
  m_objects.memoryManager().getAllocationStats(stats);
  return m_objects.memoryManager().getAllocationCacheStats();
}

auto SwvkDevice::createBuiltInPipelineLayout(
  SwvkPipelineLayoutFlags                          flags,
  VkShaderStageFlags                               pushDataStages,
  uint32t                                          pushDataSize,
  dakt::span<const SwvkDescriptorSetLayoutBinding> bindings) -> const SwvkPipelineLayout* {
  SwvkPipelineManager&  manager = m_objects.pipelineManager();
  SwvkPipelineLayoutKey key(SwvkPipelineLayoutType::kBuiltIn, flags);

  if (pushDataSize != 0U) {
    key.addStages(pushDataStages);
    key.addPushData(SwvkPushDataBlock(pushDataStages, 0U, pushDataSize, sizeof(uint32t), 0U));
  }

  if (!bindings.empty()) {
    SwvkDescriptorSetLayoutKey setLayoutKey;

    for (const SwvkDescriptorSetLayoutBinding& binding : bindings) {
      key.addStages(binding.getStageMask());
      setLayoutKey.add(binding);
    }

    key.setDescriptorSetLayouts(dakt::array{manager.createDescriptorSetLayout(setLayoutKey)});
  }

  return manager.createPipelineLayout(key);
}

auto SwvkDevice::createBuiltInComputePipeline(const SwvkPipelineLayout*           layout,
                                              const util::SwvkBuiltInShaderStage& stage)
  -> VkPipeline {
  SwvkShaderStageInfo stages(this, layout);
  stages.addStage(VK_SHADER_STAGE_COMPUTE_BIT, SpirvCodeBuffer(stage.code), stage.spec);

  VkPipelineCreateFlags2CreateInfo flagsInfo = getBindingModelFlags(*this);

  auto                             info =
    vk::makeStruct<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
  info.stage             = stages.getStageInfos().front();
  info.layout            = layout->getPipelineLayout();
  info.basePipelineIndex = -1;

  if (flagsInfo.flags != 0U) {
    flagsInfo.pNext = dakt::exchange(info.pNext, &flagsInfo);
  }

  VkPipeline     Pipeline = VK_NULL_HANDLE;
  const VkResult Status   = m_vkd->vkCreateComputePipelines(
    m_vkd->device(), m_objects.pipelineManager().getDriverCache(), 1U, &info, nullptr, &Pipeline);

  if (Status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to create built-in compute pipeline: ", Status));
  }

  return Pipeline;
}

auto SwvkDevice::createBuiltInGraphicsPipeline(const SwvkPipelineLayout*             layout,
                                               const util::SwvkBuiltInGraphicsState& state)
  -> VkPipeline {
  constexpr usize     kEmbeddedDynamicStates = 4U;

  SwvkShaderStageInfo stages(this, layout);
  addBuiltInStage(stages, VK_SHADER_STAGE_VERTEX_BIT, state.vs);
  addBuiltInStage(stages, VK_SHADER_STAGE_GEOMETRY_BIT, state.gs);
  addBuiltInStage(stages, VK_SHADER_STAGE_FRAGMENT_BIT, state.fs);

  // Attachment format infos, useful to set up state
  const bool               bDepth = state.depthFormat != VK_FORMAT_UNDEFINED;
  const VkImageAspectFlags DepthAspects =
    bDepth ? lookupFormatInfo(state.depthFormat)->aspectMask : VkImageAspectFlags{0U};

  VkPipelineRenderingCreateInfo renderingInfo = getRenderingInfo(state, DepthAspects);

  // Default vertex input state
  const auto ViState = vk::makeStruct<VkPipelineVertexInputStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);

  // Default input assembly state using triangle list
  auto iaState = vk::makeStruct<VkPipelineInputAssemblyStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
  iaState.topology   = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

  // Default viewport state, needs to be defined even if everything is dynamic
  const auto VpState = vk::makeStruct<VkPipelineViewportStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);

  const VkPipelineRasterizationStateCreateInfo RsState = getDefaultRasterizationState(bDepth);
  const VkPipelineDepthStencilStateCreateInfo  DsState = getDefaultDepthStencilState(DepthAspects);

  // Multisample state. Enables rendering to all samples at once.
  const VkSampleMask SampleMask = (1U << static_cast<uint32t>(state.sampleCount)) - 1U;

  auto               msState    = vk::makeStruct<VkPipelineMultisampleStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
  msState.rasterizationSamples = state.sampleCount;
  msState.pSampleMask          = &SampleMask;
  msState.sampleShadingEnable  = VK_FALSE;
  msState.minSampleShading     = 1.0F;

  // Default blend state, only used if color attachments are present
  const auto CbAttachments     = getDefaultBlendAttachments();

  auto       cbState           = vk::makeStruct<VkPipelineColorBlendStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
  cbState.attachmentCount = renderingInfo.colorAttachmentCount;
  cbState.pAttachments = state.cbAttachment != nullptr ? state.cbAttachment : CbAttachments.data();

  // Prepare dynamic states
  SmallVector<VkDynamicState, kEmbeddedDynamicStates> dynamicStates = {
   VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
   VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
  };

  for (const VkDynamicState Dynamic : state.dynamicStates) {
    dynamicStates.push_back(Dynamic);
  }

  auto dyState = vk::makeStruct<VkPipelineDynamicStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
  dyState.dynamicStateCount                  = static_cast<uint32t>(dynamicStates.size());
  dyState.pDynamicStates                     = dynamicStates.data();

  VkPipelineCreateFlags2CreateInfo flagsInfo = getBindingModelFlags(*this);

  auto                             info =
    vk::makeStruct<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
  info.pNext               = &renderingInfo;
  info.stageCount          = static_cast<uint32t>(stages.getStageInfos().size());
  info.pStages             = stages.getStageInfos().data();
  info.pVertexInputState   = state.viState != nullptr ? state.viState : &ViState;
  info.pInputAssemblyState = state.iaState != nullptr ? state.iaState : &iaState;
  info.pViewportState      = &VpState;
  info.pRasterizationState = state.rsState != nullptr ? state.rsState : &RsState;
  info.pMultisampleState   = &msState;
  info.pColorBlendState    = cbState.attachmentCount != 0U ? &cbState : nullptr;
  info.pDynamicState       = &dyState;
  info.layout              = layout->getPipelineLayout();
  info.basePipelineIndex   = -1;

  if (bDepth) {
    info.pDepthStencilState = state.dsState != nullptr ? state.dsState : &DsState;
  }

  if (flagsInfo.flags != 0U) {
    flagsInfo.pNext = dakt::exchange(info.pNext, &flagsInfo);
  }

  VkPipeline     Pipeline = VK_NULL_HANDLE;
  const VkResult Status   = m_vkd->vkCreateGraphicsPipelines(
    m_vkd->device(), m_objects.pipelineManager().getDriverCache(), 1U, &info, nullptr, &Pipeline);

  if (Status != VK_SUCCESS) {
    throw SwvkError(str::format("Failed to create built-in graphics pipeline: ", Status));
  }

  return Pipeline;
}

auto SwvkDevice::createCachedShader(const dakt::string&              name,
                                    const SwvkIrShaderCreateInfo&    createInfo,
                                    const Rc<SwvkIrShaderConverter>& converter) -> Rc<SwvkShader> {
  if (converter == nullptr) {
    return m_shader_cache != nullptr ? m_shader_cache->lookupShader(name, createInfo) : nullptr;
  }

  Rc<SwvkIrShader> shader = makeRc<SwvkIrShader>(createInfo, converter);

  if (m_shader_cache != nullptr) {
    m_shader_cache->addShader(shader);
  }

  return shader;
}

auto SwvkDevice::getStatCounters() -> SwvkStatCounters {
  const SwvkPipelineCount       Pipelines = m_objects.pipelineManager().getPipelineCount();
  const SwvkPipelineWorkerStats Workers   = m_objects.pipelineManager().getWorkerStats();

  // The counters that a subsystem keeps by itself are set here
  SwvkStatCounters result;
  result.setCtr(SwvkStatCounter::kPipeCountGraphics, Pipelines.numGraphicsPipelines);
  result.setCtr(SwvkStatCounter::kPipeCountLibrary, Pipelines.numGraphicsLibraries);
  result.setCtr(SwvkStatCounter::kPipeCountCompute, Pipelines.numComputePipelines);
  result.setCtr(SwvkStatCounter::kPipeTasksDone, Workers.tasksCompleted);
  result.setCtr(SwvkStatCounter::kPipeTasksTotal, Workers.tasksTotal);
  result.setCtr(SwvkStatCounter::kGpuIdleTicks, m_submission_queue.gpuIdleTicks());

  const dakt::scoped_lock Lock(m_stat_lock);
  result.merge(m_stat_counters);
  return result;
}

auto SwvkDevice::getCurrentFrameId() const -> uint32t {
  const dakt::scoped_lock Lock(m_stat_lock);
  return static_cast<uint32t>(m_stat_counters.getCtr(SwvkStatCounter::kQueuePresentCount));
}

void SwvkDevice::presentImage(const Rc<Presenter>&   presenter,
                              uint64t                frameId,
                              const SwvkFrameRecord& record) {
  // Nobody else uses this value, frames end on the CS thread
  constexpr int64t kNsPerUs = 1'000;
  const int64t     ShaderWait =
    static_cast<int64t>(m_objects.pipelineManager().stats().drawWaitTime) * kNsPerUs;

  SwvkFrameRecord current = record;
  current.shaderWait      = ShaderWait - dakt::exchange(m_presented_shader_wait, ShaderWait);

  m_submission_queue.present(presenter, frameId, current);

  addStatCtr(SwvkStatCounter::kQueuePresentCount, 1U);

  // What was submitted since the last frame
  uint64t draws = 0U;

  {
    const dakt::scoped_lock Lock(m_stat_lock);
    const uint64t           Total = m_stat_counters.getCtr(SwvkStatCounter::kCmdDrawCalls);
    draws                         = Total - dakt::exchange(m_presented_draws, Total);
  }

  m_objects.pipelineManager().notifyPresent(draws);
}

void SwvkDevice::submitCommandList(const Rc<SwvkCommandList>& commandList, uint64t submissionId) {
  // Before the submission: the queue resets the counters of the list when it is done with it
  {
    const dakt::scoped_lock Lock(m_stat_lock);
    m_stat_counters.merge(commandList->statCounters());
  }

  m_submission_queue.submit(commandList, submissionId);
}

void SwvkDevice::waitForFence(sync::Fence& fence, uint64t value) {
  if (fence.value() >= value) {
    return;
  }

  const auto Start = HighResolutionClock::now();
  fence.wait(value);
  // The only fence that anybody waits for counts the memory of uploads
  m_frame_log.addWait(SwvkFrameWait::kUpload, Start.time_since_epoch().count());

  addStatCtr(SwvkStatCounter::kGpuSyncCount, 1U);
  addStatCtr(SwvkStatCounter::kGpuSyncTicks, getElapsedTicks(Start));
}

void SwvkDevice::waitForResource(const SwvkPagedResource& resource, SwvkAccess access) {
  if (!resource.isInUse(access)) {
    return;
  }

  const auto Start = HighResolutionClock::now();

  m_submission_queue.synchronizeUntil(
    [&resource, access]() noexcept -> bool { return !resource.isInUse(access); });
  m_frame_log.addWait(SwvkFrameWait::kResource, Start.time_since_epoch().count());

  addStatCtr(SwvkStatCounter::kGpuSyncCount, 1U);
  addStatCtr(SwvkStatCounter::kGpuSyncTicks, getElapsedTicks(Start));
}

void SwvkDevice::logDeviceLoss() {
  if (m_debug_flags.test(SwvkDebugFlag::kHang)
      || m_features.khrDeviceFault.deviceFault
      != VK_FALSE) {
    m_checkpoints.printHangInfo();
  }
}

void SwvkDevice::waitForIdle() {
  m_submission_queue.waitForIdle();
  m_submission_queue.lockDeviceQueue();

  if (m_vkd->vkDeviceWaitIdle(m_vkd->device()) != VK_SUCCESS) {
    Logger::error("SwvkDevice: waitForIdle: Operation failed");
  }

  m_submission_queue.unlockDeviceQueue();
}

auto SwvkDevice::getPerfHints() const noexcept -> SwvkDevicePerfHints {
  const bool          bRadv      = m_adapter->matchesDriver(VK_DRIVER_ID_MESA_RADV);
  const bool          bNvidia    = m_adapter->matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY);
  const bool          bAmdDriver = m_adapter->matchesDriver(VK_DRIVER_ID_AMD_OPEN_SOURCE)
                                   || m_adapter->matchesDriver(VK_DRIVER_ID_AMD_PROPRIETARY);

  SwvkDevicePerfHints hints;

  // RADV properly fuses depth-stencil copies now
  hints.preferFbDepthStencilCopy =
    m_features.extShaderStencilExport
    != VK_FALSE
    && (bAmdDriver
        || m_adapter->matchesDriver(VK_DRIVER_ID_MESA_RADV, Version(), kRadvFusedCopyVersion));

  // Older Nvidia drivers sometimes use the wrong format to interpret the clear color in render
  // pass clears.
  hints.renderPassClearFormatBug =
    m_adapter->matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY, Version(), kNvidiaClearFormatVersion);

  // There's a similar bug that affects resolve attachments
  hints.renderPassResolveFormatBug = bNvidia;

  // Upstream does not use resolve attachments for sRGB views on any Nvidia driver
  hints.renderPassResolveSrgbBug =
    m_adapter->matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY, Version(), kNvidiaSrgbResolveVersion);

  // vkCmdClearColorImage on an image without attachment usage: some time after the GPU is done with
  // it, there is another write to the memory. The device is lost if that is gone by then. Seen in
  // 621.47 with nothing but clears and new images. No version is known to be without it.
  hints.clearImageBug = bNvidia;

  // On tilers we need to respect render passes some more. Most of these drivers probably can't
  // run SWVK anyway, but might as well
  bool tilerMode =
    dakt::ranges::any_of(kTilerDriverIds, [this](VkDriverId driver) noexcept -> bool {
      return m_adapter->matchesDriver(driver);
    });

  applyTristate(tilerMode, m_options.tilerMode);
  hints.preferRenderPassOps = tilerMode;
  hints.preferCachedMemory  = tilerMode;

  // Compute-based mip generation has some potential for performance regressions or driver issues.
  // Just enable it on Nvidia and RADV (GFX10+) for now, where it is proven to work.
  hints.preferComputeMipGen =
    bNvidia || (bRadv && m_properties.vk13.minSubgroupSize == kAmdWave32Size);

  // On AMD we can expect it to be optimal to simply pass the heap offset to descriptor memory
  // through as-is to avoid some ALU. Some other vendors are more sensitive towards knowing
  // descriptor alignment.
  hints.preferDescriptorByteOffsets = bRadv || bAmdDriver;

  return hints;
}

auto SwvkDevice::determineShaderOptions() const -> SwvkShaderOptions {
  using enum SwvkShaderCompileFlag;
  using enum SwvkShaderSpirvFlag;

  const VkPhysicalDeviceLimits& limits  = m_properties.core.properties.limits;

  const auto                    Matches = [this](VkDriverId driver) noexcept -> bool {
    return m_adapter->matchesDriver(driver);
  };

  const bool        bRadv = Matches(VK_DRIVER_ID_MESA_RADV);

  SwvkShaderOptions options;
  options.minStorageBufferAlignment = static_cast<uint32t>(limits.minStorageBufferOffsetAlignment);

  if (m_features.vk12.shaderFloat16 != VK_FALSE) {
    options.flags.set(kSupports16BitArithmetic);
  }

  if (m_features.vk11.storagePushConstant16
      != VK_FALSE
      && m_features.vk12.storagePushConstant8
      != VK_FALSE) {
    options.flags.set(kSupportsSubDwordPushData);
  }

  // Need to tag typed storage image loads with the format on some devices
  const VkFormatFeatureFlags2 R32Features = getFormatFeatures(VK_FORMAT_R32_SFLOAT).optimal
                                            & getFormatFeatures(VK_FORMAT_R32_UINT).optimal
                                            & getFormatFeatures(VK_FORMAT_R32_SINT).optimal;

  if ((R32Features & VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT) == 0U) {
    options.flags.set(kTypedR32LoadRequiresFormat);
  }

  // Up to the Intel Xe2 GPU architecture, the hardware sin/cos precision was low (but spec
  // compliant) close to zero, which causes rendering issues in some games. Precision close to 0 is
  // significantly improved with Xe3 (arch 30) and newer.
  bool lowerSinCos = (Matches(VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA)
                      || Matches(VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS))
                     && (m_features.intelDeviceInfo
                         == VK_FALSE
                         || m_properties.intelDeviceInfo.deviceIpVersionArch
                         < kIntelXe3Arch);
  applyTristate(lowerSinCos, m_options.lowerSinCos);

  if (lowerSinCos) {
    options.flags.set(kLowerSinCos);
  }

  // RADV generally does the right thing for f32tof16 and int conversions by default
  if (!bRadv) {
    options.flags.set(kLowerFtoI, kLowerF32toF16);
  }

  // Enable game workarounds
  if (m_options.zeroShaderScratchMemory) {
    options.spirv.set(kZeroScratchMemory);
  }

  // On AMD, push constant BDA will not be worse than going through a descriptor
  if (bRadv || Matches(VK_DRIVER_ID_AMD_OPEN_SOURCE) || Matches(VK_DRIVER_ID_AMD_PROPRIETARY)) {
    options.flags.set(kLowerInBoundsCbvToBda);
  }

  // Converting unsigned integers to float should return an unsigned float, but Nvidia drivers
  // prior to 580 don't agree
  if (m_adapter->matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY, Version(), kNvidiaItoFVersion)) {
    options.flags.set(kLowerItoF);
  }

  // Forward UBO device limit as-is
  options.maxUniformBufferSize = limits.maxUniformBufferRange;

  if (limits.maxPerStageDescriptorUniformBuffers < kMaxNumUniformBufferSlots) {
    options.maxUniformBufferCount = static_cast<int32t>(limits.maxPerStageDescriptorUniformBuffers);
  }

  // ANV up to mesa 25.0.2 breaks when we *don't* explicitly write point size
  if (m_adapter->matchesDriver(
        VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, Version(), kAnvPointSizeVersion)) {
    options.spirv.set(kExportPointSize);
  }

  if (m_features.nvRawAccessChains.shaderRawAccessChains != VK_FALSE) {
    options.spirv.set(kSupportsNvRawAccessChains);
  }

  // Mesa drivers generally optimize large constant arrays to a buffer, some other drivers do not
  // and suffer a significant performance loss. Enable lowering on those drivers.
  if (dakt::ranges::none_of(kConstantArrayDriverIds, Matches)) {
    options.flags.set(kLowerConstantArrays);
  }

  options.spirv.set(floatControlFlags(m_properties.vk12));

  if (m_features.khrShaderFloatControls2.shaderFloatControls2 != VK_FALSE) {
    options.spirv.set(kSupportsFloatControls2);
  }

  // Descriptor heap implicitly also enables resource indexing
  if (canUseDescriptorHeap()) {
    options.spirv.set(kSupportsDescriptorHeap, kSupportsResourceIndexing);
  }

  if (supportsResourceIndexing(m_features)) {
    options.spirv.set(kSupportsResourceIndexing);
  }

  return options;
}

void SwvkDevice::logBindingModel() const {
  dakt::string_view descriptorModel = "Legacy";

  if (canUseDescriptorHeap()) {
    descriptorModel = "Descriptor heap";
  } else if (canUseDescriptorBuffer()) {
    descriptorModel = "Descriptor buffer";
  }

  Logger::info(str::format("Binding model: ", descriptorModel));
}

DAKTLIB_END_NAMESPACE_SWVK
