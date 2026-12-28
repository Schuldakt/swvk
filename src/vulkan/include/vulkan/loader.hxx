/// @file loader.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Loads the Vulkan library and its library, instance and device level functions
/// @version 0.1
/// @date 2026-12-21

#ifndef SWVK_VULKAN_LOADER_HXX
#define SWVK_VULKAN_LOADER_HXX

#include <core/config>

#include <com/include.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <util/library.hxx>

// The core API and the Windows surface extension, the only window system that is used.
// vulkan_win32.h relies on the Windows types from <com/include.hxx>.
#include <vulkan/vk_platform.h>  // IWYU pragma: export
#include <vulkan/vulkan_core.h>  // IWYU pragma: export
#include <vulkan/vulkan_win32.h> // IWYU pragma: export

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace vk {

/// @brief Vulkan library loader
///
/// Dynamically loads the Vulkan library and provides methods to load Vulkan functions that can
/// be called before creating an instance.
class LibraryLoader : public RcObject {

  public:
    /// @brief Loads the Vulkan library. If it cannot be found, every function is @c nullptr.
    LibraryLoader();

    /// @brief Uses an entry point that the caller obtained, without loading a library
    explicit LibraryLoader(PFN_vkGetInstanceProcAddr loaderProc) noexcept;

    virtual ~LibraryLoader();

    LibraryLoader(const LibraryLoader&)                    = delete;
    LibraryLoader(LibraryLoader&&)                         = delete;
    auto operator=(const LibraryLoader&) -> LibraryLoader& = delete;
    auto operator=(LibraryLoader&&) -> LibraryLoader&      = delete;

    /// @brief Looks up a function
    /// @param instance Instance the function is for, or @c VK_NULL_HANDLE for a global one
    /// @param name Function name
    /// @returns The function, or @c nullptr if there is none or the library is not loaded
    [[nodiscard]] auto sym(VkInstance instance, const char* name) const -> PFN_vkVoidFunction;

    /// @brief Looks up a function that needs no instance
    [[nodiscard]] auto sym(const char* name) const -> PFN_vkVoidFunction;

    [[nodiscard]] auto getLoaderProc() const noexcept -> PFN_vkGetInstanceProcAddr {
      return m_get_instance_proc_addr;
    }

  protected:
    /// @brief Looks up a function and gives it its type
    template <util::FunctionPointer Fn> [[nodiscard]] auto load(const char* name) const -> Fn {
      return util::functionCast<Fn>(sym(name));
    }

  private:
    HMODULE                   m_library                = nullptr;
    PFN_vkGetInstanceProcAddr m_get_instance_proc_addr = nullptr;
};

/// @brief Vulkan instance loader
///
/// Loads Vulkan functions that can be called for a specific instance.
class InstanceLoader : public RcObject {

  public:
    /// @param library Library the instance was created with
    /// @param owned Whether the instance is destroyed together with the function table
    /// @param instance The instance
    InstanceLoader(const Rc<LibraryLoader>& library, bool owned, VkInstance instance) noexcept;

    virtual ~InstanceLoader()                                = default;

    InstanceLoader(const InstanceLoader&)                    = delete;
    InstanceLoader(InstanceLoader&&)                         = delete;
    auto operator=(const InstanceLoader&) -> InstanceLoader& = delete;
    auto operator=(InstanceLoader&&) -> InstanceLoader&      = delete;

    /// @brief Looks up a function of the instance
    [[nodiscard]] auto sym(const char* name) const -> PFN_vkVoidFunction;

    [[nodiscard]] auto getLoaderProc() const noexcept -> PFN_vkGetInstanceProcAddr {
      return m_library->getLoaderProc();
    }

    [[nodiscard]] auto instance() const noexcept -> VkInstance { return m_instance; }

  protected:
    /// @brief Looks up a function and gives it its type
    template <util::FunctionPointer Fn> [[nodiscard]] auto load(const char* name) const -> Fn {
      return util::functionCast<Fn>(sym(name));
    }

    [[nodiscard]] auto owned() const noexcept -> bool { return m_owned; }

  private:
    Rc<LibraryLoader> m_library;
    VkInstance        m_instance;
    bool              m_owned;
};

/// @brief Vulkan device loader
///
/// Loads Vulkan functions for a specific device.
class DeviceLoader : public RcObject {

  public:
    /// @param library Instance the device was created with
    /// @param owned Whether the device is destroyed together with the function table
    /// @param device The device
    DeviceLoader(const Rc<InstanceLoader>& library, bool owned, VkDevice device);

    virtual ~DeviceLoader()                              = default;

    DeviceLoader(const DeviceLoader&)                    = delete;
    DeviceLoader(DeviceLoader&&)                         = delete;
    auto operator=(const DeviceLoader&) -> DeviceLoader& = delete;
    auto operator=(DeviceLoader&&) -> DeviceLoader&      = delete;

    /// @brief Looks up a function of the device
    [[nodiscard]] auto sym(const char* name) const -> PFN_vkVoidFunction;

    [[nodiscard]] auto device() const noexcept -> VkDevice { return m_device; }

  protected:
    /// @brief Looks up a function and gives it its type
    template <util::FunctionPointer Fn> [[nodiscard]] auto load(const char* name) const -> Fn {
      return util::functionCast<Fn>(sym(name));
    }

    [[nodiscard]] auto owned() const noexcept -> bool { return m_owned; }

  private:
    Rc<InstanceLoader>      m_library;
    PFN_vkGetDeviceProcAddr m_get_device_proc_addr;
    VkDevice                m_device;
    bool                    m_owned;
};

/// @brief Vulkan library functions
///
/// Vulkan functions that are called before creating an actual Vulkan instance. A function the
/// library does not provide is @c nullptr.
struct LibraryFn : LibraryLoader {
    LibraryFn() = default;

    explicit LibraryFn(PFN_vkGetInstanceProcAddr loaderProc) noexcept
        : LibraryLoader(loaderProc) {}

    ::PFN_vkCreateInstance vkCreateInstance = load<::PFN_vkCreateInstance>("vkCreateInstance");
    ::PFN_vkEnumerateInstanceLayerProperties vkEnumerateInstanceLayerProperties =
      load<::PFN_vkEnumerateInstanceLayerProperties>("vkEnumerateInstanceLayerProperties");
    ::PFN_vkEnumerateInstanceExtensionProperties vkEnumerateInstanceExtensionProperties =
      load<::PFN_vkEnumerateInstanceExtensionProperties>("vkEnumerateInstanceExtensionProperties");
};

/// @brief Vulkan instance functions
///
/// Vulkan functions for a given instance that are independent of any Vulkan devices. A function
/// the instance does not provide is @c nullptr.
struct InstanceFn : InstanceLoader {
    InstanceFn(const Rc<LibraryLoader>& library, bool owned, VkInstance instance);
    ~InstanceFn() override;

    InstanceFn(const InstanceFn&)                                       = delete;
    InstanceFn(InstanceFn&&)                                            = delete;
    auto                    operator=(const InstanceFn&) -> InstanceFn& = delete;
    auto                    operator=(InstanceFn&&) -> InstanceFn&      = delete;

    ::PFN_vkCreateDevice    vkCreateDevice    = load<::PFN_vkCreateDevice>("vkCreateDevice");
    ::PFN_vkDestroyInstance vkDestroyInstance = load<::PFN_vkDestroyInstance>("vkDestroyInstance");
    ::PFN_vkEnumerateDeviceExtensionProperties vkEnumerateDeviceExtensionProperties =
      load<::PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
    ::PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices =
      load<::PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices");
    ::PFN_vkGetPhysicalDeviceExternalSemaphoreProperties
                                      vkGetPhysicalDeviceExternalSemaphoreProperties =
                                        load<::PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(
                                          "vkGetPhysicalDeviceExternalSemaphoreProperties");
    ::PFN_vkGetPhysicalDeviceFeatures vkGetPhysicalDeviceFeatures =
      load<::PFN_vkGetPhysicalDeviceFeatures>("vkGetPhysicalDeviceFeatures");
    ::PFN_vkGetPhysicalDeviceFeatures2 vkGetPhysicalDeviceFeatures2 =
      load<::PFN_vkGetPhysicalDeviceFeatures2>("vkGetPhysicalDeviceFeatures2");
    ::PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties =
      load<::PFN_vkGetPhysicalDeviceFormatProperties>("vkGetPhysicalDeviceFormatProperties");
    ::PFN_vkGetPhysicalDeviceFormatProperties2 vkGetPhysicalDeviceFormatProperties2 =
      load<::PFN_vkGetPhysicalDeviceFormatProperties2>("vkGetPhysicalDeviceFormatProperties2");
    ::PFN_vkGetPhysicalDeviceProperties2 vkGetPhysicalDeviceProperties2 =
      load<::PFN_vkGetPhysicalDeviceProperties2>("vkGetPhysicalDeviceProperties2");
    ::PFN_vkGetPhysicalDeviceImageFormatProperties vkGetPhysicalDeviceImageFormatProperties =
      load<::PFN_vkGetPhysicalDeviceImageFormatProperties>(
        "vkGetPhysicalDeviceImageFormatProperties");
    ::PFN_vkGetPhysicalDeviceImageFormatProperties2 vkGetPhysicalDeviceImageFormatProperties2 =
      load<::PFN_vkGetPhysicalDeviceImageFormatProperties2>(
        "vkGetPhysicalDeviceImageFormatProperties2");
    ::PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties =
      load<::PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties");
    ::PFN_vkGetPhysicalDeviceMemoryProperties2 vkGetPhysicalDeviceMemoryProperties2 =
      load<::PFN_vkGetPhysicalDeviceMemoryProperties2>("vkGetPhysicalDeviceMemoryProperties2");
    ::PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties =
      load<::PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties");
    ::PFN_vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceQueueFamilyProperties =
      load<::PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        "vkGetPhysicalDeviceQueueFamilyProperties");
    ::PFN_vkGetPhysicalDeviceQueueFamilyProperties2 vkGetPhysicalDeviceQueueFamilyProperties2 =
      load<::PFN_vkGetPhysicalDeviceQueueFamilyProperties2>(
        "vkGetPhysicalDeviceQueueFamilyProperties2");
    ::PFN_vkGetPhysicalDeviceSparseImageFormatProperties
      vkGetPhysicalDeviceSparseImageFormatProperties =
        load<::PFN_vkGetPhysicalDeviceSparseImageFormatProperties>(
          "vkGetPhysicalDeviceSparseImageFormatProperties");
    ::PFN_vkGetPhysicalDeviceSparseImageFormatProperties2
      vkGetPhysicalDeviceSparseImageFormatProperties2 =
        load<::PFN_vkGetPhysicalDeviceSparseImageFormatProperties2>(
          "vkGetPhysicalDeviceSparseImageFormatProperties2");

    // VK_KHR_calibrated_timestamps
    ::PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR
      vkGetPhysicalDeviceCalibrateableTimeDomainsKHR =
        load<::PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR>(
          "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR");

    // VK_KHR_get_surface_capabilities2
    ::PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR vkGetPhysicalDeviceSurfaceCapabilities2KHR =
      load<::PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
        "vkGetPhysicalDeviceSurfaceCapabilities2KHR");
    ::PFN_vkGetPhysicalDeviceSurfaceFormats2KHR vkGetPhysicalDeviceSurfaceFormats2KHR =
      load<::PFN_vkGetPhysicalDeviceSurfaceFormats2KHR>("vkGetPhysicalDeviceSurfaceFormats2KHR");
    // VK_KHR_surface

    ::PFN_vkCreateWin32SurfaceKHR vkCreateWin32SurfaceKHR =
      load<::PFN_vkCreateWin32SurfaceKHR>("vkCreateWin32SurfaceKHR");
    ::PFN_vkGetPhysicalDeviceWin32PresentationSupportKHR
                              vkGetPhysicalDeviceWin32PresentationSupportKHR =
                                load<::PFN_vkGetPhysicalDeviceWin32PresentationSupportKHR>(
                                  "vkGetPhysicalDeviceWin32PresentationSupportKHR");
    ::PFN_vkDestroySurfaceKHR vkDestroySurfaceKHR =
      load<::PFN_vkDestroySurfaceKHR>("vkDestroySurfaceKHR");
    ::PFN_vkGetPhysicalDeviceSurfaceSupportKHR vkGetPhysicalDeviceSurfaceSupportKHR =
      load<::PFN_vkGetPhysicalDeviceSurfaceSupportKHR>("vkGetPhysicalDeviceSurfaceSupportKHR");
    ::PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR vkGetPhysicalDeviceSurfaceCapabilitiesKHR =
      load<::PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
        "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    ::PFN_vkGetPhysicalDeviceSurfaceFormatsKHR vkGetPhysicalDeviceSurfaceFormatsKHR =
      load<::PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>("vkGetPhysicalDeviceSurfaceFormatsKHR");
    ::PFN_vkGetPhysicalDeviceSurfacePresentModesKHR vkGetPhysicalDeviceSurfacePresentModesKHR =
      load<::PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(
        "vkGetPhysicalDeviceSurfacePresentModesKHR");

    // VK_EXT_debug_utils
    ::PFN_vkCmdBeginDebugUtilsLabelEXT vkCmdBeginDebugUtilsLabelEXT =
      load<::PFN_vkCmdBeginDebugUtilsLabelEXT>("vkCmdBeginDebugUtilsLabelEXT");
    ::PFN_vkCmdEndDebugUtilsLabelEXT vkCmdEndDebugUtilsLabelEXT =
      load<::PFN_vkCmdEndDebugUtilsLabelEXT>("vkCmdEndDebugUtilsLabelEXT");
    ::PFN_vkCmdInsertDebugUtilsLabelEXT vkCmdInsertDebugUtilsLabelEXT =
      load<::PFN_vkCmdInsertDebugUtilsLabelEXT>("vkCmdInsertDebugUtilsLabelEXT");
    ::PFN_vkCreateDebugUtilsMessengerEXT vkCreateDebugUtilsMessengerEXT =
      load<::PFN_vkCreateDebugUtilsMessengerEXT>("vkCreateDebugUtilsMessengerEXT");
    ::PFN_vkDestroyDebugUtilsMessengerEXT vkDestroyDebugUtilsMessengerEXT =
      load<::PFN_vkDestroyDebugUtilsMessengerEXT>("vkDestroyDebugUtilsMessengerEXT");
    ::PFN_vkSubmitDebugUtilsMessageEXT vkSubmitDebugUtilsMessageEXT =
      load<::PFN_vkSubmitDebugUtilsMessageEXT>("vkSubmitDebugUtilsMessageEXT");

    // VK_EXT_descriptor_heap
    ::PFN_vkGetPhysicalDeviceDescriptorSizeEXT vkGetPhysicalDeviceDescriptorSizeEXT =
      load<::PFN_vkGetPhysicalDeviceDescriptorSizeEXT>("vkGetPhysicalDeviceDescriptorSizeEXT");

    // VK_EXT_full_screen_exclusive
    ::PFN_vkGetPhysicalDeviceSurfacePresentModes2EXT vkGetPhysicalDeviceSurfacePresentModes2EXT =
      load<::PFN_vkGetPhysicalDeviceSurfacePresentModes2EXT>(
        "vkGetPhysicalDeviceSurfacePresentModes2EXT");

    // VK_EXT_swapchain_maintenance1
    ::PFN_vkReleaseSwapchainImagesEXT vkReleaseSwapchainImagesEXT =
      load<::PFN_vkReleaseSwapchainImagesEXT>("vkReleaseSwapchainImagesEXT");

    // VK_EXT_sample_locations
    ::PFN_vkGetPhysicalDeviceMultisamplePropertiesEXT vkGetPhysicalDeviceMultisamplePropertiesEXT =
      load<::PFN_vkGetPhysicalDeviceMultisamplePropertiesEXT>(
        "vkGetPhysicalDeviceMultisamplePropertiesEXT");
};

