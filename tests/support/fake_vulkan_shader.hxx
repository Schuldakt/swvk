/// @file fake_vulkan_shader.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Pipeline and shader module functions for the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_SHADER_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_SHADER_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// Usage: call install() once before the first device is created. It installs the descriptor fakes
// as well. Prepare the fake device with useModel() and create the instance with
// descriptor_info::getInstanceProcAddr. Every pipeline is then found in state().
namespace test::fake::shader {

/// @brief A shader stage of a pipeline
struct Stage {
    VkShaderStageFlagBits stage = VK_SHADER_STAGE_FLAG_BITS_MAX_ENUM;
    dakt::string          entryPoint;
    /// Either the code or the module identifier is empty
    dakt::vector<uint32t> code;
    dakt::vector<uint8t>  identifier;
    bool                  hasMapping  = false;
    bool                  hasSpecInfo = false;
};

/// @brief Multisample state of a pipeline
struct Multisample {
    VkSampleCountFlagBits samples       = VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM;
    bool                  sampleShading = false;
    bool                  hasSampleMask = false;
};

/// @brief A pipeline. Its address is the Vulkan handle.
struct Pipeline {
    VkPipelineBindPoint               bindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkPipelineCreateFlags2            flags        = 0U;
    VkGraphicsPipelineLibraryFlagsEXT libraryFlags = 0U;
    VkPipelineLayout                  layout       = VK_NULL_HANDLE;
    dakt::vector<Stage>               stages;
    dakt::vector<VkDynamicState>      dynamicStates;
    /// Empty if the pipeline was created without the state
    dakt::optional<uint32t>     patchControlPoints;
    dakt::optional<bool>        rasterizerDiscard;
    dakt::optional<bool>        depthClip;
    dakt::optional<Multisample> multisample;
    bool                        hasDepthStencil = false;
    bool                        hasViewport     = false;
    int                         destroyCalls    = 0;
};

/// @brief What the functions were asked to do, and how they behave
struct State {
    /// Every pipeline, in the order of creation, including destroyed ones
    dakt::vector<dakt::unique_ptr<Pipeline>> pipelines;
    /// Calls that create pipelines, including failed ones
    int createCalls      = 0;
    /// Calls that query a module identifier
    int identifierCalls  = 0;
    /// Number of upcoming creations that fail. Counts down to zero.
    int createFailures   = 0;
    /// Whether pipelines are found in the driver's cache when compiling them is not allowed
    bool cached          = true;

