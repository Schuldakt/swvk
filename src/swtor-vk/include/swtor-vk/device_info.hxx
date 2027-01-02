/// @file device_info.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Properties, features, extensions and queues of a Vulkan device
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_DEVICE_INFO_HXX
#define SWVK_SWTOR_VK_DEVICE_INFO_HXX

#include <core/config>

#include <optional>
#include <span>
#include <string>
#include <vector>

#include <util/version.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkInstance;

// clang-format off

/// @brief Device properties, with the extension structures the backend reads
struct SwvkDeviceInfo {
    Version driverVersion;
    VkPhysicalDeviceProperties2 core =
      vk::makeStruct<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
    VkPhysicalDeviceVulkan11Properties vk11 =
      vk::makeStruct<VkPhysicalDeviceVulkan11Properties>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES);
    VkPhysicalDeviceVulkan12Properties vk12 =
      vk::makeStruct<VkPhysicalDeviceVulkan12Properties>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES);
    VkPhysicalDeviceVulkan13Properties vk13 =
      vk::makeStruct<VkPhysicalDeviceVulkan13Properties>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES);
    VkPhysicalDeviceConservativeRasterizationPropertiesEXT extConservativeRasterization =
      vk::makeStruct<VkPhysicalDeviceConservativeRasterizationPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONSERVATIVE_RASTERIZATION_PROPERTIES_EXT);
    VkPhysicalDeviceCustomBorderColorPropertiesEXT extCustomBorderColor =
      vk::makeStruct<VkPhysicalDeviceCustomBorderColorPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT);
    VkPhysicalDeviceDescriptorBufferPropertiesEXT extDescriptorBuffer =
      vk::makeStruct<VkPhysicalDeviceDescriptorBufferPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT);
    VkPhysicalDeviceDescriptorHeapPropertiesEXT extDescriptorHeap =
      vk::makeStruct<VkPhysicalDeviceDescriptorHeapPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT);
    VkPhysicalDeviceExtendedDynamicState3PropertiesEXT extExtendedDynamicState3 =
      vk::makeStruct<VkPhysicalDeviceExtendedDynamicState3PropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_PROPERTIES_EXT);
    VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT extGraphicsPipelineLibrary =
      vk::makeStruct<VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT);
    VkPhysicalDeviceLineRasterizationPropertiesEXT extLineRasterization =
      vk::makeStruct<VkPhysicalDeviceLineRasterizationPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_PROPERTIES_EXT);
    VkPhysicalDeviceMultiDrawPropertiesEXT extMultiDraw =
      vk::makeStruct<VkPhysicalDeviceMultiDrawPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_PROPERTIES_EXT);
    VkPhysicalDeviceRobustness2PropertiesEXT extRobustness2 =
      vk::makeStruct<VkPhysicalDeviceRobustness2PropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_PROPERTIES_EXT);
    VkPhysicalDeviceSampleLocationsPropertiesEXT extSampleLocations =
      vk::makeStruct<VkPhysicalDeviceSampleLocationsPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT);
    VkPhysicalDeviceTransformFeedbackPropertiesEXT extTransformFeedback =
      vk::makeStruct<VkPhysicalDeviceTransformFeedbackPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT);
    VkPhysicalDeviceVertexAttributeDivisorPropertiesEXT extVertexAttributeDivisor =
      vk::makeStruct<VkPhysicalDeviceVertexAttributeDivisorPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_EXT);
    VkPhysicalDeviceFaultPropertiesKHR khrDeviceFault =
      vk::makeStruct<VkPhysicalDeviceFaultPropertiesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_PROPERTIES_KHR);
    VkPhysicalDeviceMaintenance5PropertiesKHR khrMaintenance5 =
      vk::makeStruct<VkPhysicalDeviceMaintenance5PropertiesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_PROPERTIES_KHR);
    VkPhysicalDeviceMaintenance6PropertiesKHR khrMaintenance6 =
      vk::makeStruct<VkPhysicalDeviceMaintenance6PropertiesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_PROPERTIES_KHR);
    VkPhysicalDeviceMaintenance7PropertiesKHR khrMaintenance7 =
      vk::makeStruct<VkPhysicalDeviceMaintenance7PropertiesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_7_PROPERTIES_KHR);
    VkPhysicalDeviceMaintenance9PropertiesKHR khrMaintenance9 =
      vk::makeStruct<VkPhysicalDeviceMaintenance9PropertiesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_9_PROPERTIES_KHR);
    VkPhysicalDeviceMaintenance10PropertiesKHR khrMaintenance10 =
      vk::makeStruct<VkPhysicalDeviceMaintenance10PropertiesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_PROPERTIES_KHR);
    VkPhysicalDeviceInfoPropertiesINTEL intelDeviceInfo =
      vk::makeStruct<VkPhysicalDeviceInfoPropertiesINTEL>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INFO_PROPERTIES_INTEL);
};