/// @brief Vulkan device functions
///
/// Vulkan functions for a specific Vulkan device. This ensures that no slow dispatch code is
/// executed. A function the device does not provide is @c nullptr.
struct DeviceFn : DeviceLoader {
    DeviceFn(const Rc<InstanceLoader>& library, bool owned, VkDevice device);
    ~DeviceFn() override;

    DeviceFn(const DeviceFn&)                                      = delete;
    DeviceFn(DeviceFn&&)                                           = delete;
    auto                   operator=(const DeviceFn&) -> DeviceFn& = delete;
    auto                   operator=(DeviceFn&&) -> DeviceFn&      = delete;

    ::PFN_vkDestroyDevice  vkDestroyDevice  = load<::PFN_vkDestroyDevice>("vkDestroyDevice");
    ::PFN_vkGetDeviceQueue vkGetDeviceQueue = load<::PFN_vkGetDeviceQueue>("vkGetDeviceQueue");
    ::PFN_vkQueueSubmit    vkQueueSubmit    = load<::PFN_vkQueueSubmit>("vkQueueSubmit");
    ::PFN_vkQueueSubmit2   vkQueueSubmit2   = load<::PFN_vkQueueSubmit2>("vkQueueSubmit2");
    ::PFN_vkQueueWaitIdle  vkQueueWaitIdle  = load<::PFN_vkQueueWaitIdle>("vkQueueWaitIdle");
    ::PFN_vkDeviceWaitIdle vkDeviceWaitIdle = load<::PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle");
    ::PFN_vkAllocateMemory vkAllocateMemory = load<::PFN_vkAllocateMemory>("vkAllocateMemory");
    ::PFN_vkFreeMemory     vkFreeMemory     = load<::PFN_vkFreeMemory>("vkFreeMemory");
    ::PFN_vkMapMemory      vkMapMemory      = load<::PFN_vkMapMemory>("vkMapMemory");
    ::PFN_vkUnmapMemory    vkUnmapMemory    = load<::PFN_vkUnmapMemory>("vkUnmapMemory");
    ::PFN_vkFlushMappedMemoryRanges vkFlushMappedMemoryRanges =
      load<::PFN_vkFlushMappedMemoryRanges>("vkFlushMappedMemoryRanges");
    ::PFN_vkInvalidateMappedMemoryRanges vkInvalidateMappedMemoryRanges =
      load<::PFN_vkInvalidateMappedMemoryRanges>("vkInvalidateMappedMemoryRanges");
    ::PFN_vkGetDeviceMemoryCommitment vkGetDeviceMemoryCommitment =
      load<::PFN_vkGetDeviceMemoryCommitment>("vkGetDeviceMemoryCommitment");
    ::PFN_vkBindBufferMemory vkBindBufferMemory =
      load<::PFN_vkBindBufferMemory>("vkBindBufferMemory");
    ::PFN_vkBindImageMemory vkBindImageMemory = load<::PFN_vkBindImageMemory>("vkBindImageMemory");
    ::PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements =
      load<::PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements");
    ::PFN_vkGetBufferMemoryRequirements2 vkGetBufferMemoryRequirements2 =
      load<::PFN_vkGetBufferMemoryRequirements2>("vkGetBufferMemoryRequirements2");
    ::PFN_vkGetDeviceBufferMemoryRequirements vkGetDeviceBufferMemoryRequirements =
      load<::PFN_vkGetDeviceBufferMemoryRequirements>("vkGetDeviceBufferMemoryRequirements");
    ::PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements =
      load<::PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements");
    ::PFN_vkGetImageMemoryRequirements2 vkGetImageMemoryRequirements2 =
      load<::PFN_vkGetImageMemoryRequirements2>("vkGetImageMemoryRequirements2");
    ::PFN_vkGetDeviceImageMemoryRequirements vkGetDeviceImageMemoryRequirements =
      load<::PFN_vkGetDeviceImageMemoryRequirements>("vkGetDeviceImageMemoryRequirements");
    ::PFN_vkGetImageSparseMemoryRequirements vkGetImageSparseMemoryRequirements =
      load<::PFN_vkGetImageSparseMemoryRequirements>("vkGetImageSparseMemoryRequirements");
    ::PFN_vkGetImageSparseMemoryRequirements2 vkGetImageSparseMemoryRequirements2 =
      load<::PFN_vkGetImageSparseMemoryRequirements2>("vkGetImageSparseMemoryRequirements2");
    ::PFN_vkQueueBindSparse  vkQueueBindSparse = load<::PFN_vkQueueBindSparse>("vkQueueBindSparse");
    ::PFN_vkCreateFence      vkCreateFence     = load<::PFN_vkCreateFence>("vkCreateFence");
    ::PFN_vkDestroyFence     vkDestroyFence    = load<::PFN_vkDestroyFence>("vkDestroyFence");
    ::PFN_vkResetFences      vkResetFences     = load<::PFN_vkResetFences>("vkResetFences");
    ::PFN_vkGetFenceStatus   vkGetFenceStatus  = load<::PFN_vkGetFenceStatus>("vkGetFenceStatus");
    ::PFN_vkWaitForFences    vkWaitForFences   = load<::PFN_vkWaitForFences>("vkWaitForFences");
    ::PFN_vkCreateSemaphore  vkCreateSemaphore = load<::PFN_vkCreateSemaphore>("vkCreateSemaphore");
    ::PFN_vkDestroySemaphore vkDestroySemaphore =
      load<::PFN_vkDestroySemaphore>("vkDestroySemaphore");
    ::PFN_vkCreateEvent      vkCreateEvent     = load<::PFN_vkCreateEvent>("vkCreateEvent");
    ::PFN_vkDestroyEvent     vkDestroyEvent    = load<::PFN_vkDestroyEvent>("vkDestroyEvent");
    ::PFN_vkGetEventStatus   vkGetEventStatus  = load<::PFN_vkGetEventStatus>("vkGetEventStatus");
    ::PFN_vkSetEvent         vkSetEvent        = load<::PFN_vkSetEvent>("vkSetEvent");
    ::PFN_vkResetEvent       vkResetEvent      = load<::PFN_vkResetEvent>("vkResetEvent");
    ::PFN_vkCreateQueryPool  vkCreateQueryPool = load<::PFN_vkCreateQueryPool>("vkCreateQueryPool");
    ::PFN_vkDestroyQueryPool vkDestroyQueryPool =
      load<::PFN_vkDestroyQueryPool>("vkDestroyQueryPool");
    ::PFN_vkGetQueryPoolResults vkGetQueryPoolResults =
      load<::PFN_vkGetQueryPoolResults>("vkGetQueryPoolResults");
    ::PFN_vkCreateBuffer     vkCreateBuffer  = load<::PFN_vkCreateBuffer>("vkCreateBuffer");
    ::PFN_vkDestroyBuffer    vkDestroyBuffer = load<::PFN_vkDestroyBuffer>("vkDestroyBuffer");
    ::PFN_vkCreateBufferView vkCreateBufferView =
      load<::PFN_vkCreateBufferView>("vkCreateBufferView");
    ::PFN_vkDestroyBufferView vkDestroyBufferView =
      load<::PFN_vkDestroyBufferView>("vkDestroyBufferView");
    ::PFN_vkCreateImage               vkCreateImage  = load<::PFN_vkCreateImage>("vkCreateImage");
    ::PFN_vkDestroyImage              vkDestroyImage = load<::PFN_vkDestroyImage>("vkDestroyImage");
    ::PFN_vkGetImageSubresourceLayout vkGetImageSubresourceLayout =
      load<::PFN_vkGetImageSubresourceLayout>("vkGetImageSubresourceLayout");
    ::PFN_vkCreateImageView  vkCreateImageView = load<::PFN_vkCreateImageView>("vkCreateImageView");
    ::PFN_vkDestroyImageView vkDestroyImageView =
      load<::PFN_vkDestroyImageView>("vkDestroyImageView");
    ::PFN_vkCreateShaderModule vkCreateShaderModule =
      load<::PFN_vkCreateShaderModule>("vkCreateShaderModule");
    ::PFN_vkDestroyShaderModule vkDestroyShaderModule =
      load<::PFN_vkDestroyShaderModule>("vkDestroyShaderModule");
    ::PFN_vkCreatePipelineCache vkCreatePipelineCache =
      load<::PFN_vkCreatePipelineCache>("vkCreatePipelineCache");
    ::PFN_vkDestroyPipelineCache vkDestroyPipelineCache =
      load<::PFN_vkDestroyPipelineCache>("vkDestroyPipelineCache");
    ::PFN_vkGetPipelineCacheData vkGetPipelineCacheData =
      load<::PFN_vkGetPipelineCacheData>("vkGetPipelineCacheData");
    ::PFN_vkMergePipelineCaches vkMergePipelineCaches =
      load<::PFN_vkMergePipelineCaches>("vkMergePipelineCaches");
    ::PFN_vkCreateGraphicsPipelines vkCreateGraphicsPipelines =
      load<::PFN_vkCreateGraphicsPipelines>("vkCreateGraphicsPipelines");
    ::PFN_vkCreateComputePipelines vkCreateComputePipelines =
      load<::PFN_vkCreateComputePipelines>("vkCreateComputePipelines");
    ::PFN_vkDestroyPipeline vkDestroyPipeline = load<::PFN_vkDestroyPipeline>("vkDestroyPipeline");
    ::PFN_vkCreatePipelineLayout vkCreatePipelineLayout =
      load<::PFN_vkCreatePipelineLayout>("vkCreatePipelineLayout");
    ::PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout =
      load<::PFN_vkDestroyPipelineLayout>("vkDestroyPipelineLayout");
    ::PFN_vkCreateSampler  vkCreateSampler  = load<::PFN_vkCreateSampler>("vkCreateSampler");
    ::PFN_vkDestroySampler vkDestroySampler = load<::PFN_vkDestroySampler>("vkDestroySampler");
    ::PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout =
      load<::PFN_vkCreateDescriptorSetLayout>("vkCreateDescriptorSetLayout");
    ::PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout =
      load<::PFN_vkDestroyDescriptorSetLayout>("vkDestroyDescriptorSetLayout");
    ::PFN_vkCreateDescriptorPool vkCreateDescriptorPool =
      load<::PFN_vkCreateDescriptorPool>("vkCreateDescriptorPool");
    ::PFN_vkDestroyDescriptorPool vkDestroyDescriptorPool =
      load<::PFN_vkDestroyDescriptorPool>("vkDestroyDescriptorPool");
    ::PFN_vkResetDescriptorPool vkResetDescriptorPool =
      load<::PFN_vkResetDescriptorPool>("vkResetDescriptorPool");
    ::PFN_vkAllocateDescriptorSets vkAllocateDescriptorSets =
      load<::PFN_vkAllocateDescriptorSets>("vkAllocateDescriptorSets");
    ::PFN_vkFreeDescriptorSets vkFreeDescriptorSets =
      load<::PFN_vkFreeDescriptorSets>("vkFreeDescriptorSets");
    ::PFN_vkUpdateDescriptorSets vkUpdateDescriptorSets =
      load<::PFN_vkUpdateDescriptorSets>("vkUpdateDescriptorSets");
    ::PFN_vkCreateFramebuffer vkCreateFramebuffer =
      load<::PFN_vkCreateFramebuffer>("vkCreateFramebuffer");
    ::PFN_vkDestroyFramebuffer vkDestroyFramebuffer =
      load<::PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer");
    ::PFN_vkCreateRenderPass vkCreateRenderPass =
      load<::PFN_vkCreateRenderPass>("vkCreateRenderPass");
    ::PFN_vkCreateRenderPass2 vkCreateRenderPass2 =
      load<::PFN_vkCreateRenderPass2>("vkCreateRenderPass2");
    ::PFN_vkDestroyRenderPass vkDestroyRenderPass =
      load<::PFN_vkDestroyRenderPass>("vkDestroyRenderPass");
    ::PFN_vkGetRenderAreaGranularity vkGetRenderAreaGranularity =
      load<::PFN_vkGetRenderAreaGranularity>("vkGetRenderAreaGranularity");
    ::PFN_vkCreateCommandPool vkCreateCommandPool =
      load<::PFN_vkCreateCommandPool>("vkCreateCommandPool");
    ::PFN_vkDestroyCommandPool vkDestroyCommandPool =
      load<::PFN_vkDestroyCommandPool>("vkDestroyCommandPool");
    ::PFN_vkResetCommandPool vkResetCommandPool =
      load<::PFN_vkResetCommandPool>("vkResetCommandPool");
    ::PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers =
      load<::PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers");
    ::PFN_vkFreeCommandBuffers vkFreeCommandBuffers =
      load<::PFN_vkFreeCommandBuffers>("vkFreeCommandBuffers");
    ::PFN_vkBeginCommandBuffer vkBeginCommandBuffer =
      load<::PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer");
    ::PFN_vkEndCommandBuffer vkEndCommandBuffer =
      load<::PFN_vkEndCommandBuffer>("vkEndCommandBuffer");
    ::PFN_vkResetCommandBuffer vkResetCommandBuffer =
      load<::PFN_vkResetCommandBuffer>("vkResetCommandBuffer");
    ::PFN_vkCreateDescriptorUpdateTemplate vkCreateDescriptorUpdateTemplate =
      load<::PFN_vkCreateDescriptorUpdateTemplate>("vkCreateDescriptorUpdateTemplate");
    ::PFN_vkDestroyDescriptorUpdateTemplate vkDestroyDescriptorUpdateTemplate =
      load<::PFN_vkDestroyDescriptorUpdateTemplate>("vkDestroyDescriptorUpdateTemplate");
    ::PFN_vkUpdateDescriptorSetWithTemplate vkUpdateDescriptorSetWithTemplate =
      load<::PFN_vkUpdateDescriptorSetWithTemplate>("vkUpdateDescriptorSetWithTemplate");
    ::PFN_vkResetQueryPool vkResetQueryPool = load<::PFN_vkResetQueryPool>("vkResetQueryPool");
    ::PFN_vkGetBufferDeviceAddress vkGetBufferDeviceAddress =
      load<::PFN_vkGetBufferDeviceAddress>("vkGetBufferDeviceAddress");
    ::PFN_vkGetSemaphoreCounterValue vkGetSemaphoreCounterValue =
      load<::PFN_vkGetSemaphoreCounterValue>("vkGetSemaphoreCounterValue");
    ::PFN_vkSignalSemaphore vkSignalSemaphore = load<::PFN_vkSignalSemaphore>("vkSignalSemaphore");
    ::PFN_vkWaitSemaphores  vkWaitSemaphores  = load<::PFN_vkWaitSemaphores>("vkWaitSemaphores");
    ::PFN_vkCmdBindPipeline vkCmdBindPipeline = load<::PFN_vkCmdBindPipeline>("vkCmdBindPipeline");
    ::PFN_vkCmdSetViewport  vkCmdSetViewport  = load<::PFN_vkCmdSetViewport>("vkCmdSetViewport");
    ::PFN_vkCmdSetScissor   vkCmdSetScissor   = load<::PFN_vkCmdSetScissor>("vkCmdSetScissor");
    ::PFN_vkCmdSetLineWidth vkCmdSetLineWidth = load<::PFN_vkCmdSetLineWidth>("vkCmdSetLineWidth");
    ::PFN_vkCmdSetDepthBias vkCmdSetDepthBias = load<::PFN_vkCmdSetDepthBias>("vkCmdSetDepthBias");
    ::PFN_vkCmdSetDepthBias2EXT vkCmdSetDepthBias2EXT =
      load<::PFN_vkCmdSetDepthBias2EXT>("vkCmdSetDepthBias2EXT");
    ::PFN_vkCmdSetBlendConstants vkCmdSetBlendConstants =
      load<::PFN_vkCmdSetBlendConstants>("vkCmdSetBlendConstants");
    ::PFN_vkCmdSetDepthBounds vkCmdSetDepthBounds =
      load<::PFN_vkCmdSetDepthBounds>("vkCmdSetDepthBounds");
    ::PFN_vkCmdSetStencilCompareMask vkCmdSetStencilCompareMask =
      load<::PFN_vkCmdSetStencilCompareMask>("vkCmdSetStencilCompareMask");
    ::PFN_vkCmdSetStencilWriteMask vkCmdSetStencilWriteMask =
      load<::PFN_vkCmdSetStencilWriteMask>("vkCmdSetStencilWriteMask");
    ::PFN_vkCmdSetStencilReference vkCmdSetStencilReference =
      load<::PFN_vkCmdSetStencilReference>("vkCmdSetStencilReference");
    ::PFN_vkCmdBindVertexBuffers2 vkCmdBindVertexBuffers2 =
      load<::PFN_vkCmdBindVertexBuffers2>("vkCmdBindVertexBuffers2");
    ::PFN_vkCmdSetCullMode vkCmdSetCullMode = load<::PFN_vkCmdSetCullMode>("vkCmdSetCullMode");
    ::PFN_vkCmdSetDepthBoundsTestEnable vkCmdSetDepthBoundsTestEnable =
      load<::PFN_vkCmdSetDepthBoundsTestEnable>("vkCmdSetDepthBoundsTestEnable");
    ::PFN_vkCmdSetDepthCompareOp vkCmdSetDepthCompareOp =
      load<::PFN_vkCmdSetDepthCompareOp>("vkCmdSetDepthCompareOp");
    ::PFN_vkCmdSetDepthTestEnable vkCmdSetDepthTestEnable =
      load<::PFN_vkCmdSetDepthTestEnable>("vkCmdSetDepthTestEnable");
    ::PFN_vkCmdSetDepthWriteEnable vkCmdSetDepthWriteEnable =
      load<::PFN_vkCmdSetDepthWriteEnable>("vkCmdSetDepthWriteEnable");
    ::PFN_vkCmdSetFrontFace vkCmdSetFrontFace = load<::PFN_vkCmdSetFrontFace>("vkCmdSetFrontFace");
    ::PFN_vkCmdSetPrimitiveTopology vkCmdSetPrimitiveTopology =
      load<::PFN_vkCmdSetPrimitiveTopology>("vkCmdSetPrimitiveTopology");
    ::PFN_vkCmdSetScissorWithCount vkCmdSetScissorWithCount =
      load<::PFN_vkCmdSetScissorWithCount>("vkCmdSetScissorWithCount");
    ::PFN_vkCmdSetStencilOp vkCmdSetStencilOp = load<::PFN_vkCmdSetStencilOp>("vkCmdSetStencilOp");
    ::PFN_vkCmdSetStencilTestEnable vkCmdSetStencilTestEnable =
      load<::PFN_vkCmdSetStencilTestEnable>("vkCmdSetStencilTestEnable");
    ::PFN_vkCmdSetViewportWithCount vkCmdSetViewportWithCount =
      load<::PFN_vkCmdSetViewportWithCount>("vkCmdSetViewportWithCount");
    ::PFN_vkCmdSetRasterizerDiscardEnable vkCmdSetRasterizerDiscardEnable =
      load<::PFN_vkCmdSetRasterizerDiscardEnable>("vkCmdSetRasterizerDiscardEnable");
    ::PFN_vkCmdSetDepthBiasEnable vkCmdSetDepthBiasEnable =
      load<::PFN_vkCmdSetDepthBiasEnable>("vkCmdSetDepthBiasEnable");
    ::PFN_vkCmdSetPrimitiveRestartEnable vkCmdSetPrimitiveRestartEnable =
      load<::PFN_vkCmdSetPrimitiveRestartEnable>("vkCmdSetPrimitiveRestartEnable");
    ::PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets =
      load<::PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets");
    ::PFN_vkCmdBindIndexBuffer vkCmdBindIndexBuffer =
      load<::PFN_vkCmdBindIndexBuffer>("vkCmdBindIndexBuffer");
    ::PFN_vkCmdBindVertexBuffers vkCmdBindVertexBuffers =
      load<::PFN_vkCmdBindVertexBuffers>("vkCmdBindVertexBuffers");
    ::PFN_vkCmdDraw         vkCmdDraw         = load<::PFN_vkCmdDraw>("vkCmdDraw");
    ::PFN_vkCmdDrawIndexed  vkCmdDrawIndexed  = load<::PFN_vkCmdDrawIndexed>("vkCmdDrawIndexed");
    ::PFN_vkCmdDrawIndirect vkCmdDrawIndirect = load<::PFN_vkCmdDrawIndirect>("vkCmdDrawIndirect");
    ::PFN_vkCmdDrawIndirectCount vkCmdDrawIndirectCount =
      load<::PFN_vkCmdDrawIndirectCount>("vkCmdDrawIndirectCount");
    ::PFN_vkCmdDrawIndexedIndirect vkCmdDrawIndexedIndirect =
      load<::PFN_vkCmdDrawIndexedIndirect>("vkCmdDrawIndexedIndirect");
    ::PFN_vkCmdDrawIndexedIndirectCount vkCmdDrawIndexedIndirectCount =
      load<::PFN_vkCmdDrawIndexedIndirectCount>("vkCmdDrawIndexedIndirectCount");
    ::PFN_vkCmdDispatch         vkCmdDispatch = load<::PFN_vkCmdDispatch>("vkCmdDispatch");
    ::PFN_vkCmdDispatchIndirect vkCmdDispatchIndirect =
      load<::PFN_vkCmdDispatchIndirect>("vkCmdDispatchIndirect");
    ::PFN_vkCmdCopyBuffer  vkCmdCopyBuffer  = load<::PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer");
    ::PFN_vkCmdCopyBuffer2 vkCmdCopyBuffer2 = load<::PFN_vkCmdCopyBuffer2>("vkCmdCopyBuffer2");
    ::PFN_vkCmdCopyImage   vkCmdCopyImage   = load<::PFN_vkCmdCopyImage>("vkCmdCopyImage");
    ::PFN_vkCmdCopyImage2  vkCmdCopyImage2  = load<::PFN_vkCmdCopyImage2>("vkCmdCopyImage2");
    ::PFN_vkCmdBlitImage   vkCmdBlitImage   = load<::PFN_vkCmdBlitImage>("vkCmdBlitImage");
    ::PFN_vkCmdBlitImage2  vkCmdBlitImage2  = load<::PFN_vkCmdBlitImage2>("vkCmdBlitImage2");
    ::PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage =
      load<::PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage");
    ::PFN_vkCmdCopyBufferToImage2 vkCmdCopyBufferToImage2 =
      load<::PFN_vkCmdCopyBufferToImage2>("vkCmdCopyBufferToImage2");
    ::PFN_vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer =
      load<::PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer");
    ::PFN_vkCmdCopyImageToBuffer2 vkCmdCopyImageToBuffer2 =
      load<::PFN_vkCmdCopyImageToBuffer2>("vkCmdCopyImageToBuffer2");
    ::PFN_vkCmdUpdateBuffer vkCmdUpdateBuffer = load<::PFN_vkCmdUpdateBuffer>("vkCmdUpdateBuffer");
    ::PFN_vkCmdFillBuffer   vkCmdFillBuffer   = load<::PFN_vkCmdFillBuffer>("vkCmdFillBuffer");
    ::PFN_vkCmdClearColorImage vkCmdClearColorImage =
      load<::PFN_vkCmdClearColorImage>("vkCmdClearColorImage");
    ::PFN_vkCmdClearDepthStencilImage vkCmdClearDepthStencilImage =
      load<::PFN_vkCmdClearDepthStencilImage>("vkCmdClearDepthStencilImage");
    ::PFN_vkCmdClearAttachments vkCmdClearAttachments =
      load<::PFN_vkCmdClearAttachments>("vkCmdClearAttachments");
    ::PFN_vkCmdResolveImage  vkCmdResolveImage = load<::PFN_vkCmdResolveImage>("vkCmdResolveImage");
    ::PFN_vkCmdResolveImage2 vkCmdResolveImage2 =
      load<::PFN_vkCmdResolveImage2>("vkCmdResolveImage2");
    ::PFN_vkCmdSetEvent        vkCmdSetEvent    = load<::PFN_vkCmdSetEvent>("vkCmdSetEvent");
    ::PFN_vkCmdSetEvent2       vkCmdSetEvent2   = load<::PFN_vkCmdSetEvent2>("vkCmdSetEvent2");
    ::PFN_vkCmdResetEvent      vkCmdResetEvent  = load<::PFN_vkCmdResetEvent>("vkCmdResetEvent");
    ::PFN_vkCmdResetEvent2     vkCmdResetEvent2 = load<::PFN_vkCmdResetEvent2>("vkCmdResetEvent2");
    ::PFN_vkCmdWaitEvents      vkCmdWaitEvents  = load<::PFN_vkCmdWaitEvents>("vkCmdWaitEvents");
    ::PFN_vkCmdWaitEvents2     vkCmdWaitEvents2 = load<::PFN_vkCmdWaitEvents2>("vkCmdWaitEvents2");
    ::PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier =
      load<::PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    ::PFN_vkCmdPipelineBarrier2 vkCmdPipelineBarrier2 =
      load<::PFN_vkCmdPipelineBarrier2>("vkCmdPipelineBarrier2");
    ::PFN_vkCmdBeginQuery     vkCmdBeginQuery = load<::PFN_vkCmdBeginQuery>("vkCmdBeginQuery");
    ::PFN_vkCmdEndQuery       vkCmdEndQuery   = load<::PFN_vkCmdEndQuery>("vkCmdEndQuery");
    ::PFN_vkCmdResetQueryPool vkCmdResetQueryPool =
      load<::PFN_vkCmdResetQueryPool>("vkCmdResetQueryPool");
    ::PFN_vkCmdWriteTimestamp vkCmdWriteTimestamp =
      load<::PFN_vkCmdWriteTimestamp>("vkCmdWriteTimestamp");
    ::PFN_vkCmdWriteTimestamp2 vkCmdWriteTimestamp2 =
      load<::PFN_vkCmdWriteTimestamp2>("vkCmdWriteTimestamp2");
    ::PFN_vkCmdCopyQueryPoolResults vkCmdCopyQueryPoolResults =
      load<::PFN_vkCmdCopyQueryPoolResults>("vkCmdCopyQueryPoolResults");
    ::PFN_vkCmdPushConstants vkCmdPushConstants =
      load<::PFN_vkCmdPushConstants>("vkCmdPushConstants");
    ::PFN_vkCmdBeginRenderPass vkCmdBeginRenderPass =
      load<::PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass");
    ::PFN_vkCmdBeginRenderPass2 vkCmdBeginRenderPass2 =
      load<::PFN_vkCmdBeginRenderPass2>("vkCmdBeginRenderPass2");
    ::PFN_vkCmdNextSubpass   vkCmdNextSubpass  = load<::PFN_vkCmdNextSubpass>("vkCmdNextSubpass");
    ::PFN_vkCmdNextSubpass2  vkCmdNextSubpass2 = load<::PFN_vkCmdNextSubpass2>("vkCmdNextSubpass2");
    ::PFN_vkCmdEndRenderPass vkCmdEndRenderPass =
      load<::PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass");
    ::PFN_vkCmdEndRenderPass2 vkCmdEndRenderPass2 =
      load<::PFN_vkCmdEndRenderPass2>("vkCmdEndRenderPass2");
    ::PFN_vkCmdBeginRendering vkCmdBeginRendering =
      load<::PFN_vkCmdBeginRendering>("vkCmdBeginRendering");
    ::PFN_vkCmdEndRendering vkCmdEndRendering = load<::PFN_vkCmdEndRendering>("vkCmdEndRendering");
    ::PFN_vkCmdExecuteCommands vkCmdExecuteCommands =
      load<::PFN_vkCmdExecuteCommands>("vkCmdExecuteCommands");

