/// @file instance.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The Vulkan instance and its adapters
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_INSTANCE_HXX
#define SWVK_SWTOR_VK_INSTANCE_HXX

#include <core/config>
#include <core/flags>

#include <array>
#include <optional>
#include <vector>

#include <config/config.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/ngx_library.hxx>
#include <swtor-vk/options.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Vulkan version the backend requires
inline constexpr uint32t kVulkanApiVersionMajor = 1U;
inline constexpr uint32t kVulkanApiVersionMinor = 3U;
inline constexpr uint32t kVulkanApiVersion      = VK_API_VERSION_1_3;

/// @brief Instance extensions the backend knows about
///
/// The spec version of an entry is 0 while the extension is not supported or not enabled.
struct SwvkInstanceExtensionInfo {
    VkExtensionProperties extDebugUtils = vk::makeExtension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    VkExtensionProperties extSurfaceMaintenance1 =
      vk::makeExtension(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
    VkExtensionProperties extSwapchainColorSpace =
      vk::makeExtension(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    /// Only for NVIDIA's NGX, which needs it by name although it is a part of Vulkan 1.1
    VkExtensionProperties khrGetPhysicalDeviceProperties2 =
      vk::makeExtension(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    VkExtensionProperties khrGetSurfaceCapabilities2 =
      vk::makeExtension(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    VkExtensionProperties khrSurface = vk::makeExtension(VK_KHR_SURFACE_EXTENSION_NAME);
    VkExtensionProperties khrSurfaceMaintenance1 =
      vk::makeExtension(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
};

/// @brief Number of entries in @ref SwvkInstanceExtensionInfo
inline constexpr usize kInstanceExtensionCount = 7U;

/// @brief Debug flags, selected with the environment variable @c SWVK_DEBUG
enum class SwvkDebugFlag : uint8t {
  kValidation = 1U << 0U, ///< Validation layers and a debug messenger
  kCapture    = 1U << 1U, ///< Debug utils for capture tools
  kMarkers    = 1U << 2U, ///< Debug markers in command buffers
  kHang       = 1U << 3U, ///< Device fault and checkpoint extensions
};

using SwvkDebugFlags = dakt::Flags<SwvkDebugFlag>;

/// @brief Instance creation flags
///
/// These flags are passed to the driver as the application version.
enum class SwvkInstanceFlag : uint8t {
  kClientApiIsD3D9 = 1U << 0U,
};

using SwvkInstanceFlags = dakt::Flags<SwvkInstanceFlag>;

/// @brief Instance
///
/// Manages a Vulkan instance and stores a list of adapters. This also provides the user
/// configuration and the options derived from it.
class SwvkInstance : public RcObject {

  public:
    /// @brief Loads Vulkan, creates the instance and enumerates the adapters
    ///
    /// Throws @ref SwvkError if Vulkan cannot be loaded, the instance cannot be created or no
    /// usable adapter is found.
    /// @param flags Passed to the driver as the application version
    /// @param loaderProc Vulkan entry point to use instead of loading the system's Vulkan
    ///        library. Tests pass a fake driver here.
    explicit SwvkInstance(SwvkInstanceFlags flags, PFN_vkGetInstanceProcAddr loaderProc = nullptr);
    ~SwvkInstance();

    SwvkInstance(const SwvkInstance&)                    = delete;
    SwvkInstance(SwvkInstance&&)                         = delete;
    auto operator=(const SwvkInstance&) -> SwvkInstance& = delete;
    auto operator=(SwvkInstance&&) -> SwvkInstance&      = delete;

    /// @returns The Vulkan instance functions
    [[nodiscard]] auto vki() const noexcept -> const Rc<vk::InstanceFn>& { return m_vki; }

    [[nodiscard]] auto handle() const noexcept -> VkInstance { return m_vki->instance(); }

    [[nodiscard]] auto adapterCount() const noexcept -> usize { return m_adapters.size(); }

    /// @brief Retrieves an adapter
    ///
    /// Adapters are ordered discrete, integrated, virtual, then everything else.
    /// @returns The adapter, or @c nullptr if @p index is out of range
    [[nodiscard]] auto enumAdapters(uint32t index) const -> Rc<SwvkAdapter>;

    [[nodiscard]] auto config() const noexcept -> const Config& { return m_config; }

    [[nodiscard]] auto options() const noexcept -> const SwvkOptions& { return m_options; }

    /// @returns The known instance extensions. Enabled ones have a spec version.
    [[nodiscard]] auto extensions() const noexcept -> const SwvkInstanceExtensionInfo& {
      return m_extension_info;
    }

    [[nodiscard]] auto debugFlags() const noexcept -> SwvkDebugFlags { return m_debug_flags; }

    /// @returns The DLL for DLAA. Nothing if DLAA is off, if SWVK was built without it, or if there
    ///          is no DLL. The instance and its devices are then created as if there was no DLAA.
    [[nodiscard]] auto ngxLibrary() const noexcept -> const dakt::optional<SwvkNgxLibrary>& {
      return m_ngx_library;
    }

    /// @brief Never destroys the Vulkan instance if this is the first call in the process
    ///
    /// Nvidia's driver has a thread that all instances of the process share. It starts with the
    /// first device, and @c vkDestroyInstance stops it with the last instance. The driver waits
    /// for the thread by looking at two flags that it never initializes (seen in 621.47). With the
    /// wrong garbage in them it does not wait, and frees what the thread uses. If the processor is
    /// so busy that the thread has not run yet, it then calls a function through freed memory.
    ///
    /// One instance that stays is enough: the thread goes on, and all others can be destroyed. It
    /// takes less than 1 MB, and keeps the Vulkan library loaded as well.
    void keepDriverThreads() const noexcept;

  private:
    Config                        m_config;
    SwvkOptions                   m_options;
    dakt::optional<SwvkNgxLibrary> m_ngx_library;

    Rc<vk::LibraryFn>             m_vkl;
    Rc<vk::InstanceFn>            m_vki;

    SwvkInstanceExtensionInfo     m_extension_info;
    SwvkDebugFlags                m_debug_flags;
    VkDebugUtilsMessengerEXT      m_messenger = VK_NULL_HANDLE;

    dakt::vector<Rc<SwvkAdapter>> m_adapters;

    [[nodiscard]] auto            initVulkanLoader(PFN_vkGetInstanceProcAddr loaderProc) -> bool;
    [[nodiscard]] auto            initVulkanInstance(SwvkInstanceFlags flags) -> bool;
    [[nodiscard]] auto            initAdapters() -> bool;

    void                          initNgxLibrary();
    void                          initSupportedExtensions();
    void                          initDebugFlags();
    void                          initDebugMessenger();

    /// @returns The validation layer if it is wanted and installed
    [[nodiscard]] auto getLayerList() const -> dakt::vector<const char*>;

    /// @returns Every entry of @ref m_extension_info
    [[nodiscard]] auto getExtensionList() noexcept
      -> dakt::array<VkExtensionProperties*, kInstanceExtensionCount>;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_INSTANCE_HXX
