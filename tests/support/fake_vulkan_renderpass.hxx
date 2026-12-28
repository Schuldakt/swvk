/// @file fake_vulkan_renderpass.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Render passes with all of their attachments for the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_RENDERPASS_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_RENDERPASS_HXX

#include <core/config>

#include <array>
#include <bit>
#include <optional>
#include <span>
#include <vector>

#include <com/include.hxx>
#include <rc/rc_ptr.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <support/fake_vulkan_sampler.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// Usage: call install() once, and nothing else's install(): it brings in the command buffer fakes.
// Create devices with createDevice(), which forgets everything about the previous one.
namespace test::fake::renderpass {

/// @brief An attachment of a render pass
struct Attachment {
    VkImageView         view               = VK_NULL_HANDLE;
    VkImageLayout       layout             = VK_IMAGE_LAYOUT_UNDEFINED;
    VkAttachmentLoadOp  loadOp             = VK_ATTACHMENT_LOAD_OP_LOAD;
    VkAttachmentStoreOp storeOp            = VK_ATTACHMENT_STORE_OP_STORE;
    /// The bytes of the union
    dakt::array<uint32t, 4U> clearValue    = {};
    VkResolveModeFlagBits    resolveMode   = VK_RESOLVE_MODE_NONE;
    VkImageView              resolveView   = VK_NULL_HANDLE;
    VkImageLayout            resolveLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    /// From @c VkAttachmentFeedbackLoopInfoEXT, if it is there
    dakt::optional<bool> feedbackLoop;
    /// From @c VkRenderingAttachmentFlagsInfoKHR, if it is there
    dakt::optional<VkRenderingAttachmentFlagsKHR> flags;

