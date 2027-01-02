/// @file presenter.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The surface and swap chain of a window, frame pacing and the frame rate limiter
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_PRESENTER_HXX
#define SWVK_SWTOR_VK_PRESENTER_HXX

#include <core/config>

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include <config/config.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/image.hxx>
#include <sync/signal.hxx>
#include <sync/ticketlock.hxx>
#include <util/math.hxx>
#include <util/small_vector.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;

/// @brief Creates the Vulkan surface that a presenter uses
using PresenterSurfaceProc = dakt::function<VkResult(VkSurfaceKHR*)>;

/// @brief Presenter description
struct PresenterDesc {
    /// Creates the surface with the first swap chain instead of with the presenter
    bool deferSurfaceCreation = false;
};

/// @brief Presenter semaphores
///
/// Pair of semaphores used for acquire and present operations, including the command buffers used
/// in between. Also stores a fence that is signaled once the present operation no longer uses the
/// semaphores.
struct PresenterSync {
    /// Wait for it before writing to the image
    VkSemaphore acquire = VK_NULL_HANDLE;
    /// Signal it when the image is ready to be presented
    VkSemaphore present = VK_NULL_HANDLE;
    VkFence     fence   = VK_NULL_HANDLE;
    /// Whether the fence was handed to a present operation, so that it can be waited for
    bool fenceSignaled  = false;
};

/// @brief Timing info for the last presented frame
struct PresenterTimingFeedback {
    uint64t frameId          = 0U;
    /// In the time domain of the present stage, in nanoseconds
    uint64t presentTimeLocal = 0U;
    /// In ticks of @ref HighResolutionClock
    uint64t presentTimeHost  = 0U;
};

/// @brief How long the parts of a present took, in nanoseconds
struct PresenterCallTimes {
    int64t present = 0; ///< In @c vkQueuePresentKHR
    int64t fence   = 0; ///< Until the driver was done with an earlier present
    int64t acquire = 0; ///< In @c vkAcquireNextImageKHR
};

/// @brief Queued frame
///
/// Host times are in ticks of @ref HighResolutionClock.
struct PresenterFrame {
    uint64t                frameId        = 0U;
    VkPresentModeKHR       mode           = VK_PRESENT_MODE_FIFO_KHR;
    VkResult               result         = VK_NOT_READY;
    uint64t                targetTimeHost = 0U;
    uint64t                deadlineHost   = 0U;
    uint64t                timingDomainId = 0U;
    VkPresentStageFlagsEXT targetStage    = 0U;
    VkPresentStageFlagsEXT stageQueries   = 0U;
};

/// @brief Presenter time domain entry
///
/// Used for timestamp calibration. Reference times are given in units of nanoseconds, except for
/// QPC which is given in raw QPC ticks.
struct PresenterTimeDomain {
    VkTimeDomainKHR timeDomain    = VK_TIME_DOMAIN_MAX_ENUM_KHR;
    uint64t         timeDomainId  = 0U;
    uint64t         referenceTime = 0U;
};

/// Number of time domains that are handled without allocating memory
inline constexpr usize kPresenterTimeDomainCount = 16U;

/// @brief Presenter time domain info
///
/// Stores info and calibration for all time domains that we need to keep track of. This will
/// generally include a QPC entry so that we can accurately return frame statistics.
struct PresenterTimeDomainInfo {
    HighResolutionClock::time_point                             lastCalibration;
    uint64t                                                     updateCounter = 0U;
    SmallVector<PresenterTimeDomain, kPresenterTimeDomainCount> domains;
};

/// @brief Display timing properties
struct PresenterDisplayInfo {
    uint64t updateCounter     = 0U;
    uint64t refreshIntervalNs = 0U;
    bool    isVariableRefresh = false;
};

/// @brief Present timing mode for the swap chain
///
/// Stores reference time point for absolute present timing, and whether or not to use relative
/// timing for frame pacing purposes.
struct PresenterTimingInfo {
    VkPresentStageFlagsEXT presentStage     = 0U;
    bool                   supportsRelative = false;
    bool                   supportsAbsolute = false;
    bool                   relativeTiming   = false;
    bool                   absoluteTiming   = false;
    uint64t                timeDomainId     = 0U;
    /// Target time between frames, 0 if the frame rate is not limited
    uint64t                 frameIntervalNs = 0U;
    PresenterTimingFeedback reference;
    PresenterTimingFeedback lastReport;
};