    // VK_KHR_swapchain
    ::PFN_vkCreateSwapchainKHR vkCreateSwapchainKHR =
      load<::PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR");
    ::PFN_vkDestroySwapchainKHR vkDestroySwapchainKHR =
      load<::PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR");
    ::PFN_vkGetSwapchainImagesKHR vkGetSwapchainImagesKHR =
      load<::PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR");
    ::PFN_vkAcquireNextImageKHR vkAcquireNextImageKHR =
      load<::PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR");
    ::PFN_vkQueuePresentKHR vkQueuePresentKHR = load<::PFN_vkQueuePresentKHR>("vkQueuePresentKHR");

    // VK_EXT_conditional_rendering
    ::PFN_vkCmdBeginConditionalRenderingEXT vkCmdBeginConditionalRenderingEXT =
      load<::PFN_vkCmdBeginConditionalRenderingEXT>("vkCmdBeginConditionalRenderingEXT");
    ::PFN_vkCmdEndConditionalRenderingEXT vkCmdEndConditionalRenderingEXT =
      load<::PFN_vkCmdEndConditionalRenderingEXT>("vkCmdEndConditionalRenderingEXT");

    // VK_EXT_descriptor_buffer
    ::PFN_vkGetDescriptorSetLayoutSizeEXT vkGetDescriptorSetLayoutSizeEXT =
      load<::PFN_vkGetDescriptorSetLayoutSizeEXT>("vkGetDescriptorSetLayoutSizeEXT");
    ::PFN_vkGetDescriptorSetLayoutBindingOffsetEXT vkGetDescriptorSetLayoutBindingOffsetEXT =
      load<::PFN_vkGetDescriptorSetLayoutBindingOffsetEXT>(
        "vkGetDescriptorSetLayoutBindingOffsetEXT");
    ::PFN_vkGetDescriptorEXT vkGetDescriptorEXT =
      load<::PFN_vkGetDescriptorEXT>("vkGetDescriptorEXT");
    ::PFN_vkCmdBindDescriptorBuffersEXT vkCmdBindDescriptorBuffersEXT =
      load<::PFN_vkCmdBindDescriptorBuffersEXT>("vkCmdBindDescriptorBuffersEXT");
    ::PFN_vkCmdSetDescriptorBufferOffsetsEXT vkCmdSetDescriptorBufferOffsetsEXT =
      load<::PFN_vkCmdSetDescriptorBufferOffsetsEXT>("vkCmdSetDescriptorBufferOffsetsEXT");
    ::PFN_vkCmdBindDescriptorBufferEmbeddedSamplersEXT
                                                    vkCmdBindDescriptorBufferEmbeddedSamplersEXT =
                                                      load<::PFN_vkCmdBindDescriptorBufferEmbeddedSamplersEXT>(
                                                        "vkCmdBindDescriptorBufferEmbeddedSamplersEXT");
    ::PFN_vkGetBufferOpaqueCaptureDescriptorDataEXT vkGetBufferOpaqueCaptureDescriptorDataEXT =
      load<::PFN_vkGetBufferOpaqueCaptureDescriptorDataEXT>(
        "vkGetBufferOpaqueCaptureDescriptorDataEXT");
    ::PFN_vkGetImageOpaqueCaptureDescriptorDataEXT vkGetImageOpaqueCaptureDescriptorDataEXT =
      load<::PFN_vkGetImageOpaqueCaptureDescriptorDataEXT>(
        "vkGetImageOpaqueCaptureDescriptorDataEXT");
    ::PFN_vkGetImageViewOpaqueCaptureDescriptorDataEXT
                                                     vkGetImageViewOpaqueCaptureDescriptorDataEXT =
                                                       load<::PFN_vkGetImageViewOpaqueCaptureDescriptorDataEXT>(
                                                         "vkGetImageViewOpaqueCaptureDescriptorDataEXT");
    ::PFN_vkGetSamplerOpaqueCaptureDescriptorDataEXT vkGetSamplerOpaqueCaptureDescriptorDataEXT =
      load<::PFN_vkGetSamplerOpaqueCaptureDescriptorDataEXT>(
        "vkGetSamplerOpaqueCaptureDescriptorDataEXT");
    ::PFN_vkGetAccelerationStructureOpaqueCaptureDescriptorDataEXT
      vkGetAccelerationStructureOpaqueCaptureDescriptorDataEXT =
        load<::PFN_vkGetAccelerationStructureOpaqueCaptureDescriptorDataEXT>(
          "vkGetAccelerationStructureOpaqueCaptureDescriptorDataEXT");