    /// Optional features that the next device reports
    bool dynamicState3   = false;
    bool sampleLocations = false;
    bool identifiers     = false;
};

/// @returns The state of the one fake driver
inline auto state() -> State& {
  static State instance;
  return instance;
}

/// Number of bytes in a fake module identifier
inline constexpr uint32t kIdentifierSize = 8U;

namespace detail {

using descriptor::detail::handleOf;
using descriptor::detail::objectOf;

[[nodiscard]] inline auto copyStage(const VkPipelineShaderStageCreateInfo& info) -> Stage {
  Stage result;
  result.stage       = info.stage;
  result.entryPoint  = info.pName;
  result.hasSpecInfo = info.pSpecializationInfo != nullptr;
  result.hasMapping =
    vk::scanChain(info.pNext, VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT)
    != nullptr;

  if (const auto* pModule = static_cast<const VkShaderModuleCreateInfo*>(
        vk::scanChain(info.pNext, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO));
      pModule != nullptr) {
    const dakt::span Code(pModule->pCode, pModule->codeSize / sizeof(uint32t));
    result.code.assign(Code.begin(), Code.end());
  }

  if (const auto* pIdentifier =
        static_cast<const VkPipelineShaderStageModuleIdentifierCreateInfoEXT*>(vk::scanChain(
          info.pNext, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT));
      pIdentifier != nullptr) {
    const dakt::span Bytes(pIdentifier->pIdentifier, pIdentifier->identifierSize);
    result.identifier.assign(Bytes.begin(), Bytes.end());
  }

  return result;
}

[[nodiscard]] inline auto getFlags(const void* pNext) noexcept -> VkPipelineCreateFlags2 {
  const auto* pFlags = static_cast<const VkPipelineCreateFlags2CreateInfo*>(
    vk::scanChain(pNext, VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO));
  return pFlags != nullptr ? pFlags->flags : VkPipelineCreateFlags2{0U};
}

/// @returns The result of a creation that requests @p flags
[[nodiscard]] inline auto getResult(VkPipelineCreateFlags2 flags) noexcept -> VkResult {
  State& fake       = state();
  fake.createCalls += 1;

  if ((flags & VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0U && !fake.cached) {
    return VK_PIPELINE_COMPILE_REQUIRED;
  }

  if (fake.createFailures > 0) {
    fake.createFailures -= 1;
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }

  return VK_SUCCESS;
}

inline void copyRasterizer(Pipeline& pipeline, const VkPipelineRasterizationStateCreateInfo& info) {
  pipeline.rasterizerDiscard = info.rasterizerDiscardEnable != VK_FALSE;

  if (const auto* pClip =
        static_cast<const VkPipelineRasterizationDepthClipStateCreateInfoEXT*>(vk::scanChain(
          info.pNext, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT));
      pClip != nullptr) {
    pipeline.depthClip = pClip->depthClipEnable != VK_FALSE;
  }
}

/// Creates one pipeline per call, which is all the backend asks for
VKAPI_ATTR inline auto VKAPI_CALL
createGraphicsPipelines(VkDevice /*device*/,
                        VkPipelineCache /*cache*/,
                        uint32t /*count*/,
                        const VkGraphicsPipelineCreateInfo* info,
                        const VkAllocationCallbacks* /*allocator*/,
                        VkPipeline* out) -> VkResult {
  const VkPipelineCreateFlags2 Flags  = getFlags(info->pNext);
  const VkResult               Result = getResult(Flags);
  *out                                = VK_NULL_HANDLE;

  if (Result != VK_SUCCESS) {
    return Result;
  }

  Pipeline& pipeline       = *state().pipelines.emplace_back(dakt::make_unique<Pipeline>());
  pipeline.flags           = Flags;
  pipeline.layout          = info->layout;
  pipeline.hasDepthStencil = info->pDepthStencilState != nullptr;
  pipeline.hasViewport     = info->pViewportState != nullptr;

  for (const VkPipelineShaderStageCreateInfo& stage : dakt::span(info->pStages, info->stageCount)) {
    pipeline.stages.push_back(copyStage(stage));
  }

  if (const auto* pLibrary = static_cast<const VkGraphicsPipelineLibraryCreateInfoEXT*>(
        vk::scanChain(info->pNext, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT));
      pLibrary != nullptr) {
    pipeline.libraryFlags = pLibrary->flags;
  }

  if (info->pDynamicState != nullptr) {
    pipeline.dynamicStates = descriptor::detail::copyArray(info->pDynamicState->pDynamicStates,
                                                           info->pDynamicState->dynamicStateCount);
  }

  if (info->pTessellationState != nullptr) {
    pipeline.patchControlPoints = info->pTessellationState->patchControlPoints;
  }

  if (info->pRasterizationState != nullptr) {
    copyRasterizer(pipeline, *info->pRasterizationState);
  }

  if (info->pMultisampleState != nullptr) {
    pipeline.multisample = Multisample{
     .samples       = info->pMultisampleState->rasterizationSamples,
     .sampleShading = info->pMultisampleState->sampleShadingEnable != VK_FALSE,
     .hasSampleMask = info->pMultisampleState->pSampleMask != nullptr,
    };
  }

  *out = handleOf<VkPipeline>(pipeline);
  return VK_SUCCESS;
}

/// Creates one pipeline per call, which is all the backend asks for
VKAPI_ATTR inline auto VKAPI_CALL createComputePipelines(VkDevice /*device*/,
                                                         VkPipelineCache /*cache*/,
                                                         uint32t /*count*/,
                                                         const VkComputePipelineCreateInfo* info,
                                                         const VkAllocationCallbacks* /*allocator*/,
                                                         VkPipeline* out) -> VkResult {
  const VkPipelineCreateFlags2 Flags  = getFlags(info->pNext);
  const VkResult               Result = getResult(Flags);
  *out                                = VK_NULL_HANDLE;

  if (Result != VK_SUCCESS) {
    return Result;
  }

  Pipeline& pipeline = *state().pipelines.emplace_back(dakt::make_unique<Pipeline>());
  pipeline.bindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
  pipeline.flags     = Flags;
  pipeline.layout    = info->layout;
  pipeline.stages.push_back(copyStage(info->stage));

  *out = handleOf<VkPipeline>(pipeline);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyPipeline(VkDevice /*device*/,
                                                  VkPipeline pipeline,
                                                  const VkAllocationCallbacks* /*allocator*/) {
  if (pipeline != VK_NULL_HANDLE) {
    objectOf<Pipeline>(pipeline).destroyCalls += 1;
  }
}

/// The identifier is the number of words in the code, in every byte
VKAPI_ATTR inline void VKAPI_CALL getShaderModuleCreateInfoIdentifier(
  VkDevice /*device*/, const VkShaderModuleCreateInfo* info, VkShaderModuleIdentifierEXT* out) {
  state().identifierCalls += 1;

  out->identifierSize      = kIdentifierSize;
  dakt::ranges::fill(dakt::span(out->identifier).first(kIdentifierSize),
                     static_cast<uint8t>(info->codeSize / sizeof(uint32t)));
}

inline void adjustFeatures(VkPhysicalDeviceFeatures2& features) {
  descriptor::detail::adjustFeatures(features);

  if (auto* pDynamic = findStruct<VkPhysicalDeviceExtendedDynamicState3FeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT);
      pDynamic != nullptr) {
    pDynamic->extendedDynamicState3DepthClipEnable       = VK_TRUE;
    pDynamic->extendedDynamicState3RasterizationSamples  = VK_TRUE;
    pDynamic->extendedDynamicState3SampleMask            = VK_TRUE;
    pDynamic->extendedDynamicState3AlphaToCoverageEnable = VK_TRUE;
    pDynamic->extendedDynamicState3SampleLocationsEnable = VK_TRUE;
  }

  if (auto* pIdentifier = findStruct<VkPhysicalDeviceShaderModuleIdentifierFeaturesEXT>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_FEATURES_EXT);
      pIdentifier != nullptr) {
    pIdentifier->shaderModuleIdentifier = VK_TRUE;
  }
}

inline void adjustProperties(VkPhysicalDeviceProperties2& properties) {
  descriptor::detail::adjustProperties(properties);

  if (auto* pLocations = findStruct<VkPhysicalDeviceSampleLocationsPropertiesEXT>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT);
      pLocations != nullptr) {
    pLocations->variableSampleLocations = VK_TRUE;
  }
}

} // namespace detail