/// @brief Vulkan presenter
///
/// Provides abstractions for some of the more complicated aspects of Vulkan's window system
/// integration.
///
/// A frame goes through @ref acquireNextImage on the application's thread, @ref presentImage on
/// the submission thread and @ref signalFrame on the thread that waits for the GPU. A thread of
/// the presenter then waits until the frame is on the screen, or until the frame rate limit allows
/// for the next one, before it signals the frame.
class Presenter : public RcObject {

  public:
    /// @param device The device
    /// @param signal Signaled with the ID of every frame that is done. May be null; then frames
    ///        are not waited for and the frame rate limiter has no effect.
    /// @param desc Presenter description
    /// @param proc Creates the surface. Called again whenever the surface is lost.
    /// @throws SwvkError if the surface cannot be created
    Presenter(Rc<SwvkDevice>       device,
              Rc<sync::Signal>     signal,
              const PresenterDesc& desc,
              PresenterSurfaceProc proc);

    ~Presenter();

    Presenter(const Presenter&)                    = delete;
    Presenter(Presenter&&)                         = delete;
    auto operator=(const Presenter&) -> Presenter& = delete;
    auto operator=(Presenter&&) -> Presenter&      = delete;

    /// @brief Acquires next image
    ///
    /// Tries to acquire an image from the underlying Vulkan swap chain. May recreate the swap chain
    /// if any surface properties or user-specified parameters have changed. Waits for the present
    /// operation of the image that was acquired last.
    /// @param sync Synchronization semaphores, filled in on success
    /// @param image Acquired swap chain image, filled in on success
    /// @returns Status of the operation. May return @c VK_NOT_READY if no swap chain exists, for
    ///          example because the window is minimized. Every other status that is not negative
    ///          comes with an image that has to be presented.
    [[nodiscard]] auto acquireNextImage(PresenterSync& sync, Rc<SwvkImage>& image) -> VkResult;

    /// @brief Checks whether the next image is there and free
    ///
    /// If so, @ref acquireNextImage does not wait, and commands that wait for the semaphore of the
    /// image are not delayed. With vertical synchronization the display may still show the image,
    /// so the answer is always no.
    /// @returns Whether to acquire the image before the rest of the frame is submitted
    [[nodiscard]] auto isImageReady() -> bool;

    /// @brief Presents current image
    ///
    /// Presents the last successfully acquired image. The caller has to lock the graphics queue.
    /// @param frameId Frame number. Has to increase with every frame, starting at 1.
    /// @returns Status of the operation
    [[nodiscard]] auto presentImage(uint64t frameId) -> VkResult;

    /// @returns Where the last @ref presentImage spent its time. Only for the thread that called
    /// it.
    [[nodiscard]] auto lastCallTimes() const noexcept -> const PresenterCallTimes& {
      return m_call_times;
    }

    /// @brief Completes a frame that will not be presented
    ///
    /// Takes the place of @ref presentImage after an error of the submission queue, so that
    /// @ref signalFrame can signal the frame. The acquired image is lost.
    /// @param frameId Frame ID
    void skipFrame(uint64t frameId);

    /// @brief Signals a given frame
    ///
    /// Signals the presenter signal with the given frame ID once the present operation has
    /// completed. Must not be called before GPU work prior to the present submission has completed
    /// in order to maintain consistency.
    /// @param frameId Frame ID
    void signalFrame(uint64t frameId);

    /// @brief Changes sync interval
    ///
    /// Changes the Vulkan present mode as necessary.
    /// @param syncInterval New sync interval. 0 disables vertical synchronization.
    void setSyncInterval(uint32t syncInterval);

    /// @brief Changes maximum frame rate
    /// @param frameRate Target frame rate. Set to 0 in order to disable the limiter. The sign does
    ///        not matter.
    void setFrameRateLimit(double frameRate);

    /// @brief Sets preferred color space and format
    ///
    /// If the Vulkan surface does not natively support the given parameter combo, it will try to
    /// select a format and color space with similar properties.
    /// @param format Preferred surface format
    void setSurfaceFormat(VkSurfaceFormatKHR format);

    /// @brief Sets preferred surface extent
    ///
    /// The preferred surface extent is only relevant if the Vulkan surface itself does not have a
    /// fixed size. Should match the back buffer size of the application.
    /// @param extent Preferred surface extent
    void setSurfaceExtent(VkExtent2D extent);