    // VK_EXT_descriptor_heap
    ::PFN_vkWriteSamplerDescriptorsEXT vkWriteSamplerDescriptorsEXT =
      load<::PFN_vkWriteSamplerDescriptorsEXT>("vkWriteSamplerDescriptorsEXT");
    ::PFN_vkWriteResourceDescriptorsEXT vkWriteResourceDescriptorsEXT =
      load<::PFN_vkWriteResourceDescriptorsEXT>("vkWriteResourceDescriptorsEXT");
    ::PFN_vkCmdBindSamplerHeapEXT vkCmdBindSamplerHeapEXT =
      load<::PFN_vkCmdBindSamplerHeapEXT>("vkCmdBindSamplerHeapEXT");
    ::PFN_vkCmdBindResourceHeapEXT vkCmdBindResourceHeapEXT =
      load<::PFN_vkCmdBindResourceHeapEXT>("vkCmdBindResourceHeapEXT");
    ::PFN_vkCmdPushDataEXT vkCmdPushDataEXT = load<::PFN_vkCmdPushDataEXT>("vkCmdPushDataEXT");
    ::PFN_vkGetImageOpaqueCaptureDataEXT vkGetImageOpaqueCaptureDataEXT =
      load<::PFN_vkGetImageOpaqueCaptureDataEXT>("vkGetImageOpaqueCaptureDataEXT");
    ::PFN_vkRegisterCustomBorderColorEXT vkRegisterCustomBorderColorEXT =
      load<::PFN_vkRegisterCustomBorderColorEXT>("vkRegisterCustomBorderColorEXT");
    ::PFN_vkUnregisterCustomBorderColorEXT vkUnregisterCustomBorderColorEXT =
      load<::PFN_vkUnregisterCustomBorderColorEXT>("vkUnregisterCustomBorderColorEXT");