    [[nodiscard]] auto operator==(const Attachment& other) const noexcept -> bool = default;
};

/// @brief A call to @c vkCmdBeginRendering
struct Pass {
    /// Where it was recorded
    VkCommandBuffer          commands = VK_NULL_HANDLE;
    VkRenderingFlags         flags    = 0U;
    VkRect2D                 area     = {};
    uint32t                  layers   = 0U;
    dakt::vector<Attachment> colors;
    bool                     hasDepth   = false;
    bool                     hasStencil = false;
    /// Only if they are there
    Attachment depth;
    Attachment stencil;
};

/// @brief What a secondary command buffer inherits from the render pass
struct Inheritance {
    VkCommandBuffer        commands = VK_NULL_HANDLE;
    VkRenderingFlags       flags    = 0U;
    dakt::vector<VkFormat> colorFormats;
    VkFormat               depthFormat   = VK_FORMAT_UNDEFINED;
    VkFormat               stencilFormat = VK_FORMAT_UNDEFINED;
    VkSampleCountFlags     samples       = 0U;
};

/// @brief A clear in a render pass
struct Clear {
    VkImageAspectFlags       aspects    = 0U;
    uint32t                  attachment = 0U;
    dakt::array<uint32t, 4U> value      = {};
};

/// @brief What was recorded since the device was created, in order
struct State {
    dakt::vector<Pass>        passes;
    dakt::vector<Inheritance> inheritances;
    dakt::vector<Clear>       clears;
};

/// @returns The one state of the test
inline auto state() -> State& {
  static State instance;
  return instance;
}

/// @brief What to create a device with
struct DeviceOptions {
    bool unifiedLayouts      = false;
    /// Depth and stencil attachments are accessed separately
    bool maintenance7        = false;
    bool maintenance10       = false;
    bool localRead           = false;
    /// The backend uses the general layout for most images on RADV, even without the extension
    VkDriverId driver        = VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS;
    uint32t    driverVersion = 0U;
    /// Whether sRGB resolves average linear light by themselves, and whether they can be told to.
    /// Needs @c maintenance10.
    bool appliesTransfer     = false;
    bool controlsTransfer    = false;
    /// Options for @c SWVK_CONFIG
    const char* config       = "";
    /// Value of @c SWVK_DEBUG
    const char* debug        = "";
};

namespace detail {

/// @returns What the devices report about sRGB resolves
inline auto resolveProperties() -> VkPhysicalDeviceMaintenance10PropertiesKHR& {
  static auto instance = vk::makeStruct<VkPhysicalDeviceMaintenance10PropertiesKHR>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_PROPERTIES_KHR);
  return instance;
}

[[nodiscard]] inline auto copyAttachment(const VkRenderingAttachmentInfo& info) -> Attachment {
  cmd::detail::expect(info.sType == VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);

  Attachment result;
  result.view          = info.imageView;
  result.layout        = info.imageLayout;
  result.loadOp        = info.loadOp;
  result.storeOp       = info.storeOp;
  result.clearValue    = dakt::bit_cast<dakt::array<uint32t, 4U>>(info.clearValue);
  result.resolveMode   = info.resolveMode;
  result.resolveView   = info.resolveImageView;
  result.resolveLayout = info.resolveImageLayout;

  if (const void* pItem =
        vk::scanChain(info.pNext, VK_STRUCTURE_TYPE_ATTACHMENT_FEEDBACK_LOOP_INFO_EXT);
      pItem != nullptr) {
    result.feedbackLoop =
      static_cast<const VkAttachmentFeedbackLoopInfoEXT*>(pItem)->feedbackLoopEnable != VK_FALSE;
  }

  if (const void* pItem =
        vk::scanChain(info.pNext, VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_FLAGS_INFO_KHR);
      pItem != nullptr) {
    result.flags = static_cast<const VkRenderingAttachmentFlagsInfoKHR*>(pItem)->flags;
  }

  return result;
}

VKAPI_ATTR inline void VKAPI_CALL beginRendering(VkCommandBuffer        commands,
                                                 const VkRenderingInfo* info) {
  cmd::detail::record(commands, "BeginRendering", info);

  Pass& pass    = state().passes.emplace_back();
  pass.commands = commands;
  pass.flags    = info->flags;
  pass.area     = info->renderArea;
  pass.layers   = info->layerCount;

  for (const VkRenderingAttachmentInfo& color :
       dakt::span(info->pColorAttachments, info->colorAttachmentCount)) {
    pass.colors.push_back(copyAttachment(color));
  }

  if (info->pDepthAttachment != nullptr) {
    pass.hasDepth = true;
    pass.depth    = copyAttachment(*info->pDepthAttachment);
  }

  if (info->pStencilAttachment != nullptr) {
    pass.hasStencil = true;
    pass.stencil    = copyAttachment(*info->pStencilAttachment);
  }
}

VKAPI_ATTR inline auto VKAPI_CALL beginCommandBuffer(VkCommandBuffer                 commands,
                                                     const VkCommandBufferBeginInfo* info)
  -> VkResult {
  const void* pItem = info->pInheritanceInfo != nullptr
                        ? vk::scanChain(info->pInheritanceInfo->pNext,
                                        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO)
                        : nullptr;

  if (pItem != nullptr) {
    const auto& rendering = *static_cast<const VkCommandBufferInheritanceRenderingInfo*>(pItem);
    const dakt::span Formats(rendering.pColorAttachmentFormats, rendering.colorAttachmentCount);

    Inheritance&     inheritance = state().inheritances.emplace_back();
    inheritance.commands         = commands;
    inheritance.flags            = rendering.flags;
    inheritance.depthFormat      = rendering.depthAttachmentFormat;
    inheritance.stencilFormat    = rendering.stencilAttachmentFormat;
    inheritance.samples          = static_cast<VkSampleCountFlags>(rendering.rasterizationSamples);
    inheritance.colorFormats.assign(Formats.begin(), Formats.end());
  }

  return cmd::detail::beginCommandBuffer(commands, info);
}

VKAPI_ATTR inline void VKAPI_CALL clearAttachments(VkCommandBuffer          commands,
                                                   uint32t                  attachmentCount,
                                                   const VkClearAttachment* attachments,
                                                   uint32t                  rectCount,
                                                   const VkClearRect*       rects) {
  cmd::detail::clearAttachments(commands, attachmentCount, attachments, rectCount, rects);

  for (const VkClearAttachment& clear : dakt::span(attachments, attachmentCount)) {
    state().clears.push_back({.aspects    = clear.aspectMask,
                              .attachment = clear.colorAttachment,
                              .value = dakt::bit_cast<dakt::array<uint32t, 4U>>(clear.clearValue)});
  }
}

inline void adjustFeatures(VkPhysicalDeviceFeatures2& features) {
  sampler::detail::adjustFeatures(features);

  if (auto* pFeatures = findStruct<VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR);
      pFeatures != nullptr) {
    pFeatures->unifiedImageLayouts = VK_TRUE;
  }