    /// @brief Sets HDR metadata
    ///
    /// Updated HDR metadata will be applied on the next acquire.
    /// @param hdrMetadata HDR metadata. A structure without the right @c sType removes it.
    void setHdrMetadata(const VkHdrMetadataEXT& hdrMetadata);

    /// @brief Checks support for a Vulkan color space
    /// @param colorSpace The color space to test
    /// @returns Whether the Vulkan surface supports the color space or an equivalent one
    [[nodiscard]] auto supportsColorSpace(VkColorSpaceKHR colorSpace) -> bool;

    /// @brief Invalidates Vulkan surface
    ///
    /// This will cause the Vulkan surface to be destroyed and recreated on the next acquire call.
    /// This is a hacky workaround to support windows with multiple surfaces.
    void invalidateSurface();

    /// @brief Destroys resources immediately
    ///
    /// Blocks calling thread until pending swap chain operations have completed, and guarantees
    /// that the Vulkan swap chain and surface get destroyed before the function returns. This is
    /// useful to ensure that the application window can be reused, even if the presenter object is
    /// kept alive.
    void destroyResources();

    /// @brief Queries timing info of last frame
    ///
    /// Returns the ID of the last presented frame and the current timestamp of when presentation
    /// completed, if that information is available. If no timing info is available, the returned
    /// frame ID will be 0.
    /// @returns Timing info for the last presented frame
    [[nodiscard]] auto queryPresentTiming() -> PresenterTimingFeedback;

    /// @brief Picks a surface format
    ///
    /// An sRGB format is replaced with the corresponding UNORM format, since some third-party
    /// overlays don't handle sRGB swap chains correctly. The images can still be written as sRGB.
    /// @param supported Formats that the surface supports
    /// @param desired Preferred format and color space
    /// @returns The format to use
    [[nodiscard]] static auto pickSurfaceFormat(dakt::span<const VkSurfaceFormatKHR> supported,
                                                VkSurfaceFormatKHR desired) -> VkSurfaceFormatKHR;

    /// @brief Picks a present mode
    /// @param supported Present modes that the surface supports
    /// @param syncInterval 0 for no vertical synchronization
    /// @param tearFree Whether tearing is wanted. By default, only without synchronization.
    /// @returns The present mode to use
    [[nodiscard]] static auto pickPresentMode(dakt::span<const VkPresentModeKHR> supported,
                                              uint32t                            syncInterval,
                                              Tristate tearFree) noexcept -> VkPresentModeKHR;

    /// @brief Picks the size of the swap chain images
    /// @param caps Surface capabilities
    /// @param desired Size to use if the surface does not have one
    /// @returns The size to use. If a dimension is 0, no swap chain can be created.
    [[nodiscard]] static auto pickImageExtent(const VkSurfaceCapabilitiesKHR& caps,
                                              VkExtent2D desired) noexcept -> VkExtent2D;

    /// @brief Picks the number of swap chain images
    /// @param minImageCount Lowest supported number
    /// @param maxImageCount Highest supported number, or 0 if there is no limit
    [[nodiscard]] static auto pickImageCount(uint32t minImageCount, uint32t maxImageCount) noexcept
      -> uint32t;

  private:
    static constexpr usize kFrameQueueSize = 64U;

    /// What the surface supports, and the present modes to create the swap chain with
    struct SurfaceSupport;
    struct PresentModes;

    /// Present timing parameters of a frame
    struct FrameTiming;

    Rc<SwvkDevice>   m_device;
    Rc<sync::Signal> m_signal;

    /// Of the thread that has the current image
    PresenterCallTimes          m_call_times;

    Rc<vk::InstanceFn>          m_vki;
    Rc<vk::DeviceFn>            m_vkd;

    PresenterSurfaceProc        m_surface_proc;

    Mutex                       m_surface_mutex;
    ConditionVariable           m_surface_cond;

    VkSurfaceKHR                m_surface         = VK_NULL_HANDLE;
    VkSwapchainKHR              m_swapchain       = VK_NULL_HANDLE;

    VkFullScreenExclusiveEXT    m_fullscreen_mode = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;

    dakt::vector<Rc<SwvkImage>> m_images;
    dakt::vector<PresenterSync> m_semaphores;

    /// Present modes without and with vertical synchronization, if the swap chain can change
    /// between them. Empty otherwise.
    dakt::vector<VkPresentModeKHR>   m_dynamic_modes;

    VkExtent2D                       m_preferred_extent           = {};
    VkSurfaceFormatKHR               m_preferred_format           = {};
    uint32t                          m_preferred_sync_interval    = 1U;

