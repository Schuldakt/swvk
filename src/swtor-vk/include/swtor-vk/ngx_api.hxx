/// @file ngx_api.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The calls to NVIDIA's NGX that DLAA needs, without any type of NVIDIA's SDK
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_SWTOR_VK_NGX_API_HXX
#define SWVK_SWTOR_VK_NGX_API_HXX

#include <core/config>
#include <core/result>

#include <filesystem>
#include <memory>
#include <string_view>

#include <swtor-vk/options.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Why there is no DLAA
///
/// The first group is found out without calling NGX, the second is what NGX answers.
enum class SwvkNgxError : uint8t {
  kNotBuilt,           ///< SWVK was built without the SDK
  kNotRequested,       ///< The option is off
  kNotNvidia,          ///< Not a GPU of NVIDIA, or not their driver
  kLibraryNotFound,    ///< There is no DLL in any of the folders
  kExtensionsMissing,  ///< The device was created without the extensions that NGX needs
  kNoDataPath,         ///< There is no folder that NGX can write to
  kInvalidSize,        ///< The picture is too small, or the images differ in size
  kImageUnusable,      ///< An image cannot be used in the way NGX needs
  kNotReady,           ///< An earlier step has failed or was left out
  kDeviceLost,         ///< The Vulkan device does not work anymore

  kFailed,             ///< NGX gives no reason
  kNotSupported,       ///< Not on this GPU or version of Windows
  kPlatformError,      ///< Something below NGX has failed, or it misses an extension
  kLibraryNotLoaded,   ///< NGX found no DLL that it accepts
  kInvalidParameter,   ///< NGX does not like what we tell it
  kDriverTooOld,       ///< The driver has to be updated
  kOutOfMemory,        ///< There is not enough video memory
  kUnsupportedFormat,  ///< NGX cannot read or write a format
  kDataPathUnwritable, ///< NGX cannot write to its folder
  kDenied,             ///< NVIDIA does not allow it for this program
};

/// @returns What to write to the log
[[nodiscard]] auto describe(SwvkNgxError error) noexcept -> dakt::string_view;

template <typename T> using SwvkNgxResult = dakt::Result<T, SwvkNgxError>;

/// @brief What NGX is started with
struct SwvkNgxInitInfo {
    VkInstance       instance                     = VK_NULL_HANDLE;
    VkPhysicalDevice adapter                      = VK_NULL_HANDLE;
    VkDevice         device                       = VK_NULL_HANDLE;
    /// NGX gets all of its Vulkan functions from these
    PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
    PFN_vkGetDeviceProcAddr   getDeviceProcAddr   = nullptr;
    /// A folder that exists and can be written to
    dakt::filesystem::path dataPath;
    /// Folder of the DLL
    dakt::filesystem::path libraryPath;
};

/// @brief What NGX says about DLSS once it is started
struct SwvkNgxCapabilities {
    bool isAvailable        = false;
    bool needsUpdatedDriver = false;
    /// The oldest driver that will do
    uint32t minDriverMajor  = 0U;
    uint32t minDriverMinor  = 0U;
    /// The reason, if it is not available
    SwvkNgxError reason     = SwvkNgxError::kFailed;
};

/// @brief What a DLSS feature is created for
struct SwvkNgxFeatureInfo {
    /// Size of all images, input and output
    VkExtent2D         extent = {};
    SwvkNgxPreset      preset = SwvkNgxPreset::kDefault;

    [[nodiscard]] auto operator==(const SwvkNgxFeatureInfo& other) const noexcept -> bool {
      return extent.width
             == other.extent.width
             && extent.height
             == other.extent.height
             && preset
             == other.preset;
    }
};

/// @brief An image for NGX: one level, one layer, one aspect
struct SwvkNgxImage {
    VkImageView        view   = VK_NULL_HANDLE;
    VkImage            image  = VK_NULL_HANDLE;
    VkFormat           format = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
};

/// @brief One frame
struct SwvkNgxFrame {
    SwvkNgxImage color;
    SwvkNgxImage depth;
    SwvkNgxImage motionVectors;
    SwvkNgxImage output;

    /// What the picture was moved by, in pixels: x to the right, y down
    float jitterX      = 0.0F;
    float jitterY      = 0.0F;
    /// Factors that turn the vectors into pixels, from this frame to the previous one
    float motionScaleX = 1.0F;
    float motionScaleY = 1.0F;
    /// Whether to forget earlier frames
    bool reset         = false;
};

/// @brief NGX, with at most one feature
///
/// An interface so that tests can do without NGX, and look at what it is told and what it does.
/// NGX is not thread-safe: the caller makes sure that there is one call at a time in the whole
/// process. @ref SwvkNgx does.
class SwvkNgxApi {

  public:
    SwvkNgxApi()                                                                        = default;
    virtual ~SwvkNgxApi()                                                               = default;

    SwvkNgxApi(const SwvkNgxApi&)                                                       = delete;
    SwvkNgxApi(SwvkNgxApi&&)                                                            = delete;
    auto operator=(const SwvkNgxApi&) -> SwvkNgxApi&                                    = delete;
    auto operator=(SwvkNgxApi&&) -> SwvkNgxApi&                                         = delete;

    /// @brief Starts NGX. Takes more than a second, and starts NVIDIA's updater.
    [[nodiscard]] virtual auto init(const SwvkNgxInitInfo& info) -> SwvkNgxResult<void> = 0;

    /// @brief Asks whether there is DLSS
    [[nodiscard]] virtual auto getCapabilities() -> SwvkNgxResult<SwvkNgxCapabilities>  = 0;

    /// @brief Creates the feature. There must be none.
    /// @param device The device that NGX was started with
    /// @param commands Command buffer to record to, which has to be executed before the feature is
    ///                 used
    /// @param info What to create
    [[nodiscard]] virtual auto
    createFeature(VkDevice device, VkCommandBuffer commands, const SwvkNgxFeatureInfo& info)
      -> SwvkNgxResult<void> = 0;

    /// @brief Records one frame
    [[nodiscard]] virtual auto evaluate(VkCommandBuffer commands, const SwvkNgxFrame& frame)
      -> SwvkNgxResult<void>                                                    = 0;

    /// @brief Releases the feature, if there is one. No command buffer may be using it.
    [[nodiscard]] virtual auto releaseFeature() -> SwvkNgxResult<void>          = 0;

    /// @brief Ends NGX for a device. There must be no feature.
    [[nodiscard]] virtual auto shutdown(VkDevice device) -> SwvkNgxResult<void> = 0;
};

/// @returns Whether SWVK was built with NVIDIA's SDK
[[nodiscard]] auto hasNgxApi() noexcept -> bool;

/// @brief Creates the object that calls NGX. This alone does not call it.
/// @returns The object, or null without the SDK
[[nodiscard]] auto createNgxApi() -> dakt::unique_ptr<SwvkNgxApi>;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_NGX_API_HXX
