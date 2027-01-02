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
using FeatureAccessor = auto                  (*)(SwvkDeviceFeatures&) noexcept -> VkBool32&;

/// @brief A feature the backend knows about
struct FeatureEntry {
    /// Extension that provides the feature, or @c nullptr for a core feature
    ExtensionMember extension  = nullptr;
    /// Finds the feature flag in a feature set
    FeatureAccessor feature    = nullptr;
    /// Whether a device without the feature is unusable
    bool              required = false;
    dakt::string_view name;
};

// Features are ordered by extension, which the device log relies on
// clang-format off
constexpr auto kFeatures = dakt::to_array<FeatureEntry>({
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.depthBiasClamp; },
   .required = true, .name = "depthBiasClamp",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.depthBounds; },
   .required = false, .name = "depthBounds",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.depthClamp; },
   .required = true, .name = "depthClamp",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.drawIndirectFirstInstance; },
   .required = false, .name = "drawIndirectFirstInstance",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.dualSrcBlend; },
   .required = true, .name = "dualSrcBlend",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.fillModeNonSolid; },
   .required = true, .name = "fillModeNonSolid",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.fragmentStoresAndAtomics; },
   .required = true, .name = "fragmentStoresAndAtomics",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.fullDrawIndexUint32; },
   .required = true, .name = "fullDrawIndexUint32",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.geometryShader; },
   .required = true, .name = "geometryShader",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.imageCubeArray; },
   .required = true, .name = "imageCubeArray",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.independentBlend; },
   .required = true, .name = "independentBlend",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.largePoints; },
   .required = false, .name = "largePoints",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.logicOp; },
   .required = false, .name = "logicOp",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.multiDrawIndirect; },
   .required = true, .name = "multiDrawIndirect",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.multiViewport; },
   .required = true, .name = "multiViewport",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.occlusionQueryPrecise; },
   .required = true, .name = "occlusionQueryPrecise",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.pipelineStatisticsQuery; },
   .required = false, .name = "pipelineStatisticsQuery",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.robustBufferAccess; },
   .required = true, .name = "robustBufferAccess",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.sampleRateShading; },
   .required = true, .name = "sampleRateShading",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.samplerAnisotropy; },
   .required = true, .name = "samplerAnisotropy",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderClipDistance; },
   .required = true, .name = "shaderClipDistance",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderCullDistance; },
   .required = true, .name = "shaderCullDistance",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderFloat64; },
   .required = false, .name = "shaderFloat64",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderImageGatherExtended; },
   .required = true, .name = "shaderImageGatherExtended",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderInt16; },
   .required = true, .name = "shaderInt16",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderInt64; },
   .required = true, .name = "shaderInt64",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderUniformBufferArrayDynamicIndexing; },
   .required = false, .name = "shaderUniformBufferArrayDynamicIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderSampledImageArrayDynamicIndexing; },
   .required = true, .name = "shaderSampledImageArrayDynamicIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderStorageBufferArrayDynamicIndexing; },
   .required = false, .name = "shaderStorageBufferArrayDynamicIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderStorageImageArrayDynamicIndexing; },
   .required = false, .name = "shaderStorageImageArrayDynamicIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.sparseBinding; },
   .required = false, .name = "sparseBinding",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.sparseResidencyBuffer; },
   .required = false, .name = "sparseResidencyBuffer",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.sparseResidencyImage2D; },
   .required = false, .name = "sparseResidencyImage2D",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.sparseResidencyImage3D; },
   .required = false, .name = "sparseResidencyImage3D",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.sparseResidency2Samples; },
   .required = false, .name = "sparseResidency2Samples",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.sparseResidency4Samples; },
   .required = false, .name = "sparseResidency4Samples",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.sparseResidency8Samples; },
   .required = false, .name = "sparseResidency8Samples",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.sparseResidency16Samples; },
   .required = false, .name = "sparseResidency16Samples",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.sparseResidencyAliased; },
   .required = false, .name = "sparseResidencyAliased",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderResourceResidency; },
   .required = false, .name = "shaderResourceResidency",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.shaderResourceMinLod; },
   .required = false, .name = "shaderResourceMinLod",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.tessellationShader; },
   .required = false, .name = "tessellationShader",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.textureCompressionBC; },
   .required = true, .name = "textureCompressionBC",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.variableMultisampleRate; },
   .required = false, .name = "variableMultisampleRate",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.vertexPipelineStoresAndAtomics; },
   .required = false, .name = "vertexPipelineStoresAndAtomics",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.core.features.wideLines; },
   .required = false, .name = "wideLines",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk11.shaderDrawParameters; },
   .required = true, .name = "shaderDrawParameters",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk11.storageBuffer16BitAccess; },
   .required = true, .name = "storageBuffer16BitAccess",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk11.storagePushConstant16; },
   .required = false, .name = "storagePushConstant16",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.bufferDeviceAddress; },
   .required = true, .name = "bufferDeviceAddress",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.descriptorIndexing; },
   .required = true, .name = "descriptorIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.storageBuffer8BitAccess; },
   .required = true, .name = "storageBuffer8BitAccess",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.storagePushConstant8; },
   .required = false, .name = "storagePushConstant8",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderUniformTexelBufferArrayDynamicIndexing; },
   .required = false, .name = "shaderUniformTexelBufferArrayDynamicIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderStorageTexelBufferArrayDynamicIndexing; },
   .required = false, .name = "shaderStorageTexelBufferArrayDynamicIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderUniformBufferArrayNonUniformIndexing; },
   .required = false, .name = "shaderUniformBufferArrayNonUniformIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderSampledImageArrayNonUniformIndexing; },
   .required = false, .name = "shaderSampledImageArrayNonUniformIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderStorageBufferArrayNonUniformIndexing; },
   .required = false, .name = "shaderStorageBufferArrayNonUniformIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderStorageImageArrayNonUniformIndexing; },
   .required = false, .name = "shaderStorageImageArrayNonUniformIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderUniformTexelBufferArrayNonUniformIndexing; },
   .required = false, .name = "shaderUniformTexelBufferArrayNonUniformIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderStorageTexelBufferArrayNonUniformIndexing; },
   .required = false, .name = "shaderStorageTexelBufferArrayNonUniformIndexing",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.descriptorBindingSampledImageUpdateAfterBind; },
   .required = true, .name = "descriptorBindingSampledImageUpdateAfterBind",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.descriptorBindingUpdateUnusedWhilePending; },
   .required = true, .name = "descriptorBindingUpdateUnusedWhilePending",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.descriptorBindingPartiallyBound; },
   .required = true, .name = "descriptorBindingPartiallyBound",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.drawIndirectCount; },
   .required = false, .name = "drawIndirectCount",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.hostQueryReset; },
   .required = true, .name = "hostQueryReset",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.runtimeDescriptorArray; },
   .required = true, .name = "runtimeDescriptorArray",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.samplerFilterMinmax; },
   .required = false, .name = "samplerFilterMinmax",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.samplerMirrorClampToEdge; },
   .required = true, .name = "samplerMirrorClampToEdge",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.scalarBlockLayout; },
   .required = true, .name = "scalarBlockLayout",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderFloat16; },
   .required = false, .name = "shaderFloat16",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderInt8; },
   .required = true, .name = "shaderInt8",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderOutputViewportIndex; },
   .required = false, .name = "shaderOutputViewportIndex",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.shaderOutputLayer; },
   .required = false, .name = "shaderOutputLayer",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.timelineSemaphore; },
   .required = true, .name = "timelineSemaphore",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.uniformBufferStandardLayout; },
   .required = true, .name = "uniformBufferStandardLayout",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk12.vulkanMemoryModel; },
   .required = true, .name = "vulkanMemoryModel",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk13.inlineUniformBlock; },
   .required = true, .name = "inlineUniformBlock",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk13.computeFullSubgroups; },
   .required = true, .name = "computeFullSubgroups",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk13.dynamicRendering; },
   .required = true, .name = "dynamicRendering",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk13.maintenance4; },
   .required = true, .name = "maintenance4",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk13.robustImageAccess; },
   .required = false, .name = "robustImageAccess",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk13.pipelineCreationCacheControl; },
   .required = false, .name = "pipelineCreationCacheControl",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk13.shaderDemoteToHelperInvocation; },
   .required = true, .name = "shaderDemoteToHelperInvocation",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk13.shaderZeroInitializeWorkgroupMemory; },
   .required = true, .name = "shaderZeroInitializeWorkgroupMemory",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk13.subgroupSizeControl; },
   .required = true, .name = "subgroupSizeControl",
  },
  {
   .extension = nullptr,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.vk13.synchronization2; },
   .required = true, .name = "synchronization2",
  },
  // Allows sampling currently bound render targets for client APIs
  {
   .extension = &SwvkDeviceExtensionInfo::extAttachmentFeedbackLoopLayout,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extAttachmentFeedbackLoopLayout.attachmentFeedbackLoopLayout; },
   .required = false, .name = "attachmentFeedbackLoopLayout",
  },
  // Fix some border color jank due to hardware differences
  {
   .extension = &SwvkDeviceExtensionInfo::extBorderColorSwizzle,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extBorderColorSwizzle.borderColorSwizzle; },
   .required = false, .name = "borderColorSwizzle",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extBorderColorSwizzle,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extBorderColorSwizzle.borderColorSwizzleFromImage; },
   .required = false, .name = "borderColorSwizzleFromImage",
  },
  // Enables client API features
  {
   .extension = &SwvkDeviceExtensionInfo::extConservativeRasterization,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extConservativeRasterization; },
   .required = false, .name = "extConservativeRasterization",
  },
  // Legacy feature exposed in client APIs
  {
   .extension = &SwvkDeviceExtensionInfo::extCustomBorderColor,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extCustomBorderColor.customBorderColors; },
   .required = false, .name = "customBorderColors",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extCustomBorderColor,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extCustomBorderColor.customBorderColorWithoutFormat; },
   .required = false, .name = "customBorderColorWithoutFormat",
  },
  // Depth clip matches D3D semantics where depth clamp does not
  {
   .extension = &SwvkDeviceExtensionInfo::extDepthClipEnable,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extDepthClipEnable.depthClipEnable; },
   .required = true, .name = "depthClipEnable",
  },
  // Controls depth bias behaviour with emulated depth formats
  {
   .extension = &SwvkDeviceExtensionInfo::extDepthBiasControl,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extDepthBiasControl.depthBiasControl; },
   .required = false, .name = "depthBiasControl",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extDepthBiasControl,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extDepthBiasControl.leastRepresentableValueForceUnormRepresentation; },
   .required = false, .name = "leastRepresentableValueForceUnormRepresentation",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extDepthBiasControl,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extDepthBiasControl.floatRepresentation; },
   .required = false, .name = "floatRepresentation",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extDepthBiasControl,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extDepthBiasControl.depthBiasExact; },
   .required = false, .name = "depthBiasExact",
  },
  // Deprecated, used when descriptor heap is unavailable
  {
   .extension = &SwvkDeviceExtensionInfo::extDescriptorBuffer,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extDescriptorBuffer.descriptorBuffer; },
   .required = false, .name = "descriptorBuffer",
  },
  // Descriptor heaps for a more efficient binding model
  {
   .extension = &SwvkDeviceExtensionInfo::extDescriptorHeap,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extDescriptorHeap.descriptorHeap; },
   .required = false, .name = "descriptorHeap",
  },
  // Unused attachments to silence VVL around pipelines with rasterizer discard
  {
   .extension = &SwvkDeviceExtensionInfo::extDynamicRenderingUnusedAttachments,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extDynamicRenderingUnusedAttachments.dynamicRenderingUnusedAttachments; },
   .required = false, .name = "dynamicRenderingUnusedAttachments",
  },
  // Dynamic state to further improve the graphics_pipeline_library experience
  {
   .extension = &SwvkDeviceExtensionInfo::extExtendedDynamicState3,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extExtendedDynamicState3.extendedDynamicState3AlphaToCoverageEnable; },
   .required = false, .name = "extendedDynamicState3AlphaToCoverageEnable",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extExtendedDynamicState3,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extExtendedDynamicState3.extendedDynamicState3DepthClipEnable; },
   .required = false, .name = "extendedDynamicState3DepthClipEnable",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extExtendedDynamicState3,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extExtendedDynamicState3.extendedDynamicState3RasterizationSamples; },
   .required = false, .name = "extendedDynamicState3RasterizationSamples",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extExtendedDynamicState3,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extExtendedDynamicState3.extendedDynamicState3SampleMask; },
   .required = false, .name = "extendedDynamicState3SampleMask",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extExtendedDynamicState3,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extExtendedDynamicState3.extendedDynamicState3LineRasterizationMode; },
   .required = false, .name = "extendedDynamicState3LineRasterizationMode",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extExtendedDynamicState3,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extExtendedDynamicState3.extendedDynamicState3SampleLocationsEnable; },
   .required = false, .name = "extendedDynamicState3SampleLocationsEnable",
  },
  // Enables client API features
  {
   .extension = &SwvkDeviceExtensionInfo::extFragmentShaderInterlock,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extFragmentShaderInterlock.fragmentShaderSampleInterlock; },
   .required = false, .name = "fragmentShaderSampleInterlock",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extFragmentShaderInterlock,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extFragmentShaderInterlock.fragmentShaderPixelInterlock; },
   .required = false, .name = "fragmentShaderPixelInterlock",
  },
  // Windows-only extension to work around driver-side FSE issues
  {
   .extension = &SwvkDeviceExtensionInfo::extFullScreenExclusive,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extFullScreenExclusive; },
   .required = false, .name = "extFullScreenExclusive",
  },
  // Graphics pipeline libraries for stutter-free gameplay
  {
   .extension = &SwvkDeviceExtensionInfo::extGraphicsPipelineLibrary,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extGraphicsPipelineLibrary.graphicsPipelineLibrary; },
   .required = false, .name = "graphicsPipelineLibrary",
  },
  // HDR metadata
  {
   .extension = &SwvkDeviceExtensionInfo::extHdrMetadata,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extHdrMetadata; },
   .required = false, .name = "extHdrMetadata",
  },
  // Line rasterization features for client APIs
  {
   .extension = &SwvkDeviceExtensionInfo::extLineRasterization,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extLineRasterization.rectangularLines; },
   .required = false, .name = "rectangularLines",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extLineRasterization,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extLineRasterization.smoothLines; },
   .required = false, .name = "smoothLines",
  },
  // Memory budget and priority for improved memory management
  {
   .extension = &SwvkDeviceExtensionInfo::extMemoryBudget,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extMemoryBudget; },
   .required = false, .name = "extMemoryBudget",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extMemoryPriority,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extMemoryPriority.memoryPriority; },
   .required = false, .name = "memoryPriority",
  },
  // Optionally used to batch consecutive draws
  {
   .extension = &SwvkDeviceExtensionInfo::extMultiDraw,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extMultiDraw.multiDraw; },
   .required = false, .name = "multiDraw",
  },
  // Legacy cubemap for older client APIs
  {
   .extension = &SwvkDeviceExtensionInfo::extNonSeamlessCubeMap,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extNonSeamlessCubeMap.nonSeamlessCubeMap; },
   .required = false, .name = "nonSeamlessCubeMap",
  },
  // Enables more dynamic driver-side memory management
  {
   .extension = &SwvkDeviceExtensionInfo::extPageableDeviceLocalMemory,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extPageableDeviceLocalMemory.pageableDeviceLocalMemory; },
   .required = false, .name = "pageableDeviceLocalMemory",
  },
  // Present timing features, try to enable everything
  {
   .extension = &SwvkDeviceExtensionInfo::extPresentTiming,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extPresentTiming.presentTiming; },
   .required = false, .name = "presentTiming",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extPresentTiming,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extPresentTiming.presentAtAbsoluteTime; },
   .required = false, .name = "presentAtAbsoluteTime",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extPresentTiming,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extPresentTiming.presentAtRelativeTime; },
   .required = false, .name = "presentAtRelativeTime",
  },
  // Robustness, all features effectively required for correctness
  {
   .extension = &SwvkDeviceExtensionInfo::extRobustness2,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extRobustness2.robustBufferAccess2; },
   .required = true, .name = "robustBufferAccess2",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extRobustness2,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extRobustness2.robustImageAccess2; },
   .required = false, .name = "robustImageAccess2",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extRobustness2,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extRobustness2.nullDescriptor; },
   .required = true, .name = "nullDescriptor",
  },
  // Sample locations, used to "disable" MSAA rendering
  {
   .extension = &SwvkDeviceExtensionInfo::extSampleLocations,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extSampleLocations; },
   .required = false, .name = "extSampleLocations",
  },
  // Shader module identifier, used for pipeline lifetime management in 32-bit
  {
   .extension = &SwvkDeviceExtensionInfo::extShaderModuleIdentifier,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extShaderModuleIdentifier.shaderModuleIdentifier; },
   .required = false, .name = "shaderModuleIdentifier",
  },
  // Stencil export, used both internally and in client APIs
  {
   .extension = &SwvkDeviceExtensionInfo::extShaderStencilExport,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extShaderStencilExport; },
   .required = false, .name = "extShaderStencilExport",
  },
  // Swapchain maintenance, used to implement proper synchronization
  // and dynamic present modes to avoid swapchain recreation
  {
   .extension = &SwvkDeviceExtensionInfo::extSwapchainMaintenance1,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extSwapchainMaintenance1.swapchainMaintenance1; },
   .required = false, .name = "swapchainMaintenance1",
  },
  // Transform feedback, required for some client APIs
  {
   .extension = &SwvkDeviceExtensionInfo::extTransformFeedback,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extTransformFeedback.transformFeedback; },
   .required = false, .name = "transformFeedback",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extTransformFeedback,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extTransformFeedback.geometryStreams; },
   .required = false, .name = "geometryStreams",
  },
  // Vertex attribute divisor, used by client APIs
  {
   .extension = &SwvkDeviceExtensionInfo::extVertexAttributeDivisor,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extVertexAttributeDivisor.vertexAttributeInstanceRateDivisor; },
   .required = false, .name = "vertexAttributeInstanceRateDivisor",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::extVertexAttributeDivisor,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.extVertexAttributeDivisor.vertexAttributeInstanceRateZeroDivisor; },
   .required = false, .name = "vertexAttributeInstanceRateZeroDivisor",
  },
  // Required for present_timing
  {
   .extension = &SwvkDeviceExtensionInfo::khrCalibratedTimestamps,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrCalibratedTimestamps; },
   .required = false, .name = "khrCalibratedTimestamps",
  },
  // Hang debugging
  {
   .extension = &SwvkDeviceExtensionInfo::khrDeviceFault,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrDeviceFault.deviceFault; },
   .required = false, .name = "deviceFault",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrDeviceFault,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrDeviceFault.deviceFaultVendorBinary; },
   .required = false, .name = "deviceFaultVendorBinary",
  },
  // Tiler stuff
  {
   .extension = &SwvkDeviceExtensionInfo::khrDynamicRenderingLocalRead,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrDynamicRenderingLocalRead.dynamicRenderingLocalRead; },
   .required = false, .name = "dynamicRenderingLocalRead",
  },
  // External memory features for wine
  {
   .extension = &SwvkDeviceExtensionInfo::khrExternalMemoryWin32,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrExternalMemoryWin32; },
   .required = false, .name = "khrExternalMemoryWin32",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrExternalSemaphoreWin32,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrExternalSemaphoreWin32; },
   .required = false, .name = "khrExternalSemaphoreWin32",
  },
  // Dirty rects for presentation
  {
   .extension = &SwvkDeviceExtensionInfo::khrIncrementalPresent,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrIncrementalPresent; },
   .required = false, .name = "khrIncrementalPresent",
  },
  // LOAD_OP_NONE for certain tiler optimizations. Core feature
  // in Vulkan 1.4, so probably supported by everything we need.
  {
   .extension = &SwvkDeviceExtensionInfo::khrLoadStoreOpNone,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrLoadStoreOpNone; },
   .required = true, .name = "khrLoadStoreOpNone",
  },
  // Maintenance features, relied on in various parts of the code
  {
   .extension = &SwvkDeviceExtensionInfo::khrMaintenance5,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrMaintenance5.maintenance5; },
   .required = true, .name = "maintenance5",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrMaintenance6,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrMaintenance6.maintenance6; },
   .required = true, .name = "maintenance6",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrMaintenance7,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrMaintenance7.maintenance7; },
   .required = false, .name = "maintenance7",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrMaintenance8,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrMaintenance8.maintenance8; },
   .required = false, .name = "maintenance8",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrMaintenance9,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrMaintenance9.maintenance9; },
   .required = false, .name = "maintenance9",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrMaintenance10,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrMaintenance10.maintenance10; },
   .required = false, .name = "maintenance10",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrMaintenance11,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrMaintenance11.maintenance11; },
   .required = false, .name = "maintenance11",
  },
  // Dependency for graphics pipeline library
  {
   .extension = &SwvkDeviceExtensionInfo::khrPipelineLibrary,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrPipelineLibrary; },
   .required = false, .name = "khrPipelineLibrary",
  },
  // Present wait, used for frame pacing and statistics
  {
   .extension = &SwvkDeviceExtensionInfo::khrPresentId,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrPresentId.presentId; },
   .required = false, .name = "presentId",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrPresentId2,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrPresentId2.presentId2; },
   .required = false, .name = "presentId2",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrPresentWait,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrPresentWait.presentWait; },
   .required = false, .name = "presentWait",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrPresentWait2,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrPresentWait2.presentWait2; },
   .required = false, .name = "presentWait2",
  },
  // Used for shader compilation in addition to regular float_controls features
  {
   .extension = &SwvkDeviceExtensionInfo::khrShaderFloatControls2,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrShaderFloatControls2.shaderFloatControls2; },
   .required = false, .name = "shaderFloatControls2",
  },
  // Subgroup uniform control flow for some built-in shaders
  {
   .extension = &SwvkDeviceExtensionInfo::khrShaderSubgroupUniformControlFlow,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrShaderSubgroupUniformControlFlow.shaderSubgroupUniformControlFlow; },
   .required = false, .name = "shaderSubgroupUniformControlFlow",
  },
  // Untyped pointers, dependency for descriptor heaps
  {
   .extension = &SwvkDeviceExtensionInfo::khrShaderUntypedPointers,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrShaderUntypedPointers.shaderUntypedPointers; },
   .required = false, .name = "shaderUntypedPointers",
  },
  // Swapchain, needed for presentation
  {
   .extension = &SwvkDeviceExtensionInfo::khrSwapchain,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrSwapchain; },
   .required = true, .name = "khrSwapchain",
  },
  // Swapchain maintenance, used to implement proper synchronization
  // and dynamic present modes to avoid swapchain recreation
  {
   .extension = &SwvkDeviceExtensionInfo::khrSwapchainMaintenance1,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrSwapchainMaintenance1.swapchainMaintenance1; },
   .required = false, .name = "swapchainMaintenance1",
  },
  // Mutable format used to change srgb-ness of swapchain views
  {
   .extension = &SwvkDeviceExtensionInfo::khrSwapchainMutableFormat,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrSwapchainMutableFormat; },
   .required = false, .name = "khrSwapchainMutableFormat",
  },
  // Use GENERAL layout for everything
  {
   .extension = &SwvkDeviceExtensionInfo::khrUnifiedImageLayouts,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrUnifiedImageLayouts.unifiedImageLayouts; },
   .required = false, .name = "unifiedImageLayouts",
  },
  // Keyed mutex support in wine
  {
   .extension = &SwvkDeviceExtensionInfo::khrWin32KeyedMutex,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrWin32KeyedMutex; },
   .required = false, .name = "khrWin32KeyedMutex",
  },
  // Hang debugging on AMD
  {
   .extension = &SwvkDeviceExtensionInfo::amdBufferMarker,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.amdBufferMarker; },
   .required = false, .name = "amdBufferMarker",
  },
  // Not-so-great target-independent raster on AMD
  {
   .extension = &SwvkDeviceExtensionInfo::amdMixedAttachmentSamples,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.amdMixedAttachmentSamples; },
   .required = false, .name = "amdMixedAttachmentSamples",
  },
  // Hang debugging on Nvidia
  {
   .extension = &SwvkDeviceExtensionInfo::nvDeviceDiagnosticCheckpoints,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.nvDeviceDiagnosticCheckpoints; },
   .required = false, .name = "nvDeviceDiagnosticCheckpoints",
  },
  // Target-independent raster on Nvidia
  {
   .extension = &SwvkDeviceExtensionInfo::nvFramebufferMixedSamples,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.nvFramebufferMixedSamples; },
   .required = false, .name = "nvFramebufferMixedSamples",
  },
  // Reflex support
  {
   .extension = &SwvkDeviceExtensionInfo::nvLowLatency2,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.nvLowLatency2; },
   .required = false, .name = "nvLowLatency2",
  },
  // Raw access chains, improves performance on NV
  {
   .extension = &SwvkDeviceExtensionInfo::nvRawAccessChains,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.nvRawAccessChains.shaderRawAccessChains; },
   .required = false, .name = "shaderRawAccessChains",
  },
  // CUDA interop extensions
  {
   .extension = &SwvkDeviceExtensionInfo::nvxBinaryImport,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.nvxBinaryImport; },
   .required = false, .name = "nvxBinaryImport",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::nvxImageViewHandle,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.nvxImageViewHandle; },
   .required = false, .name = "nvxImageViewHandle",
  },
  // Only for NVIDIA's NGX, together with the two above
  {
   .extension = &SwvkDeviceExtensionInfo::khrBufferDeviceAddress,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrBufferDeviceAddress; },
   .required = false, .name = "khrBufferDeviceAddress",
  },
  {
   .extension = &SwvkDeviceExtensionInfo::khrPushDescriptor,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.khrPushDescriptor; },
   .required = false, .name = "khrPushDescriptor",
  },
  // Intel device info, used to detect the GPU architecture generation
  {
   .extension = &SwvkDeviceExtensionInfo::intelDeviceInfo,
   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.intelDeviceInfo; },
   .required = false, .name = "intelDeviceInfo",
  },
});
// clang-format on