/// @brief Makes a device use the given descriptor model, and the optional features in @ref state
/// @param device The device, not in use yet
/// @param model The descriptor model
/// @param pipelineLibraries Whether graphics pipeline libraries are supported
inline void useModel(Device& device, descriptor::Model model, bool pipelineLibraries) {
  descriptor::useModel(device, model, pipelineLibraries);

  device.adjustFeatures   = &detail::adjustFeatures;
  device.adjustProperties = &detail::adjustProperties;

  if (state().dynamicState3) {
    device.extensions.emplace_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
  }

  if (state().sampleLocations) {
    device.extensions.emplace_back(VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME);
  }

  if (state().identifiers) {
    device.extensions.emplace_back(VK_EXT_SHADER_MODULE_IDENTIFIER_EXTENSION_NAME);
  }
}

/// @returns The fake pipeline behind a Vulkan handle
[[nodiscard]] inline auto pipelineOf(VkPipeline handle) noexcept -> Pipeline& {
  return detail::objectOf<Pipeline>(handle);
}

/// @brief Adds the functions to the fake driver, including those of @ref descriptor. Call it
///        once, before a device is created.
inline void install() {
  using util::functionCast;

  descriptor::install();

  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkCreateGraphicsPipelines", functionCast<PFN_vkVoidFunction>(&detail::createGraphicsPipelines)},
    {"vkCreateComputePipelines", functionCast<PFN_vkVoidFunction>(&detail::createComputePipelines)},
    {"vkDestroyPipeline", functionCast<PFN_vkVoidFunction>(&detail::destroyPipeline)},
    {"vkGetShaderModuleCreateInfoIdentifierEXT", functionCast<PFN_vkVoidFunction>(&detail::getShaderModuleCreateInfoIdentifier)},
  }));
  // clang-format on
}

} // namespace test::fake::shader

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_SHADER_HXX