    bool                             m_calibration_warned         = false;
    bool                             m_calibration_failed         = false;

    bool                             m_dirty_swapchain            = false;
    bool                             m_dirty_surface              = false;

    bool                             m_has_present_id             = false;
    bool                             m_has_present_wait           = false;
    bool                             m_has_swapchain_maintenance1 = false;

    VkPresentModeKHR                 m_present_mode               = VK_PRESENT_MODE_FIFO_KHR;

    uint32t                          m_image_index                = 0U;
    uint32t                          m_frame_index                = 0U;

    VkResult                         m_acquire_status             = VK_NOT_READY;
    bool                             m_present_pending            = false;

    bool                             m_hdr_metadata_dirty         = false;
    dakt::optional<VkHdrMetadataEXT> m_hdr_metadata;

    /// Protects the frame queue. Locked after the timing mutex if both are needed.
    alignas(kCacheLineSize) Mutex m_frame_mutex;
    ConditionVariable                            m_frame_cond;
    ConditionVariable                            m_frame_drain;
    Thread                                       m_frame_thread;

    usize                                        m_frame_queue_push_id = 0U;
    usize                                        m_frame_queue_pop_id  = 0U;

    dakt::array<PresenterFrame, kFrameQueueSize> m_frame_queue;

    uint64t                                      m_last_signaled  = 0U;
    uint64t                                      m_last_completed = 0U;

    /// Protects the timing state
    alignas(kCacheLineSize) sync::TicketLock m_timing_mutex;

    dakt::optional<PresenterTimeDomainInfo> m_timing_domains;
    dakt::optional<PresenterDisplayInfo>    m_timing_display_info;
    PresenterTimingInfo                     m_timing_mode;
    PresenterTimingFeedback                 m_timing_feedback;

    double                                  m_frame_rate_limit               = 0.0;

    uint64t                                 m_report_queue_add_id            = 0U;
    uint64t                                 m_report_queue_take_id           = 0U;

    bool                                    m_has_gamescope_fence_signal_bug = false;
    bool                                    m_has_nvidia_fence_signal_bug    = false;

    /// @brief Waits until no present is in flight, or until the device is lost
    /// @returns The status of the device
    auto waitForPendingPresent(ConditionVariable::Lock& lock) -> VkResult;

    /// @brief Destroys the swap chain and the surface if they are dirty
    void               updateSwapChain();

    [[nodiscard]] auto recreateSwapChain() -> VkResult;

    /// @brief Creates the swap chain, or nothing at all if that fails
    [[nodiscard]] auto createSwapChain() -> VkResult;

    /// @brief Creates the swap chain. May leave an incomplete one behind on failure.
    [[nodiscard]] auto createSwapChainObjects() -> VkResult;

    [[nodiscard]] auto querySurfaceSupport(SurfaceSupport& support) const -> VkResult;

    [[nodiscard]] auto selectPresentModes(PresentModes& modes) -> VkResult;

    [[nodiscard]] auto queryModeCompatibility(PresentModes& modes) const -> VkResult;

    void               selectTimingStage(const SurfaceSupport& support) noexcept;

    [[nodiscard]] auto createVulkanSwapchain(VkSwapchainCreateInfoKHR swapInfo,
                                             const PresentModes&      modes) -> VkResult;

    [[nodiscard]] auto importSwapImages(const VkSwapchainCreateInfoKHR& swapInfo) -> VkResult;

    [[nodiscard]] auto createSemaphores() -> VkResult;

    /// @brief Describes the surface for queries
    /// @param fullScreenInfo Filled in. The result points to it.
    [[nodiscard]] auto getSurfaceInfo(VkSurfaceFullScreenExclusiveInfoEXT& fullScreenInfo) const
      -> VkPhysicalDeviceSurfaceInfo2KHR;

    [[nodiscard]] auto getSupportedFormats(dakt::vector<VkSurfaceFormatKHR>& formats) const
      -> VkResult;

    [[nodiscard]] auto getSupportedPresentModes(dakt::vector<VkPresentModeKHR>& modes) const
      -> VkResult;

    [[nodiscard]] auto getSwapImages(dakt::vector<VkImage>& images) const -> VkResult;

    /// @brief Waits for the semaphores of the current frame and acquires an image
    /// @param timeoutNs When to give up each of the two, in nanoseconds
    /// @returns The result, @c VK_TIMEOUT if the display does not give an image back in time
    [[nodiscard]] auto acquireVulkanImage(uint64t timeoutNs) -> VkResult;

