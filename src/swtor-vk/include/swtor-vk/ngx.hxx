/// @file ngx.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief DLAA: anti-aliasing at native resolution by NVIDIA's DLSS
/// @version 0.1
/// @date 2026-12-28

#ifndef SWVK_SWTOR_VK_NGX_HXX
#define SWVK_SWTOR_VK_NGX_HXX

#include <core/config>

#include <array>
#include <memory>
#include <optional>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkContext;
class SwvkDevice;

/// @brief One frame for @ref SwvkNgx::evaluate
///
/// All images have the size of the feature, one level, one layer and one sample. Formats that NGX
/// is known to take are listed in docs/DLAA_HANDOFF.md.
struct SwvkNgxInputs {
    /// The picture, in the color space of the screen
    Rc<SwvkImage> color;
    /// 0 is near, 1 is far
    Rc<SwvkImage> depth;
    /// For each pixel, how far to go to where it was in the previous frame. X to the right, y down.
    Rc<SwvkImage> motionVectors;
    /// Is overwritten. Has to be another image than the picture, with a format for storage images.
    Rc<SwvkImage> output;

    /// By how many pixels the picture was moved: x to the right, y down, -0.5 to 0.5
    float jitterX      = 0.0F;
    float jitterY      = 0.0F;
    /// Factors that turn the vectors into pixels
    float motionScaleX = 1.0F;
    float motionScaleY = 1.0F;
    /// Whether to forget the frames before
    bool reset         = false;
};

/// @brief DLAA on one device
///
/// The order is @ref init, @ref setFeature, and @ref evaluate for each frame. Whatever fails is
/// written to the log once, and everything after it returns an error without calling NGX, so the
/// caller only has to look at the result. After a failure of @ref setFeature or @ref evaluate,
/// @ref setFeature tries again.
///
/// All methods, and the destructor, have to be called by the thread that owns the context. The
/// only exception is before that thread uses the device. Keeps the device alive.
class SwvkNgx : public RcObject {

  public:
    /// @brief Does not call NGX
    /// @param device The device
    /// @param api NGX, or what a test has instead. Null in a build without it.
    explicit SwvkNgx(Rc<SwvkDevice> device, dakt::unique_ptr<SwvkNgxApi> api = createNgxApi());

    /// @brief Waits for the GPU, and ends NGX if it was started
    ///
    /// What was recorded with it has to be submitted by then.
    ~SwvkNgx();

    SwvkNgx(const SwvkNgx&)                    = delete;
    SwvkNgx(SwvkNgx&&)                         = delete;
    auto operator=(const SwvkNgx&) -> SwvkNgx& = delete;
    auto operator=(SwvkNgx&&) -> SwvkNgx&      = delete;

    /// @brief Checks whether NGX may be started, without calling it
    /// @returns The reason if there cannot be any DLAA on this device
    [[nodiscard]] auto checkSupport() const -> SwvkNgxResult<void>;

    /// @brief Starts NGX and checks whether it has DLSS
    ///
    /// Only does something the first time. Takes more than a second, and makes NVIDIA's driver look
    /// for updates.
    /// @returns The reason if there is no DLAA. It is the same each time.
    auto init() -> SwvkNgxResult<void>;

    /// @brief Creates the feature for a size, instead of the one there is
    ///
    /// Keeps the feature if nothing changes and it works. Otherwise it may flush the context and
    /// wait for the GPU, so this is not for every frame.
    /// @param context The context, which has to be recording
    /// @param info What to create
    auto setFeature(SwvkContext& context, const SwvkNgxFeatureInfo& info) -> SwvkNgxResult<void>;

    /// @brief Has NGX record the commands for one frame
    ///
    /// The images may get new storage, but keep their contents. All commands before are complete
    /// for those of NGX, and those for all after them. All state of the context is set up again.
    /// @param context The context, which has to be recording
    /// @param inputs The images and parameters
    auto evaluate(SwvkContext& context, const SwvkNgxInputs& inputs) -> SwvkNgxResult<void>;

    /// @brief Releases the feature, for example because the option was turned off
    ///
    /// Flushes the context and waits for the GPU.
    void releaseFeature(SwvkContext& context);

    /// @returns Whether @ref evaluate can be expected to work
    [[nodiscard]] auto isReady() const noexcept -> bool { return m_feature.has_value(); }

    /// @brief Smallest size that NGX supports
    static constexpr VkExtent2D kMinExtent = {.width = 64U, .height = 32U};

  private:
    /// Number of images for each frame
    static constexpr usize kImageCount = 4U;

    /// @brief A view that is destroyed when the last command list that uses it is done
    ///
    /// The views of the backend have no Vulkan object with descriptor heaps.
    class View;

    /// @brief Takes descriptor heaps out of the way of NGX
    class HeapSwitch;

    /// @brief The view of an image from one frame to the next
    struct ViewSlot {
        /// Keeps the Vulkan image, so that no other one can get the same handle
        Rc<SwvkResourceAllocation> storage;
        Rc<View>                   view;
    };

    Rc<SwvkDevice>               m_device;
    dakt::unique_ptr<SwvkNgxApi> m_api;

    /// Result of @ref init, empty before
    dakt::optional<SwvkNgxResult<void>> m_init_result;
    /// Whether NGX was started and has to be ended
    bool m_started = false;
    /// Whether there is a feature to be released, also one that does not work
    bool m_created = false;
    /// The feature, if it works
    dakt::optional<SwvkNgxFeatureInfo> m_feature;

    dakt::array<ViewSlot, kImageCount> m_views;
    /// Only with descriptor heaps
    dakt::unique_ptr<HeapSwitch> m_heap_switch;

    [[nodiscard]] auto           start() -> SwvkNgxResult<void>;

    /// @brief Describes an image that NGX can use as it is
    [[nodiscard]] auto describeImage(ViewSlot&            slot,
                                     const SwvkImage&     image,
                                     VkImageUsageFlagBits usage) -> SwvkNgxImage;

    /// @brief Releases the feature while the GPU does not use it
    void destroyFeature();
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_NGX_HXX