  if (auto* pFeatures = findStruct<VkPhysicalDeviceMaintenance7FeaturesKHR>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_7_FEATURES_KHR);
      pFeatures != nullptr) {
    pFeatures->maintenance7 = VK_TRUE;
  }

  if (auto* pFeatures = findStruct<VkPhysicalDeviceMaintenance10FeaturesKHR>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_FEATURES_KHR);
      pFeatures != nullptr) {
    pFeatures->maintenance10 = VK_TRUE;
  }

  if (auto* pFeatures = findStruct<VkPhysicalDeviceDynamicRenderingLocalReadFeatures>(
        features.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES);
      pFeatures != nullptr) {
    pFeatures->dynamicRenderingLocalRead = VK_TRUE;
  }
}

inline void adjustProperties(VkPhysicalDeviceProperties2& properties) {
  constexpr uint32t kMaxSize   = 16'384U;
  constexpr uint32t kMaxLayers = 2'048U;

  sampler::detail::adjustProperties(properties);

  VkPhysicalDeviceLimits& limits = properties.properties.limits;
  limits.maxFramebufferWidth     = kMaxSize;
  limits.maxFramebufferHeight    = kMaxSize;
  limits.maxFramebufferLayers    = kMaxLayers;

  if (auto* pProperties = findStruct<VkPhysicalDeviceMaintenance7PropertiesKHR>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_7_PROPERTIES_KHR);
      pProperties != nullptr) {
    pProperties->separateDepthStencilAttachmentAccess = VK_TRUE;
  }

  if (auto* pProperties = findStruct<VkPhysicalDeviceMaintenance10PropertiesKHR>(
        properties.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_PROPERTIES_KHR);
      pProperties != nullptr) {
    const auto& reported = resolveProperties();
    pProperties->resolveSrgbFormatAppliesTransferFunction =
      reported.resolveSrgbFormatAppliesTransferFunction;
    pProperties->resolveSrgbFormatSupportsTransferFunctionControl =
      reported.resolveSrgbFormatSupportsTransferFunctionControl;
  }
}

} // namespace detail

/// @brief Adds all functions to the fake driver. Call it once, before a device is created.
inline void install() {
  using util::functionCast;

  // The first function of a name is the one that is found, so these come before those they wrap
  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkCmdBeginRendering", functionCast<PFN_vkVoidFunction>(&detail::beginRendering)},
    {"vkBeginCommandBuffer", functionCast<PFN_vkVoidFunction>(&detail::beginCommandBuffer)},
    {"vkCmdClearAttachments", functionCast<PFN_vkVoidFunction>(&detail::clearAttachments)},
  }));
  // clang-format on

  cmd::install();
}

/// @brief Creates a fake device in the legacy descriptor model
[[nodiscard]] inline auto createDevice(const DeviceOptions& options) -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kHeapSize = 256U * memory::kMib;

  cmd::reset();
  state() = State();

  Device device;
  descriptor::useModel(device, descriptor::Model::kLegacy, false);

  device.driverId         = options.driver;
  device.driverVersion    = options.driverVersion;
  device.adjustFeatures   = &detail::adjustFeatures;
  device.adjustProperties = &detail::adjustProperties;

  auto& resolves          = detail::resolveProperties();
  resolves.resolveSrgbFormatAppliesTransferFunction =
    static_cast<VkBool32>(options.appliesTransfer);
  resolves.resolveSrgbFormatSupportsTransferFunctionControl =
    static_cast<VkBool32>(options.controlsTransfer);

  for (VkMemoryHeap& heap : device.heaps) {
    heap.size = kHeapSize;
  }

  // Without the extension, the backend does not ask for the feature
  const auto Add = [&device](bool enabled, const char* extension) -> void {
    if (enabled) {
      device.extensions.emplace_back(extension);
    }
  };

  Add(options.unifiedLayouts, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
  Add(options.maintenance7, VK_KHR_MAINTENANCE_7_EXTENSION_NAME);
  Add(options.maintenance10, VK_KHR_MAINTENANCE_10_EXTENSION_NAME);
  Add(options.localRead, VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);

  ::SetEnvironmentVariableA("SWVK_CONFIG", options.config);
  ::SetEnvironmentVariableA("SWVK_DEBUG", options.debug);
  driver().devices = {device};

  // The device keeps the instance alive
  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &cmd::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

} // namespace test::fake::renderpass

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_RENDERPASS_HXX