/// @brief Device features
///
/// Extensions that have no feature structure are a plain @c VkBool32 that is set when the
/// extension is supported or enabled.
struct SwvkDeviceFeatures {
    VkPhysicalDeviceFeatures2 core =
      vk::makeStruct<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    VkPhysicalDeviceVulkan11Features vk11 =
      vk::makeStruct<VkPhysicalDeviceVulkan11Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES);
    VkPhysicalDeviceVulkan12Features vk12 =
      vk::makeStruct<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    VkPhysicalDeviceVulkan13Features vk13 =
      vk::makeStruct<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT extAttachmentFeedbackLoopLayout =
      vk::makeStruct<VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT);
    VkPhysicalDeviceBorderColorSwizzleFeaturesEXT extBorderColorSwizzle =
      vk::makeStruct<VkPhysicalDeviceBorderColorSwizzleFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BORDER_COLOR_SWIZZLE_FEATURES_EXT);
    VkPhysicalDeviceCustomBorderColorFeaturesEXT extCustomBorderColor =
      vk::makeStruct<VkPhysicalDeviceCustomBorderColorFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT);
    VkPhysicalDeviceDepthClipEnableFeaturesEXT extDepthClipEnable =
      vk::makeStruct<VkPhysicalDeviceDepthClipEnableFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT);
    VkPhysicalDeviceDepthBiasControlFeaturesEXT extDepthBiasControl =
      vk::makeStruct<VkPhysicalDeviceDepthBiasControlFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_BIAS_CONTROL_FEATURES_EXT);
    VkPhysicalDeviceDescriptorBufferFeaturesEXT extDescriptorBuffer =
      vk::makeStruct<VkPhysicalDeviceDescriptorBufferFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT);
    VkPhysicalDeviceDescriptorHeapFeaturesEXT extDescriptorHeap =
      vk::makeStruct<VkPhysicalDeviceDescriptorHeapFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_FEATURES_EXT);
    VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT extDynamicRenderingUnusedAttachments =
      vk::makeStruct<VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT);
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT extExtendedDynamicState3 =
      vk::makeStruct<VkPhysicalDeviceExtendedDynamicState3FeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT);
    VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT extFragmentShaderInterlock =
      vk::makeStruct<VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT);
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT extGraphicsPipelineLibrary =
      vk::makeStruct<VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT);
    VkPhysicalDeviceLineRasterizationFeaturesEXT extLineRasterization =
      vk::makeStruct<VkPhysicalDeviceLineRasterizationFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT);
    VkPhysicalDeviceMemoryPriorityFeaturesEXT extMemoryPriority =
      vk::makeStruct<VkPhysicalDeviceMemoryPriorityFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT);
    VkPhysicalDeviceMultiDrawFeaturesEXT extMultiDraw =
      vk::makeStruct<VkPhysicalDeviceMultiDrawFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT);
    VkPhysicalDeviceNonSeamlessCubeMapFeaturesEXT extNonSeamlessCubeMap =
      vk::makeStruct<VkPhysicalDeviceNonSeamlessCubeMapFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NON_SEAMLESS_CUBE_MAP_FEATURES_EXT);
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT extPageableDeviceLocalMemory =
      vk::makeStruct<VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT);
    VkPhysicalDevicePresentTimingFeaturesEXT extPresentTiming =
      vk::makeStruct<VkPhysicalDevicePresentTimingFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT);
    VkPhysicalDeviceRobustness2FeaturesEXT extRobustness2 =
      vk::makeStruct<VkPhysicalDeviceRobustness2FeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT);
    VkPhysicalDeviceShaderModuleIdentifierFeaturesEXT extShaderModuleIdentifier =
      vk::makeStruct<VkPhysicalDeviceShaderModuleIdentifierFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_FEATURES_EXT);
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT extSwapchainMaintenance1 =
      vk::makeStruct<VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT);
    VkPhysicalDeviceTransformFeedbackFeaturesEXT extTransformFeedback =
      vk::makeStruct<VkPhysicalDeviceTransformFeedbackFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT);
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT extVertexAttributeDivisor =
      vk::makeStruct<VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES);
    VkPhysicalDeviceFaultFeaturesKHR khrDeviceFault =
      vk::makeStruct<VkPhysicalDeviceFaultFeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_KHR);
    VkPhysicalDeviceDynamicRenderingLocalReadFeatures khrDynamicRenderingLocalRead =
      vk::makeStruct<VkPhysicalDeviceDynamicRenderingLocalReadFeatures>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR);
    VkPhysicalDeviceMaintenance5FeaturesKHR khrMaintenance5 =
      vk::makeStruct<VkPhysicalDeviceMaintenance5FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR);
    VkPhysicalDeviceMaintenance6FeaturesKHR khrMaintenance6 =
      vk::makeStruct<VkPhysicalDeviceMaintenance6FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES_KHR);
    VkPhysicalDeviceMaintenance7FeaturesKHR khrMaintenance7 =
      vk::makeStruct<VkPhysicalDeviceMaintenance7FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_7_FEATURES_KHR);
    VkPhysicalDeviceMaintenance8FeaturesKHR khrMaintenance8 =
      vk::makeStruct<VkPhysicalDeviceMaintenance8FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_8_FEATURES_KHR);
    VkPhysicalDeviceMaintenance9FeaturesKHR khrMaintenance9 =
      vk::makeStruct<VkPhysicalDeviceMaintenance9FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_9_FEATURES_KHR);
    VkPhysicalDeviceMaintenance10FeaturesKHR khrMaintenance10 =
      vk::makeStruct<VkPhysicalDeviceMaintenance10FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_FEATURES_KHR);
    VkPhysicalDeviceMaintenance11FeaturesKHR khrMaintenance11 =
      vk::makeStruct<VkPhysicalDeviceMaintenance11FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_11_FEATURES_KHR);
    VkPhysicalDevicePresentIdFeaturesKHR khrPresentId =
      vk::makeStruct<VkPhysicalDevicePresentIdFeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR);
    VkPhysicalDevicePresentId2FeaturesKHR khrPresentId2 =
      vk::makeStruct<VkPhysicalDevicePresentId2FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR);
    VkPhysicalDevicePresentWaitFeaturesKHR khrPresentWait =
      vk::makeStruct<VkPhysicalDevicePresentWaitFeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR);
    VkPhysicalDevicePresentWait2FeaturesKHR khrPresentWait2 =
      vk::makeStruct<VkPhysicalDevicePresentWait2FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR);
    VkPhysicalDeviceShaderFloatControls2FeaturesKHR khrShaderFloatControls2 =
      vk::makeStruct<VkPhysicalDeviceShaderFloatControls2FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT_CONTROLS_2_FEATURES_KHR);
    VkPhysicalDeviceShaderSubgroupUniformControlFlowFeaturesKHR khrShaderSubgroupUniformControlFlow =
      vk::makeStruct<VkPhysicalDeviceShaderSubgroupUniformControlFlowFeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_UNIFORM_CONTROL_FLOW_FEATURES_KHR);
    VkPhysicalDeviceShaderUntypedPointersFeaturesKHR khrShaderUntypedPointers =
      vk::makeStruct<VkPhysicalDeviceShaderUntypedPointersFeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_UNTYPED_POINTERS_FEATURES_KHR);
    VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR khrSwapchainMaintenance1 =
      vk::makeStruct<VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR);
    VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR khrUnifiedImageLayouts =
      vk::makeStruct<VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR);
    VkPhysicalDeviceRawAccessChainsFeaturesNV nvRawAccessChains =
      vk::makeStruct<VkPhysicalDeviceRawAccessChainsFeaturesNV>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAW_ACCESS_CHAINS_FEATURES_NV);
    VkBool32 extConservativeRasterization = VK_FALSE;
    VkBool32 extFullScreenExclusive = VK_FALSE;
    VkBool32 extHdrMetadata = VK_FALSE;
    VkBool32 extMemoryBudget = VK_FALSE;
    VkBool32 extSampleLocations = VK_FALSE;
    VkBool32 extShaderStencilExport = VK_FALSE;
    /// The extension by name. The feature itself is in @ref vk12.
    VkBool32 khrBufferDeviceAddress = VK_FALSE;
    VkBool32 khrCalibratedTimestamps = VK_FALSE;
    VkBool32 khrExternalMemoryWin32 = VK_FALSE;
    VkBool32 khrExternalSemaphoreWin32 = VK_FALSE;
    VkBool32 khrIncrementalPresent = VK_FALSE;
    VkBool32 khrLoadStoreOpNone = VK_FALSE;
    VkBool32 khrPipelineLibrary = VK_FALSE;
    VkBool32 khrPushDescriptor = VK_FALSE;
    VkBool32 khrSwapchain = VK_FALSE;
    VkBool32 khrSwapchainMutableFormat = VK_FALSE;
    VkBool32 khrWin32KeyedMutex = VK_FALSE;
    VkBool32 amdBufferMarker = VK_FALSE;
    VkBool32 amdMixedAttachmentSamples = VK_FALSE;
    VkBool32 nvDeviceDiagnosticCheckpoints = VK_FALSE;
    VkBool32 nvFramebufferMixedSamples = VK_FALSE;
    VkBool32 nvLowLatency2 = VK_FALSE;
    VkBool32 nvxBinaryImport = VK_FALSE;
    VkBool32 nvxImageViewHandle = VK_FALSE;
    VkBool32 intelDeviceInfo = VK_FALSE;

    /// @returns Whether there are all extensions that NVIDIA's NGX needs for DLAA
    [[nodiscard]] auto hasNgxExtensions() const noexcept -> bool {
      return nvxBinaryImport != VK_FALSE
             && nvxImageViewHandle != VK_FALSE
             && khrBufferDeviceAddress != VK_FALSE
             && khrPushDescriptor != VK_FALSE;
    }
};