/// First Nvidia driver on which descriptor heaps do not regress performance
constexpr Version kNvidiaDescriptorHeapVersion(595U, 84U, 0U);
/// First Nvidia driver with a working present_id2
constexpr Version kNvidiaPresentId2Version(595U, 0U, 0U);
/// Intel GPUs with smaller subgroups than this are affected by Mesa issue 15795
constexpr uint32t kIntelUnaffectedSubgroupSize   = 16U;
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
  chainStruct(nullptr, features.core, features.vk11);
  chainStruct(nullptr, features.core, features.vk12);
  chainStruct(nullptr, features.core, features.vk13);
  chainStruct(&extensions.extAttachmentFeedbackLoopLayout, features.core, features.extAttachmentFeedbackLoopLayout);
  chainStruct(&extensions.extBorderColorSwizzle, features.core, features.extBorderColorSwizzle);
  markExtension(extensions.extConservativeRasterization, features.extConservativeRasterization);
  chainStruct(&extensions.extCustomBorderColor, features.core, features.extCustomBorderColor);
  chainStruct(&extensions.extDepthClipEnable, features.core, features.extDepthClipEnable);
  chainStruct(&extensions.extDepthBiasControl, features.core, features.extDepthBiasControl);
  chainStruct(&extensions.extDescriptorBuffer, features.core, features.extDescriptorBuffer);
  chainStruct(&extensions.extDescriptorHeap, features.core, features.extDescriptorHeap);
  chainStruct(&extensions.extDynamicRenderingUnusedAttachments, features.core, features.extDynamicRenderingUnusedAttachments);
  chainStruct(&extensions.extExtendedDynamicState3, features.core, features.extExtendedDynamicState3);
  chainStruct(&extensions.extFragmentShaderInterlock, features.core, features.extFragmentShaderInterlock);
  markExtension(extensions.extFullScreenExclusive, features.extFullScreenExclusive);
  chainStruct(&extensions.extGraphicsPipelineLibrary, features.core, features.extGraphicsPipelineLibrary);
  markExtension(extensions.extHdrMetadata, features.extHdrMetadata);
  chainStruct(&extensions.extLineRasterization, features.core, features.extLineRasterization);
  markExtension(extensions.extMemoryBudget, features.extMemoryBudget);
  chainStruct(&extensions.extMemoryPriority, features.core, features.extMemoryPriority);
  chainStruct(&extensions.extMultiDraw, features.core, features.extMultiDraw);
  chainStruct(&extensions.extNonSeamlessCubeMap, features.core, features.extNonSeamlessCubeMap);
  chainStruct(&extensions.extPageableDeviceLocalMemory, features.core, features.extPageableDeviceLocalMemory);
  chainStruct(&extensions.extPresentTiming, features.core, features.extPresentTiming);
  chainStruct(&extensions.extRobustness2, features.core, features.extRobustness2);
  markExtension(extensions.extSampleLocations, features.extSampleLocations);
  chainStruct(&extensions.extShaderModuleIdentifier, features.core, features.extShaderModuleIdentifier);
  markExtension(extensions.extShaderStencilExport, features.extShaderStencilExport);
  chainStruct(&extensions.extSwapchainMaintenance1, features.core, features.extSwapchainMaintenance1);
  chainStruct(&extensions.extTransformFeedback, features.core, features.extTransformFeedback);
  chainStruct(&extensions.extVertexAttributeDivisor, features.core, features.extVertexAttributeDivisor);
  markExtension(extensions.khrBufferDeviceAddress, features.khrBufferDeviceAddress);
  markExtension(extensions.khrCalibratedTimestamps, features.khrCalibratedTimestamps);
  chainStruct(&extensions.khrDeviceFault, features.core, features.khrDeviceFault);
  chainStruct(&extensions.khrDynamicRenderingLocalRead, features.core, features.khrDynamicRenderingLocalRead);
  markExtension(extensions.khrExternalMemoryWin32, features.khrExternalMemoryWin32);
  markExtension(extensions.khrExternalSemaphoreWin32, features.khrExternalSemaphoreWin32);
  markExtension(extensions.khrIncrementalPresent, features.khrIncrementalPresent);
  markExtension(extensions.khrLoadStoreOpNone, features.khrLoadStoreOpNone);
  chainStruct(&extensions.khrMaintenance5, features.core, features.khrMaintenance5);
  chainStruct(&extensions.khrMaintenance6, features.core, features.khrMaintenance6);
  chainStruct(&extensions.khrMaintenance7, features.core, features.khrMaintenance7);
  chainStruct(&extensions.khrMaintenance8, features.core, features.khrMaintenance8);
  chainStruct(&extensions.khrMaintenance9, features.core, features.khrMaintenance9);
  chainStruct(&extensions.khrMaintenance10, features.core, features.khrMaintenance10);
  chainStruct(&extensions.khrMaintenance11, features.core, features.khrMaintenance11);
  markExtension(extensions.khrPipelineLibrary, features.khrPipelineLibrary);
  chainStruct(&extensions.khrPresentId, features.core, features.khrPresentId);
  chainStruct(&extensions.khrPresentId2, features.core, features.khrPresentId2);
  chainStruct(&extensions.khrPresentWait, features.core, features.khrPresentWait);
  chainStruct(&extensions.khrPresentWait2, features.core, features.khrPresentWait2);
  markExtension(extensions.khrPushDescriptor, features.khrPushDescriptor);
  chainStruct(&extensions.khrShaderFloatControls2, features.core, features.khrShaderFloatControls2);
  chainStruct(&extensions.khrShaderSubgroupUniformControlFlow, features.core, features.khrShaderSubgroupUniformControlFlow);
  chainStruct(&extensions.khrShaderUntypedPointers, features.core, features.khrShaderUntypedPointers);
  markExtension(extensions.khrSwapchain, features.khrSwapchain);
  chainStruct(&extensions.khrSwapchainMaintenance1, features.core, features.khrSwapchainMaintenance1);
  markExtension(extensions.khrSwapchainMutableFormat, features.khrSwapchainMutableFormat);
  chainStruct(&extensions.khrUnifiedImageLayouts, features.core, features.khrUnifiedImageLayouts);
  markExtension(extensions.khrWin32KeyedMutex, features.khrWin32KeyedMutex);
  markExtension(extensions.amdBufferMarker, features.amdBufferMarker);
  markExtension(extensions.amdMixedAttachmentSamples, features.amdMixedAttachmentSamples);
  markExtension(extensions.nvDeviceDiagnosticCheckpoints, features.nvDeviceDiagnosticCheckpoints);
  markExtension(extensions.nvFramebufferMixedSamples, features.nvFramebufferMixedSamples);
  markExtension(extensions.nvLowLatency2, features.nvLowLatency2);
  chainStruct(&extensions.nvRawAccessChains, features.core, features.nvRawAccessChains);
  markExtension(extensions.nvxBinaryImport, features.nvxBinaryImport);
  markExtension(extensions.nvxImageViewHandle, features.nvxImageViewHandle);
  markExtension(extensions.intelDeviceInfo, features.intelDeviceInfo);
}