    // VK_EXT_debug_utils
    ::PFN_vkQueueBeginDebugUtilsLabelEXT vkQueueBeginDebugUtilsLabelEXT =
      load<::PFN_vkQueueBeginDebugUtilsLabelEXT>("vkQueueBeginDebugUtilsLabelEXT");
    ::PFN_vkQueueEndDebugUtilsLabelEXT vkQueueEndDebugUtilsLabelEXT =
      load<::PFN_vkQueueEndDebugUtilsLabelEXT>("vkQueueEndDebugUtilsLabelEXT");
    ::PFN_vkQueueInsertDebugUtilsLabelEXT vkQueueInsertDebugUtilsLabelEXT =
      load<::PFN_vkQueueInsertDebugUtilsLabelEXT>("vkQueueInsertDebugUtilsLabelEXT");
    ::PFN_vkSetDebugUtilsObjectNameEXT vkSetDebugUtilsObjectNameEXT =
      load<::PFN_vkSetDebugUtilsObjectNameEXT>("vkSetDebugUtilsObjectNameEXT");
    ::PFN_vkSetDebugUtilsObjectTagEXT vkSetDebugUtilsObjectTagEXT =
      load<::PFN_vkSetDebugUtilsObjectTagEXT>("vkSetDebugUtilsObjectTagEXT");