/// @brief Memory types and heaps of a device
struct SwvkDeviceMemoryInfo {
    VkPhysicalDeviceMemoryProperties2 core =
      vk::makeStruct<VkPhysicalDeviceMemoryProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2);
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget =
      vk::makeStruct<VkPhysicalDeviceMemoryBudgetPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT);
};

/// @brief Device extensions the backend knows about
///
/// The spec version of an entry is 0 while the extension is not supported or not enabled.
struct SwvkDeviceExtensionInfo {
    VkExtensionProperties extAttachmentFeedbackLoopLayout =
      vk::makeExtension(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
    VkExtensionProperties extBorderColorSwizzle =
      vk::makeExtension(VK_EXT_BORDER_COLOR_SWIZZLE_EXTENSION_NAME);
    VkExtensionProperties extConservativeRasterization =
      vk::makeExtension(VK_EXT_CONSERVATIVE_RASTERIZATION_EXTENSION_NAME);
    VkExtensionProperties extCustomBorderColor =
      vk::makeExtension(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    VkExtensionProperties extDepthClipEnable =
      vk::makeExtension(VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME);
    VkExtensionProperties extDepthBiasControl =
      vk::makeExtension(VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME);
    VkExtensionProperties extDescriptorBuffer =
      vk::makeExtension(VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME);
    VkExtensionProperties extDescriptorHeap =
      vk::makeExtension(VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME);
    VkExtensionProperties extDynamicRenderingUnusedAttachments =
      vk::makeExtension(VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME);
    VkExtensionProperties extExtendedDynamicState3 =
      vk::makeExtension(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
    VkExtensionProperties extFragmentShaderInterlock =
      vk::makeExtension(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
    VkExtensionProperties extFullScreenExclusive =
      vk::makeExtension(VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME);
    VkExtensionProperties extGraphicsPipelineLibrary =
      vk::makeExtension(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
    VkExtensionProperties extHdrMetadata =
      vk::makeExtension(VK_EXT_HDR_METADATA_EXTENSION_NAME);
    VkExtensionProperties extLineRasterization =
      vk::makeExtension(VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME);
    VkExtensionProperties extMemoryBudget =
      vk::makeExtension(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    VkExtensionProperties extMemoryPriority =
      vk::makeExtension(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
    VkExtensionProperties extMultiDraw =
      vk::makeExtension(VK_EXT_MULTI_DRAW_EXTENSION_NAME);
    VkExtensionProperties extNonSeamlessCubeMap =
      vk::makeExtension(VK_EXT_NON_SEAMLESS_CUBE_MAP_EXTENSION_NAME);
    VkExtensionProperties extPageableDeviceLocalMemory =
      vk::makeExtension(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
    VkExtensionProperties extPresentTiming =
      vk::makeExtension(VK_EXT_PRESENT_TIMING_EXTENSION_NAME);
    VkExtensionProperties extRobustness2 =
      vk::makeExtension(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
    VkExtensionProperties extSampleLocations =
      vk::makeExtension(VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME);
    VkExtensionProperties extShaderModuleIdentifier =
      vk::makeExtension(VK_EXT_SHADER_MODULE_IDENTIFIER_EXTENSION_NAME);
    VkExtensionProperties extShaderStencilExport =
      vk::makeExtension(VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME);
    VkExtensionProperties extSwapchainMaintenance1 =
      vk::makeExtension(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
    VkExtensionProperties extTransformFeedback =
      vk::makeExtension(VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
    VkExtensionProperties extVertexAttributeDivisor =
      vk::makeExtension(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
    VkExtensionProperties khrBufferDeviceAddress =
      vk::makeExtension(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
    VkExtensionProperties khrCalibratedTimestamps =
      vk::makeExtension(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    VkExtensionProperties khrDeviceFault =
      vk::makeExtension(VK_KHR_DEVICE_FAULT_EXTENSION_NAME);
    VkExtensionProperties khrDynamicRenderingLocalRead =
      vk::makeExtension(VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);
    VkExtensionProperties khrExternalMemoryWin32 =
      vk::makeExtension(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
    VkExtensionProperties khrExternalSemaphoreWin32 =
      vk::makeExtension(VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
    VkExtensionProperties khrIncrementalPresent =
      vk::makeExtension(VK_KHR_INCREMENTAL_PRESENT_EXTENSION_NAME);
    VkExtensionProperties khrLoadStoreOpNone =
      vk::makeExtension(VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME);
    VkExtensionProperties khrMaintenance5 =
      vk::makeExtension(VK_KHR_MAINTENANCE_5_EXTENSION_NAME);
    VkExtensionProperties khrMaintenance6 =
      vk::makeExtension(VK_KHR_MAINTENANCE_6_EXTENSION_NAME);
    VkExtensionProperties khrMaintenance7 =
      vk::makeExtension(VK_KHR_MAINTENANCE_7_EXTENSION_NAME);
    VkExtensionProperties khrMaintenance8 =
      vk::makeExtension(VK_KHR_MAINTENANCE_8_EXTENSION_NAME);
    VkExtensionProperties khrMaintenance9 =
      vk::makeExtension(VK_KHR_MAINTENANCE_9_EXTENSION_NAME);
    VkExtensionProperties khrMaintenance10 =
      vk::makeExtension(VK_KHR_MAINTENANCE_10_EXTENSION_NAME);
    VkExtensionProperties khrMaintenance11 =
      vk::makeExtension(VK_KHR_MAINTENANCE_11_EXTENSION_NAME);
    VkExtensionProperties khrPipelineLibrary =
      vk::makeExtension(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
    VkExtensionProperties khrPresentId =
      vk::makeExtension(VK_KHR_PRESENT_ID_EXTENSION_NAME);
    VkExtensionProperties khrPresentId2 =
      vk::makeExtension(VK_KHR_PRESENT_ID_2_EXTENSION_NAME);
    VkExtensionProperties khrPresentWait =
      vk::makeExtension(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
    VkExtensionProperties khrPresentWait2 =
      vk::makeExtension(VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME);
    VkExtensionProperties khrPushDescriptor =
      vk::makeExtension(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
    VkExtensionProperties khrShaderFloatControls2 =
      vk::makeExtension(VK_KHR_SHADER_FLOAT_CONTROLS_2_EXTENSION_NAME);
    VkExtensionProperties khrShaderSubgroupUniformControlFlow =
      vk::makeExtension(VK_KHR_SHADER_SUBGROUP_UNIFORM_CONTROL_FLOW_EXTENSION_NAME);
    VkExtensionProperties khrShaderUntypedPointers =
      vk::makeExtension(VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME);
    VkExtensionProperties khrSwapchain =
      vk::makeExtension(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    VkExtensionProperties khrSwapchainMaintenance1 =
      vk::makeExtension(VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
    VkExtensionProperties khrSwapchainMutableFormat =
      vk::makeExtension(VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_EXTENSION_NAME);
    VkExtensionProperties khrUnifiedImageLayouts =
      vk::makeExtension(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
    VkExtensionProperties khrWin32KeyedMutex =
      vk::makeExtension(VK_KHR_WIN32_KEYED_MUTEX_EXTENSION_NAME);
    VkExtensionProperties amdBufferMarker =
      vk::makeExtension(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
    VkExtensionProperties amdMixedAttachmentSamples =
      vk::makeExtension(VK_AMD_MIXED_ATTACHMENT_SAMPLES_EXTENSION_NAME);
    VkExtensionProperties nvDeviceDiagnosticCheckpoints =
      vk::makeExtension(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
    VkExtensionProperties nvFramebufferMixedSamples =
      vk::makeExtension(VK_NV_FRAMEBUFFER_MIXED_SAMPLES_EXTENSION_NAME);
    VkExtensionProperties nvLowLatency2 =
      vk::makeExtension(VK_NV_LOW_LATENCY_2_EXTENSION_NAME);
    VkExtensionProperties nvRawAccessChains =
      vk::makeExtension(VK_NV_RAW_ACCESS_CHAINS_EXTENSION_NAME);
    VkExtensionProperties nvxBinaryImport =
      vk::makeExtension(VK_NVX_BINARY_IMPORT_EXTENSION_NAME);
    VkExtensionProperties nvxImageViewHandle =
      vk::makeExtension(VK_NVX_IMAGE_VIEW_HANDLE_EXTENSION_NAME);
    VkExtensionProperties intelDeviceInfo =
      vk::makeExtension(VK_INTEL_DEVICE_INFO_EXTENSION_NAME);
};

/// @brief Properties of a queue family
struct SwvkDeviceQueueInfo {
    VkQueueFamilyProperties2 core =
      vk::makeStruct<VkQueueFamilyProperties2>(VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2);
    VkQueueFamilyOwnershipTransferPropertiesKHR ownershipTransfer =
      vk::makeStruct<VkQueueFamilyOwnershipTransferPropertiesKHR>(VK_STRUCTURE_TYPE_QUEUE_FAMILY_OWNERSHIP_TRANSFER_PROPERTIES_KHR);
};

// clang-format on

/// @brief Queue family and index of a device queue
struct SwvkDeviceQueueIndex {
    uint32t family = VK_QUEUE_FAMILY_IGNORED;
    uint32t index  = 0U;
};

/// @brief The queues the backend uses
struct SwvkDeviceQueueMapping {
    SwvkDeviceQueueIndex graphics;
    SwvkDeviceQueueIndex transfer;
    SwvkDeviceQueueIndex sparse;
};

/// @brief Device capability info
///
/// Queries what a physical device supports and works out the extensions, features and queues
/// to create a device with. The feature structures point at each other through @c pNext, so an
/// object can be neither copied nor moved.
class SwvkDeviceCapabilities {

  public:
    /// @param instance Instance the adapter belongs to
    /// @param adapter Physical device to query
    /// @param safeMode Leaves out features that have caused device creation to fail
    SwvkDeviceCapabilities(const SwvkInstance& instance,
                           VkPhysicalDevice    adapter,
                           bool                safeMode = false);
    ~SwvkDeviceCapabilities()                                                = default;

    SwvkDeviceCapabilities(const SwvkDeviceCapabilities&)                    = delete;
    SwvkDeviceCapabilities(SwvkDeviceCapabilities&&)                         = delete;
    auto operator=(const SwvkDeviceCapabilities&) -> SwvkDeviceCapabilities& = delete;
    auto operator=(SwvkDeviceCapabilities&&) -> SwvkDeviceCapabilities&      = delete;

    /// @returns The features to enable, chained through @c pNext starting at @c core
    [[nodiscard]] auto getFeatures() const noexcept -> const SwvkDeviceFeatures& {
      return m_features_enabled;
    }

    [[nodiscard]] auto getProperties() const noexcept -> const SwvkDeviceInfo& {
      return m_properties;
    }

    [[nodiscard]] auto getMemoryInfo() const noexcept -> const SwvkDeviceMemoryInfo& {
      return m_memory;
    }

    [[nodiscard]] auto getQueueProperties(uint32t family) const noexcept
      -> const SwvkDeviceQueueInfo& {
      return m_queues_available[family];
    }

    [[nodiscard]] auto getQueueMapping() const noexcept -> SwvkDeviceQueueMapping {
      return m_queue_mapping;
    }

    /// @returns The extensions to enable when creating the device
    [[nodiscard]] auto getEnabledExtensions() const noexcept
      -> dakt::span<const VkExtensionProperties* const> {
      return m_extension_list;
    }

    /// @returns The queues to create with the device, with their priorities filled in
    [[nodiscard]] auto getEnabledQueues() const noexcept
      -> dakt::span<const VkDeviceQueueCreateInfo> {
      return m_queues_enabled;
    }

    /// @brief Checks whether the device supports everything the backend requires
    /// @returns Nothing if the device can be used, or the reason why it cannot
    [[nodiscard]] auto checkCompatibility() -> dakt::optional<dakt::string>;

    /// @brief Logs the device, its queues and memory, and the enabled extensions and features
    void logDeviceInfo();

    /// @brief Decodes a driver version number, which each vendor packs differently
    [[nodiscard]] static auto decodeDriverVersion(VkDriverId driverId, uint32t version) noexcept
      -> Version;

  private:
    SwvkDeviceInfo                             m_properties;
    SwvkDeviceFeatures                         m_features_supported;
    SwvkDeviceFeatures                         m_features_enabled;
    SwvkDeviceExtensionInfo                    m_extensions_supported;
    SwvkDeviceExtensionInfo                    m_extensions_enabled;
    SwvkDeviceMemoryInfo                       m_memory;
    SwvkDeviceQueueMapping                     m_queue_mapping;

    bool                                       m_has_mesh_shader             = false;
    bool                                       m_has_mesh_shader_derivatives = false;
    bool                                       m_has_fmask                   = false;

    dakt::vector<const VkExtensionProperties*> m_extension_list;
    dakt::vector<SwvkDeviceQueueInfo>          m_queues_available;
    dakt::vector<VkDeviceQueueCreateInfo>      m_queues_enabled;
    dakt::vector<float>                        m_queue_priorities;

    void initSupportedExtensions(const SwvkInstance& instance, VkPhysicalDevice adapter);
    void initSupportedFeatures(const SwvkInstance& instance, VkPhysicalDevice adapter);
    void initDeviceProperties(const SwvkInstance& instance, VkPhysicalDevice adapter);
    void initQueueProperties(const SwvkInstance& instance, VkPhysicalDevice adapter);
    void initMemoryProperties(const SwvkInstance& instance, VkPhysicalDevice adapter);

    void disableUnusedFeatures(const SwvkInstance& instance, bool safeMode);
    void disableUnusedNvxFeatures(const SwvkInstance& instance, bool safeMode);
    void disableUnusedDescriptorFeatures(const SwvkInstance& instance);
    void disableUnusedPresentFeatures(const SwvkInstance& instance);
    void disableUnusedSparseFeatures() noexcept;
    void enableFeaturesAndExtensions();
    void enableQueues();
    void enableQueue(SwvkDeviceQueueIndex queue);

    [[nodiscard]] auto findQueueFamily(VkQueueFlags mask, VkQueueFlags flags) const noexcept
      -> uint32t;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_DEVICE_INFO_HXX