    void               applyHdrMetadata();

    void               updateDynamicPresentMode();

    /// @brief Computes when a frame should be presented
    [[nodiscard]] auto prepareFrameTiming(uint64t frameId) -> FrameTiming;

    /// @returns Whether the fence of a present operation with this status will be signaled
    [[nodiscard]] auto willSignalFence(VkResult status) const noexcept -> bool;

    void               updateTimingDomains();
    void               addHostTimeDomain(PresenterTimeDomainInfo& info) const;
    void               updateDisplayTiming();
    void               updateTimingMode();

    /// @brief Aligns the frame interval with the display refresh for relative timing
    void updateRelativeTiming(const PresenterDisplayInfo& display) noexcept;

    auto recalibrateTimeDomains() -> bool;

    auto updatePresentTimingFeedback(uint64t frameId, VkPresentStageFlagsEXT queryStages)
      -> PresenterTimingFeedback;

    /// @brief Queries display timing and time domains again if they have changed
    /// @returns @c false if timestamps cannot be translated
    auto refreshTimingProperties(const VkPastPresentationTimingPropertiesEXT& properties) -> bool;

    /// @brief Updates the last report. The frame queue has to be locked.
    /// @returns Whether the last frame that was reported was late
    auto processTimingReports(dakt::span<const VkPastPresentationTimingEXT> reports) -> bool;

    auto commitTimingFeedback(const PresenterTimingFeedback& feedback, bool updateReference)
      -> PresenterTimingFeedback;

    [[nodiscard]] auto computeFrameTargetTime(uint64t frameId) const -> PresenterTimingFeedback;

    [[nodiscard]] auto hasTimeDomain(VkTimeDomainKHR timeDomain) const noexcept -> bool;

    /// @brief Converts a timestamp between time domains
    /// @param src Time domain of @p timestamp. The reference times in here and in @p dst are
    ///        ignored.
    /// @param timestamp The timestamp
    /// @param dst Time domain to convert to
    /// @returns The converted timestamp, or 0 on failure
    [[nodiscard]] auto translateTimestamp(PresenterTimeDomain src,
                                          uint64t             timestamp,
                                          PresenterTimeDomain dst) -> uint64t;

    /// @brief Adds the two domains to the list as necessary, and calibrates them
    [[nodiscard]] auto calibrateNewDomains(PresenterTimeDomainInfo& info,
                                           PresenterTimeDomain&     src,
                                           PresenterTimeDomain&     dst) -> bool;

    /// @brief Describes a time domain for calibration
    /// @param domain The time domain
    /// @param swapchainInfo Filled in. The result may point to it.
    [[nodiscard]] auto
    getCalibrationInfo(const PresenterTimeDomain&             domain,
                       VkSwapchainCalibratedTimestampInfoEXT& swapchainInfo) const noexcept
      -> VkCalibratedTimestampInfoKHR;

    [[nodiscard]] auto
    getCalibratedTimestamps(dakt::span<const VkCalibratedTimestampInfoKHR> timestampInfos,
                            dakt::span<uint64t>                            timestamps) -> VkResult;

    /// @brief Checks the timestamps that Wine returns for the host clock, and corrects them
    /// @returns Whether the timestamps can be used
    [[nodiscard]] auto
    validateWineTimestamps(dakt::span<const VkCalibratedTimestampInfoKHR> timestampInfos,
                           dakt::span<uint64t>                            timestamps,
                           uint64t                                        hostTime,
                           uint64t                                        maxDeviation) -> bool;

    [[nodiscard]] auto createSurface() -> VkResult;

    void               destroySwapchain();
    void               destroySurface();

    /// @returns @c false if the time in nanoseconds was over first
    [[nodiscard]] auto waitForSwapchainFence(PresenterSync& sync, uint64t timeoutNs) const -> bool;

    void               pushFrame(const PresenterFrame& frame);

    [[nodiscard]] auto findFrameEntry(uint64t frameId) const noexcept -> const PresenterFrame*;

    void               runFrameThread();

    /// @brief Waits until the display shows a frame, if the driver supports that
    /// @param frame The frame
    /// @param timeoutNs When to give up, in nanoseconds
    /// @returns @c false if the time was over first
    [[nodiscard]] auto waitForPresent(const PresenterFrame& frame, uint64t timeoutNs) const -> bool;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_PRESENTER_HXX