    // VK_EXT_extended_dynamic_state3
    ::PFN_vkCmdSetTessellationDomainOriginEXT vkCmdSetTessellationDomainOriginEXT =
      load<::PFN_vkCmdSetTessellationDomainOriginEXT>("vkCmdSetTessellationDomainOriginEXT");
    ::PFN_vkCmdSetDepthClampEnableEXT vkCmdSetDepthClampEnableEXT =
      load<::PFN_vkCmdSetDepthClampEnableEXT>("vkCmdSetDepthClampEnableEXT");
    ::PFN_vkCmdSetPolygonModeEXT vkCmdSetPolygonModeEXT =
      load<::PFN_vkCmdSetPolygonModeEXT>("vkCmdSetPolygonModeEXT");
    ::PFN_vkCmdSetRasterizationSamplesEXT vkCmdSetRasterizationSamplesEXT =
      load<::PFN_vkCmdSetRasterizationSamplesEXT>("vkCmdSetRasterizationSamplesEXT");
    ::PFN_vkCmdSetSampleMaskEXT vkCmdSetSampleMaskEXT =
      load<::PFN_vkCmdSetSampleMaskEXT>("vkCmdSetSampleMaskEXT");
    ::PFN_vkCmdSetAlphaToCoverageEnableEXT vkCmdSetAlphaToCoverageEnableEXT =
      load<::PFN_vkCmdSetAlphaToCoverageEnableEXT>("vkCmdSetAlphaToCoverageEnableEXT");
    ::PFN_vkCmdSetAlphaToOneEnableEXT vkCmdSetAlphaToOneEnableEXT =
      load<::PFN_vkCmdSetAlphaToOneEnableEXT>("vkCmdSetAlphaToOneEnableEXT");
    ::PFN_vkCmdSetLogicOpEnableEXT vkCmdSetLogicOpEnableEXT =
      load<::PFN_vkCmdSetLogicOpEnableEXT>("vkCmdSetLogicOpEnableEXT");
    ::PFN_vkCmdSetColorBlendEnableEXT vkCmdSetColorBlendEnableEXT =
      load<::PFN_vkCmdSetColorBlendEnableEXT>("vkCmdSetColorBlendEnableEXT");
    ::PFN_vkCmdSetColorBlendEquationEXT vkCmdSetColorBlendEquationEXT =
      load<::PFN_vkCmdSetColorBlendEquationEXT>("vkCmdSetColorBlendEquationEXT");
    ::PFN_vkCmdSetColorWriteMaskEXT vkCmdSetColorWriteMaskEXT =
      load<::PFN_vkCmdSetColorWriteMaskEXT>("vkCmdSetColorWriteMaskEXT");
    ::PFN_vkCmdSetRasterizationStreamEXT vkCmdSetRasterizationStreamEXT =
      load<::PFN_vkCmdSetRasterizationStreamEXT>("vkCmdSetRasterizationStreamEXT");
    ::PFN_vkCmdSetConservativeRasterizationModeEXT vkCmdSetConservativeRasterizationModeEXT =
      load<::PFN_vkCmdSetConservativeRasterizationModeEXT>(
        "vkCmdSetConservativeRasterizationModeEXT");
    ::PFN_vkCmdSetExtraPrimitiveOverestimationSizeEXT vkCmdSetExtraPrimitiveOverestimationSizeEXT =
      load<::PFN_vkCmdSetExtraPrimitiveOverestimationSizeEXT>(
        "vkCmdSetExtraPrimitiveOverestimationSizeEXT");
    ::PFN_vkCmdSetDepthClipEnableEXT vkCmdSetDepthClipEnableEXT =
      load<::PFN_vkCmdSetDepthClipEnableEXT>("vkCmdSetDepthClipEnableEXT");
    ::PFN_vkCmdSetSampleLocationsEnableEXT vkCmdSetSampleLocationsEnableEXT =
      load<::PFN_vkCmdSetSampleLocationsEnableEXT>("vkCmdSetSampleLocationsEnableEXT");
    ::PFN_vkCmdSetLineRasterizationModeEXT vkCmdSetLineRasterizationModeEXT =
      load<::PFN_vkCmdSetLineRasterizationModeEXT>("vkCmdSetLineRasterizationModeEXT");