void chainProperties(const SwvkDeviceExtensionInfo& extensions, SwvkDeviceInfo& properties) noexcept {
  chainStruct(nullptr, properties.core, properties.vk11);
  chainStruct(nullptr, properties.core, properties.vk12);
  chainStruct(nullptr, properties.core, properties.vk13);
  chainStruct(&extensions.extConservativeRasterization, properties.core, properties.extConservativeRasterization);
  chainStruct(&extensions.extCustomBorderColor, properties.core, properties.extCustomBorderColor);
  chainStruct(&extensions.extDescriptorBuffer, properties.core, properties.extDescriptorBuffer);
  chainStruct(&extensions.extDescriptorHeap, properties.core, properties.extDescriptorHeap);
  chainStruct(&extensions.extExtendedDynamicState3, properties.core, properties.extExtendedDynamicState3);
  chainStruct(&extensions.extGraphicsPipelineLibrary, properties.core, properties.extGraphicsPipelineLibrary);
  chainStruct(&extensions.extLineRasterization, properties.core, properties.extLineRasterization);
  chainStruct(&extensions.extMultiDraw, properties.core, properties.extMultiDraw);
  chainStruct(&extensions.extRobustness2, properties.core, properties.extRobustness2);
  chainStruct(&extensions.extSampleLocations, properties.core, properties.extSampleLocations);
  chainStruct(&extensions.extTransformFeedback, properties.core, properties.extTransformFeedback);
  chainStruct(&extensions.extVertexAttributeDivisor, properties.core, properties.extVertexAttributeDivisor);
  chainStruct(&extensions.khrDeviceFault, properties.core, properties.khrDeviceFault);
  chainStruct(&extensions.khrMaintenance5, properties.core, properties.khrMaintenance5);
  chainStruct(&extensions.khrMaintenance6, properties.core, properties.khrMaintenance6);
  chainStruct(&extensions.khrMaintenance7, properties.core, properties.khrMaintenance7);
  chainStruct(&extensions.khrMaintenance9, properties.core, properties.khrMaintenance9);
  chainStruct(&extensions.khrMaintenance10, properties.core, properties.khrMaintenance10);
  chainStruct(&extensions.intelDeviceInfo, properties.core, properties.intelDeviceInfo);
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
  using FlagName                   = dakt::pair<VkMemoryPropertyFlagBits, dakt::string_view>;

  static constexpr auto kFlagNames = dakt::to_array<FlagName>({
   {       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,     "DEVICE_LOCAL"},
   {       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,     "HOST_VISIBLE"},
   {      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,    "HOST_COHERENT"},
   {        VK_MEMORY_PROPERTY_HOST_CACHED_BIT,      "HOST_CACHED"},
   {   VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, "LAZILY_ALLOCATED"},
   {          VK_MEMORY_PROPERTY_PROTECTED_BIT,        "PROTECTED"},
   {VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD,  "DEVICE_COHERENT"},
   {VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD,  "DEVICE_UNCACHED"},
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
  const auto&  memory = m_memory.core.memoryProperties;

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
  const auto Heaps    = dakt::span(memory.memoryHeaps).first(memory.memoryHeapCount);
  const auto Types    = dakt::span(memory.memoryTypes).first(memory.memoryTypeCount);
  const auto Budgets  = dakt::span(m_memory.budget.heapBudget);

  text               += "Memory:\n";

  for (uint32t h = 0U; h < Heaps.size(); h++) {
    dakt::format_to(out,
                    "  Heap {}: {}{}\n",
                    h,
                    formatSize(Heaps[h].size),
                    (Heaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U ? " (DEVICE_LOCAL)"
                                                                             : "");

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

  text                      += "Enabled features:";

  // Known features are ordered by extension
  ExtensionMember extension  = nullptr;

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
  const auto& vki            = instance.vki();

  uint32t     extensionCount = 0U;
  vki->vkEnumerateDeviceExtensionProperties(adapter, nullptr, &extensionCount, nullptr);

  dakt::vector<VkExtensionProperties> extensions(extensionCount);
  vki->vkEnumerateDeviceExtensionProperties(adapter, nullptr, &extensionCount, extensions.data());
  extensions.resize(dakt::min<usize>(extensions.size(), extensionCount));

  // Order extensions by name to accelerate lookup
  dakt::ranges::sort(extensions, vk::SortExtension());

  // If multiple extensions provide the same functionality, remove any deprecated aliases so
  // that we always use the latest iteration.
  if (findExtension(extensions, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME)
      != extensions.end()) {
    const auto Alias = findExtension(extensions, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);

    if (Alias != extensions.end()) {
      extensions.erase(Alias);
    }
  }

  // HACK: Use mesh shader extension support to determine whether we're running on older
  // (pre-Turing) Nvidia GPUs.
  m_has_mesh_shader =
    findExtension(extensions, VK_EXT_MESH_SHADER_EXTENSION_NAME) != extensions.end();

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
  const auto& vki        = instance.vki();

  uint32t     queueCount = 0U;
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
    bool enableDescriptorHeap = Driver
                                == VK_DRIVER_ID_MESA_RADV
                                || Driver
                                == VK_DRIVER_ID_MESA_NVK
                                || Driver
                                == VK_DRIVER_ID_MESA_LLVMPIPE
                                || Driver
                                == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA;

    // Heap regresses performance on the initial NV driver releases. There's also a seemingly
    // Blackwell-specific issue that triggers with heap and Steam's shader pre-caching.
    // TODO Re-enable on Blackwell once fixed drivers are available.
    if (Driver == VK_DRIVER_ID_NVIDIA_PROPRIETARY) {
      enableDescriptorHeap = m_properties.driverVersion
                             >= kNvidiaDescriptorHeapVersion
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
    bool enableDescriptorBuffer = Driver
                                  == VK_DRIVER_ID_MESA_RADV
                                  || Driver
                                  == VK_DRIVER_ID_MESA_NVK
                                  || Driver
                                  == VK_DRIVER_ID_MESA_LLVMPIPE;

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
  if (m_properties.vk12.driverID
      == VK_DRIVER_ID_NVIDIA_PROPRIETARY
      && m_properties.driverVersion
      < kNvidiaPresentId2Version) {
    features.khrPresentId2.presentId2 = VK_FALSE;
  }

  // Disable present timing if the corresponding option is turned off.
  if (!instance.options().enablePresentTiming) {
    features.extPresentTiming.presentTiming = VK_FALSE;
  }

  // Ensure we only enable one of present_id or present_id_2. Prefer the older versions of these
  // extensions if we don't have present timing support since the newer ones are causing issues
  // in some environments.
  if (features.khrPresentId2.presentId2
      != VK_FALSE
      && features.extPresentTiming.presentTiming
      != VK_FALSE) {
    features.khrPresentId.presentId = VK_FALSE;
  } else if (features.khrPresentId.presentId != VK_FALSE) {
    features.khrPresentId2.presentId2 = VK_FALSE;
  }

  // Sanitize features with other feature dependencies
  if (features.khrCalibratedTimestamps
      == VK_FALSE
      || features.khrPresentId2.presentId2
      == VK_FALSE) {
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

  if (features.khrPresentId.presentId
      == VK_FALSE
      && features.khrPresentId2.presentId2
      == VK_FALSE) {
    features.nvLowLatency2 = VK_FALSE;
  }
}

void SwvkDeviceCapabilities::disableUnusedSparseFeatures() noexcept {
  VkPhysicalDeviceFeatures& core = m_features_supported.core.features;

  // If we're running off a device without a sparse binding queue, disable all the sparse
  // binding features as well
  const uint32t SparseQueue =
    findQueueFamily(VK_QUEUE_SPARSE_BINDING_BIT, VK_QUEUE_SPARSE_BINDING_BIT);

  if (SparseQueue
      == VK_QUEUE_FAMILY_IGNORED
      || core.sparseBinding
      == VK_FALSE
      || core.sparseResidencyBuffer
      == VK_FALSE
      || core.sparseResidencyImage2D
      == VK_FALSE
      || core.sparseResidencyAliased
      == VK_FALSE) {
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

void SwvkDeviceCapabilities::disableUnusedNvxFeatures(const SwvkInstance& instance,
                                                      bool                safeMode) {
  SwvkDeviceFeatures& features = m_features_supported;

  // All of them or none
  const bool          bNgx     = instance.ngxLibrary()
                                 && !safeMode
                                 && m_properties.vk12.driverID
                                 == VK_DRIVER_ID_NVIDIA_PROPRIETARY
                                 && features.vk12.bufferDeviceAddress
                                 != VK_FALSE
                                 && features.hasNgxExtensions();

  if (!bNgx) {
    features.khrBufferDeviceAddress = VK_FALSE;
    features.khrPushDescriptor      = VK_FALSE;
  }

  // CUDA interop is unnecessary on 32-bit, no games use it. These extensions can also cause
  // device creation errors for unknown reasons.
  const bool bInterop = !env::is32BitHostPlatform()
                        && env::isWineVulkan()
                        && !safeMode
                        && instance.options().enableNvCudaInterop;

  if (!bNgx && !bInterop) {
    features.nvxBinaryImport    = VK_FALSE;
    features.nvxImageViewHandle = VK_FALSE;
  }
}

void SwvkDeviceCapabilities::disableUnusedFeatures(const SwvkInstance& instance, bool safeMode) {
  SwvkDeviceFeatures& features = m_features_supported;

  disableUnusedDescriptorFeatures(instance);

  // Disable unified layouts if disabled via config
  if (!instance.options().enableUnifiedImageLayout) {
    features.khrUnifiedImageLayouts.unifiedImageLayouts = VK_FALSE;
  }

  disableUnusedNvxFeatures(instance, safeMode);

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
  if (features.core.features.wideLines
      == VK_FALSE
      || features.extLineRasterization.rectangularLines
      == VK_FALSE) {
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
    // NVIDIA's NGX records commands that nobody but the driver can check. If the device is lost
    // with it, the address of the fault is the only thing that says why.
    if (!features.hasNgxExtensions()) {
      features.khrDeviceFault.deviceFault = VK_FALSE;
    }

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

  m_queue_mapping.graphics.family         = findQueueFamily(kGraphicsCompute, kGraphicsCompute);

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
    return str::format(
      "Device does not support Vulkan ", kVulkanApiVersionMajor, ".", kVulkanApiVersionMinor);
  }

  if (m_queue_mapping.graphics.family == VK_QUEUE_FAMILY_IGNORED) {
    return dakt::string("Device does not have a graphics queue");
  }

  for (const FeatureEntry& entry : kFeatures) {
    if (entry.required && entry.feature(m_features_enabled) == VK_FALSE) {
      dakt::string message =
        str::format("Device does not support required feature '", entry.name, "'");

      if (entry.extension != nullptr) {
        message += str::format(
          " (extension: ", vk::extensionName(m_extensions_enabled.*entry.extension), ")");
      }

      return message;
    }
  }

  if (m_features_enabled.extDescriptorHeap.descriptorHeap
      == VK_FALSE
      && m_properties.core.properties.limits.maxPushConstantsSize
      < kMaxTotalPushDataSize) {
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
  constexpr uint32t kIntelMajorShift  = 14U;
  constexpr uint32t kIntelMinorMask   = 0x3FFFU;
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