    // VK_EXT_full_screen_exclusive
    ::PFN_vkAcquireFullScreenExclusiveModeEXT vkAcquireFullScreenExclusiveModeEXT =
      load<::PFN_vkAcquireFullScreenExclusiveModeEXT>("vkAcquireFullScreenExclusiveModeEXT");
    ::PFN_vkReleaseFullScreenExclusiveModeEXT vkReleaseFullScreenExclusiveModeEXT =
      load<::PFN_vkReleaseFullScreenExclusiveModeEXT>("vkReleaseFullScreenExclusiveModeEXT");
    ::PFN_vkGetDeviceGroupSurfacePresentModes2EXT vkGetDeviceGroupSurfacePresentModes2EXT =
      load<::PFN_vkGetDeviceGroupSurfacePresentModes2EXT>(
        "vkGetDeviceGroupSurfacePresentModes2EXT");

    // VK_EXT_hdr_metadata
    ::PFN_vkSetHdrMetadataEXT vkSetHdrMetadataEXT =
      load<::PFN_vkSetHdrMetadataEXT>("vkSetHdrMetadataEXT");

    // VK_EXT_pageable_device_local_memory
    ::PFN_vkSetDeviceMemoryPriorityEXT vkSetDeviceMemoryPriorityEXT =
      load<::PFN_vkSetDeviceMemoryPriorityEXT>("vkSetDeviceMemoryPriorityEXT");

    // VK_EXT_multi_draw
    ::PFN_vkCmdDrawMultiEXT vkCmdDrawMultiEXT = load<::PFN_vkCmdDrawMultiEXT>("vkCmdDrawMultiEXT");
    ::PFN_vkCmdDrawMultiIndexedEXT vkCmdDrawMultiIndexedEXT =
      load<::PFN_vkCmdDrawMultiIndexedEXT>("vkCmdDrawMultiIndexedEXT");

    // VK_EXT_present_timing
    ::PFN_vkSetSwapchainPresentTimingQueueSizeEXT vkSetSwapchainPresentTimingQueueSizeEXT =
      load<::PFN_vkSetSwapchainPresentTimingQueueSizeEXT>(
        "vkSetSwapchainPresentTimingQueueSizeEXT");
    ::PFN_vkGetSwapchainTimingPropertiesEXT vkGetSwapchainTimingPropertiesEXT =
      load<::PFN_vkGetSwapchainTimingPropertiesEXT>("vkGetSwapchainTimingPropertiesEXT");
    ::PFN_vkGetSwapchainTimeDomainPropertiesEXT vkGetSwapchainTimeDomainPropertiesEXT =
      load<::PFN_vkGetSwapchainTimeDomainPropertiesEXT>("vkGetSwapchainTimeDomainPropertiesEXT");
    ::PFN_vkGetPastPresentationTimingEXT vkGetPastPresentationTimingEXT =
      load<::PFN_vkGetPastPresentationTimingEXT>("vkGetPastPresentationTimingEXT");

    // VK_EXT_sample_locations
    ::PFN_vkCmdSetSampleLocationsEXT vkCmdSetSampleLocationsEXT =
      load<::PFN_vkCmdSetSampleLocationsEXT>("vkCmdSetSampleLocationsEXT");

    // VK_EXT_shader_module_identifier
    ::PFN_vkGetShaderModuleCreateInfoIdentifierEXT vkGetShaderModuleCreateInfoIdentifierEXT =
      load<::PFN_vkGetShaderModuleCreateInfoIdentifierEXT>(
        "vkGetShaderModuleCreateInfoIdentifierEXT");
    ::PFN_vkGetShaderModuleIdentifierEXT vkGetShaderModuleIdentifierEXT =
      load<::PFN_vkGetShaderModuleIdentifierEXT>("vkGetShaderModuleIdentifierEXT");

    // VK_EXT_transform_feedback
    ::PFN_vkCmdBindTransformFeedbackBuffersEXT vkCmdBindTransformFeedbackBuffersEXT =
      load<::PFN_vkCmdBindTransformFeedbackBuffersEXT>("vkCmdBindTransformFeedbackBuffersEXT");
    ::PFN_vkCmdBeginTransformFeedbackEXT vkCmdBeginTransformFeedbackEXT =
      load<::PFN_vkCmdBeginTransformFeedbackEXT>("vkCmdBeginTransformFeedbackEXT");
    ::PFN_vkCmdEndTransformFeedbackEXT vkCmdEndTransformFeedbackEXT =
      load<::PFN_vkCmdEndTransformFeedbackEXT>("vkCmdEndTransformFeedbackEXT");
    ::PFN_vkCmdDrawIndirectByteCountEXT vkCmdDrawIndirectByteCountEXT =
      load<::PFN_vkCmdDrawIndirectByteCountEXT>("vkCmdDrawIndirectByteCountEXT");
    ::PFN_vkCmdBeginQueryIndexedEXT vkCmdBeginQueryIndexedEXT =
      load<::PFN_vkCmdBeginQueryIndexedEXT>("vkCmdBeginQueryIndexedEXT");
    ::PFN_vkCmdEndQueryIndexedEXT vkCmdEndQueryIndexedEXT =
      load<::PFN_vkCmdEndQueryIndexedEXT>("vkCmdEndQueryIndexedEXT");

    // VK_NVX_image_view_handle
    ::PFN_vkGetImageViewHandleNVX vkGetImageViewHandleNVX =
      load<::PFN_vkGetImageViewHandleNVX>("vkGetImageViewHandleNVX");
    ::PFN_vkGetImageViewAddressNVX vkGetImageViewAddressNVX =
      load<::PFN_vkGetImageViewAddressNVX>("vkGetImageViewAddressNVX");

    // VK_NVX_binary_import
    ::PFN_vkCreateCuModuleNVX vkCreateCuModuleNVX =
      load<::PFN_vkCreateCuModuleNVX>("vkCreateCuModuleNVX");
    ::PFN_vkCreateCuFunctionNVX vkCreateCuFunctionNVX =
      load<::PFN_vkCreateCuFunctionNVX>("vkCreateCuFunctionNVX");
    ::PFN_vkDestroyCuModuleNVX vkDestroyCuModuleNVX =
      load<::PFN_vkDestroyCuModuleNVX>("vkDestroyCuModuleNVX");
    ::PFN_vkDestroyCuFunctionNVX vkDestroyCuFunctionNVX =
      load<::PFN_vkDestroyCuFunctionNVX>("vkDestroyCuFunctionNVX");
    ::PFN_vkCmdCuLaunchKernelNVX vkCmdCuLaunchKernelNVX =
      load<::PFN_vkCmdCuLaunchKernelNVX>("vkCmdCuLaunchKernelNVX");

    // VK_KHR_calibrated_timestamps
    ::PFN_vkGetCalibratedTimestampsKHR vkGetCalibratedTimestampsKHR =
      load<::PFN_vkGetCalibratedTimestampsKHR>("vkGetCalibratedTimestampsKHR");

    // VK_KHR_external_memory_win32
    ::PFN_vkGetMemoryWin32HandleKHR vkGetMemoryWin32HandleKHR =
      load<::PFN_vkGetMemoryWin32HandleKHR>("vkGetMemoryWin32HandleKHR");
    ::PFN_vkGetMemoryWin32HandlePropertiesKHR vkGetMemoryWin32HandlePropertiesKHR =
      load<::PFN_vkGetMemoryWin32HandlePropertiesKHR>("vkGetMemoryWin32HandlePropertiesKHR");

    // VK_KHR_external_semaphore_win32
    ::PFN_vkGetSemaphoreWin32HandleKHR vkGetSemaphoreWin32HandleKHR =
      load<::PFN_vkGetSemaphoreWin32HandleKHR>("vkGetSemaphoreWin32HandleKHR");
    ::PFN_vkImportSemaphoreWin32HandleKHR vkImportSemaphoreWin32HandleKHR =
      load<::PFN_vkImportSemaphoreWin32HandleKHR>("vkImportSemaphoreWin32HandleKHR");

    // VK_KHR_maintenance5
    ::PFN_vkCmdBindIndexBuffer2KHR vkCmdBindIndexBuffer2KHR =
      load<::PFN_vkCmdBindIndexBuffer2KHR>("vkCmdBindIndexBuffer2KHR");
    ::PFN_vkGetRenderingAreaGranularityKHR vkGetRenderingAreaGranularityKHR =
      load<::PFN_vkGetRenderingAreaGranularityKHR>("vkGetRenderingAreaGranularityKHR");
    ::PFN_vkGetDeviceImageSubresourceLayoutKHR vkGetDeviceImageSubresourceLayoutKHR =
      load<::PFN_vkGetDeviceImageSubresourceLayoutKHR>("vkGetDeviceImageSubresourceLayoutKHR");
    ::PFN_vkGetImageSubresourceLayout2KHR vkGetImageSubresourceLayout2KHR =
      load<::PFN_vkGetImageSubresourceLayout2KHR>("vkGetImageSubresourceLayout2KHR");

    // VK_KHR_maintenance6
    ::PFN_vkCmdBindDescriptorSets2KHR vkCmdBindDescriptorSets2KHR =
      load<::PFN_vkCmdBindDescriptorSets2KHR>("vkCmdBindDescriptorSets2KHR");
    ::PFN_vkCmdPushConstants2KHR vkCmdPushConstants2KHR =
      load<::PFN_vkCmdPushConstants2KHR>("vkCmdPushConstants2KHR");
    ::PFN_vkCmdPushDescriptorSet2KHR vkCmdPushDescriptorSet2KHR =
      load<::PFN_vkCmdPushDescriptorSet2KHR>("vkCmdPushDescriptorSet2KHR");
    ::PFN_vkCmdPushDescriptorSetWithTemplate2KHR vkCmdPushDescriptorSetWithTemplate2KHR =
      load<::PFN_vkCmdPushDescriptorSetWithTemplate2KHR>("vkCmdPushDescriptorSetWithTemplate2KHR");
    ::PFN_vkCmdSetDescriptorBufferOffsets2EXT vkCmdSetDescriptorBufferOffsets2EXT =
      load<::PFN_vkCmdSetDescriptorBufferOffsets2EXT>("vkCmdSetDescriptorBufferOffsets2EXT");
    ::PFN_vkCmdBindDescriptorBufferEmbeddedSamplers2EXT
      vkCmdBindDescriptorBufferEmbeddedSamplers2EXT =
        load<::PFN_vkCmdBindDescriptorBufferEmbeddedSamplers2EXT>(
          "vkCmdBindDescriptorBufferEmbeddedSamplers2EXT");

    // VK_KHR_present_wait
    ::PFN_vkWaitForPresentKHR vkWaitForPresentKHR =
      load<::PFN_vkWaitForPresentKHR>("vkWaitForPresentKHR");

    // VK_KHR_present_wait2
    ::PFN_vkWaitForPresent2KHR vkWaitForPresent2KHR =
      load<::PFN_vkWaitForPresent2KHR>("vkWaitForPresent2KHR");

    // VK_KHR_win32_keyed_mutex

    // VK_KHR_device_fault
    ::PFN_vkGetDeviceFaultReportsKHR vkGetDeviceFaultReportsKHR =
      load<::PFN_vkGetDeviceFaultReportsKHR>("vkGetDeviceFaultReportsKHR");
    ::PFN_vkGetDeviceFaultDebugInfoKHR vkGetDeviceFaultDebugInfoKHR =
      load<::PFN_vkGetDeviceFaultDebugInfoKHR>("vkGetDeviceFaultDebugInfoKHR");

    // VK_AMD_buffer_marker
    ::PFN_vkCmdWriteBufferMarkerAMD vkCmdWriteBufferMarkerAMD =
      load<::PFN_vkCmdWriteBufferMarkerAMD>("vkCmdWriteBufferMarkerAMD");
    ::PFN_vkCmdWriteBufferMarker2AMD vkCmdWriteBufferMarker2AMD =
      load<::PFN_vkCmdWriteBufferMarker2AMD>("vkCmdWriteBufferMarker2AMD");

    // VK_NV_device_diagnostic_checkpoints
    ::PFN_vkCmdSetCheckpointNV vkCmdSetCheckpointNV =
      load<::PFN_vkCmdSetCheckpointNV>("vkCmdSetCheckpointNV");
    ::PFN_vkGetQueueCheckpointDataNV vkGetQueueCheckpointDataNV =
      load<::PFN_vkGetQueueCheckpointDataNV>("vkGetQueueCheckpointDataNV");
    ::PFN_vkGetQueueCheckpointData2NV vkGetQueueCheckpointData2NV =
      load<::PFN_vkGetQueueCheckpointData2NV>("vkGetQueueCheckpointData2NV");

    // VK_NV_low_latency2
    ::PFN_vkSetLatencySleepModeNV vkSetLatencySleepModeNV =
      load<::PFN_vkSetLatencySleepModeNV>("vkSetLatencySleepModeNV");
    ::PFN_vkLatencySleepNV     vkLatencySleepNV = load<::PFN_vkLatencySleepNV>("vkLatencySleepNV");
    ::PFN_vkSetLatencyMarkerNV vkSetLatencyMarkerNV =
      load<::PFN_vkSetLatencyMarkerNV>("vkSetLatencyMarkerNV");
    ::PFN_vkGetLatencyTimingsNV vkGetLatencyTimingsNV =
      load<::PFN_vkGetLatencyTimingsNV>("vkGetLatencyTimingsNV");
    ::PFN_vkQueueNotifyOutOfBandNV vkQueueNotifyOutOfBandNV =
      load<::PFN_vkQueueNotifyOutOfBandNV>("vkQueueNotifyOutOfBandNV");
};

} // namespace vk

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_VULKAN_LOADER_HXX
