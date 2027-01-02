/// @file presenter.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The surface and swap chain of a window, frame pacing and the frame rate limiter
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <exception>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <config/config.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/presenter.hxx>
#include <sync/signal.hxx>
#include <util/env.hxx>
#include <util/error.hxx>
#include <util/sleep.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operators for the log messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr uint64t kNoTimeout        = dakt::numeric_limits<uint64t>::max();

constexpr uint64t kNsPerSecond      = 1'000'000'000U;

// With vertical synchronization, a display that shows nothing, such as one that sleeps, may never
// be done with a frame. The application must not hang then.

/// How long to wait for the display, in nanoseconds
constexpr uint64t kDisplayTimeoutNs = kNsPerSecond;
/// The same after that wait has failed. Longer than one refresh at 24 Hz, so that the wait for a
/// frame succeeds as soon as the display is back.
constexpr uint64t kStalledTimeoutNs = kNsPerSecond / 20U;

/// Numbers are logged with one decimal
constexpr uint64t kTenths           = 10U;

/// Color spaces that can stand in for each other: wanted, and used instead
constexpr auto kColorSpaceFallbacks = dakt::to_array<dakt::pair<VkColorSpaceKHR, VkColorSpaceKHR>>({
 {VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT,         VK_COLOR_SPACE_HDR10_ST2084_EXT},
 {        VK_COLOR_SPACE_HDR10_ST2084_EXT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT},
});

// Formats that can be used in place of each other, in ascending order of quality

constexpr auto kSrgbFormats         = dakt::to_array<VkFormat>({
 VK_FORMAT_B5G5R5A1_UNORM_PACK16,
 VK_FORMAT_R5G5B5A1_UNORM_PACK16,
 VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR,
 VK_FORMAT_R5G6B5_UNORM_PACK16,
 VK_FORMAT_B5G6R5_UNORM_PACK16,
 VK_FORMAT_R8G8B8A8_UNORM,
 VK_FORMAT_B8G8R8A8_UNORM,
 VK_FORMAT_A8B8G8R8_UNORM_PACK32,
 VK_FORMAT_A2R10G10B10_UNORM_PACK32,
 VK_FORMAT_A2B10G10R10_UNORM_PACK32,
 VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,
 VK_FORMAT_R16G16B16A16_UNORM,
 VK_FORMAT_R16G16B16A16_SFLOAT,
});

constexpr auto kHdr10Formats        = dakt::to_array<VkFormat>({
 VK_FORMAT_A2R10G10B10_UNORM_PACK32,
 VK_FORMAT_A2B10G10R10_UNORM_PACK32,
 VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,
 VK_FORMAT_R16G16B16A16_UNORM,
 VK_FORMAT_R16G16B16A16_SFLOAT,
});

constexpr auto kScRgbFormats        = dakt::to_array<VkFormat>({
 VK_FORMAT_R16G16B16A16_SFLOAT,
});

/// @brief Retrieves the last submission error, which reports a lost device
[[nodiscard]] auto getDeviceStatus(const SwvkDevice& device) noexcept -> VkResult {
  return device.getDeviceStatus();
}

/// @returns The formats that can be used in a color space, empty if it is not known
[[nodiscard]] auto getCompatibleFormats(VkColorSpaceKHR colorSpace) noexcept
  -> dakt::span<const VkFormat> {
  switch (colorSpace) {
    case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR      : return kSrgbFormats;
    case VK_COLOR_SPACE_HDR10_ST2084_EXT        : return kHdr10Formats;
    case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT: return kScRgbFormats;
    default                                     : return {};
  }
}

[[nodiscard]] auto hasColorSpace(dakt::span<const VkSurfaceFormatKHR> supported,
                                 VkColorSpaceKHR                      colorSpace) -> bool {
  return dakt::ranges::contains(supported, colorSpace, &VkSurfaceFormatKHR::colorSpace);
}

[[nodiscard]] auto pickColorSpace(dakt::span<const VkSurfaceFormatKHR> supported,
                                  VkColorSpaceKHR                      desired) -> VkColorSpaceKHR {
  if (hasColorSpace(supported, desired)) {
    return desired;
  }

  for (const auto& [Wanted, Fallback] : kColorSpaceFallbacks) {
    if (Wanted == desired && hasColorSpace(supported, Fallback)) {
      return Fallback;
    }
  }

  const bool bUseSrgb =
    supported.empty() || hasColorSpace(supported, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
  const VkColorSpaceKHR Fallback =
    bUseSrgb ? VK_COLOR_SPACE_SRGB_NONLINEAR_KHR : supported.front().colorSpace;

  Logger::warn(str::format("No fallback color space found for ", desired, ", using ", Fallback));
  return Fallback;
}

[[nodiscard]] auto pickFormat(dakt::span<const VkSurfaceFormatKHR> supported,
                              VkColorSpaceKHR                      colorSpace,
                              VkFormat                             format) -> VkFormat {
  const auto IsSupported = [supported, colorSpace](VkFormat candidate) -> bool {
    return dakt::ranges::any_of(
      supported, [colorSpace, candidate](const VkSurfaceFormatKHR& entry) -> bool {
        return entry.colorSpace == colorSpace && entry.format == candidate;
      });
  };

  // Some third-party overlays don't handle sRGB image formats correctly, so use the corresponding
  // UNORM format instead.
  if (const VkFormat Unorm = vk::getSrgbFormatPair(format).first; Unorm != VK_FORMAT_UNDEFINED) {
    format = Unorm;
  }

  // If the desired format is supported natively, use it
  if (IsSupported(format)) {
    return format;
  }

  VkFormat fallback = VK_FORMAT_UNDEFINED;

  for (const VkSurfaceFormatKHR& entry : supported) {
    if (entry.colorSpace == colorSpace) {
      fallback = entry.format;
      break;
    }
  }

  // Otherwise, find a supported format for the color space: the first one that is at least as good
  // as the desired format, or else the best one
  const dakt::span<const VkFormat> Compatible = getCompatibleFormats(colorSpace);

  if (Compatible.empty()) {
    return fallback;
  }

  bool desiredFound = false;

  for (const VkFormat Candidate : Compatible) {
    desiredFound = desiredFound || Candidate == format;

    if (IsSupported(Candidate)) {
      fallback = Candidate;

      if (desiredFound) {
        break;
      }
    }
  }

  if (!desiredFound && format != VK_FORMAT_UNDEFINED) {
    Logger::warn(str::format("Desired format ",
                             format,
                             " not in compatibility list for ",
                             colorSpace,
                             ", using ",
                             fallback));
  }

  return fallback;
}

/// @brief Hides errors that the application cannot do anything about
[[nodiscard]] auto softError(VkResult status) noexcept -> VkResult {
  // Don't return these as an error state to the caller. The app can't do much anyway, so just
  // pretend that we don't have a valid swap chain and move on. An alternative would be to handle
  // errors in a loop, however this may also not be desireable since it could stall the app
  // indefinitely in case the surface is in a weird state.
  if (status == VK_ERROR_SURFACE_LOST_KHR || status == VK_ERROR_OUT_OF_DATE_KHR) {
    return VK_NOT_READY;
  }

  return status;
}

[[nodiscard]] auto isFifoMode(VkPresentModeKHR mode) noexcept -> bool {
  return mode == VK_PRESENT_MODE_FIFO_KHR || mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR;
}

/// @returns A number of tenths with one decimal
[[nodiscard]] auto formatTenths(uint64t tenths) -> dakt::string {
  return str::format(tenths / kTenths, ".", tenths % kTenths);
}

/// @returns Current value of the host clock
[[nodiscard]] auto getHostTime() noexcept -> uint64t {
  return static_cast<uint64t>(HighResolutionClock::getCounter());
}

/// @returns A duration in ticks of the host clock
[[nodiscard]] auto getHostTicks(uint64t ns) noexcept -> uint64t {
  return static_cast<uint64t>(
    HighResolutionClock::getTicks(dakt::chrono::nanoseconds(static_cast<int64t>(ns))));
}

[[nodiscard]] auto getHostTimePoint(uint64t ticks) noexcept -> HighResolutionClock::time_point {
  return HighResolutionClock::getTimeFromCounter(static_cast<int64t>(ticks));
}

/// @brief Waits until the target time of a frame
/// @returns @c false if the frame has no usable target time
auto waitUntilFrameTargetTime(const PresenterFrame& frame) -> bool {
  constexpr dakt::chrono::milliseconds kMaxWait(500);

  if (frame.targetTimeHost == 0U) {
    return false;
  }

  const auto Now    = HighResolutionClock::now();
  const auto Target = getHostTimePoint(frame.targetTimeHost);

  if (Now >= Target) {
    return true;
  }

  // If we are supposed to wait for an extremely long duration, something is probably off with our
  // timestamps...
  const auto Wait = dakt::chrono::duration_cast<dakt::chrono::milliseconds>(Target - Now);

  if (Wait > kMaxWait) {
    Logger::error(str::format(
      "Presenter: Target frame time is ", Wait.count(), " ms into the future, skipping wait."));
    return false;
  }

  Sleep::sleepUntil(Now, Target);
  return true;
}

/// @returns The reference time of a time domain, or 0 if it is not known
[[nodiscard]] auto getReferenceTime(const PresenterTimeDomainInfo& info,
                                    const PresenterTimeDomain&     domain) noexcept -> uint64t {
  uint64t result = 0U;

  for (const PresenterTimeDomain& known : info.domains) {
    if (known.timeDomain == domain.timeDomain && known.timeDomainId == domain.timeDomainId) {
      result = known.referenceTime;
    }
  }

  return result;
}

/// @returns Whether timestamps are current on this driver, so that our own time can replace them
[[nodiscard]] auto isTrustedCalibrationDriver(VkDriverId driver) noexcept -> bool {
  switch (driver) {
    case VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA:
    case VK_DRIVER_ID_MESA_RADV:
    case VK_DRIVER_ID_MESA_LLVMPIPE:
    case VK_DRIVER_ID_MESA_TURNIP:
    case VK_DRIVER_ID_MESA_NVK:
    case VK_DRIVER_ID_NVIDIA_PROPRIETARY    : return true;
    default                                 : return false;
  }
}

/// Largest deviation of calibrated timestamps that is accepted, in nanoseconds
constexpr uint64t kMaxCalibrationDeviation = 1'500'000U;

} // namespace

struct Presenter::SurfaceSupport {
    VkSurfaceCapabilities2KHR capabilities =
      vk::makeStruct<VkSurfaceCapabilities2KHR>(VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR);
    bool presentId2                       = false;
    bool presentWait2                     = false;

    // All of these are off unless present IDs are supported as well
    VkPresentStageFlagsEXT timingStages   = 0U;
    bool                   absoluteTiming = false;
    bool                   relativeTiming = false;
};

struct Presenter::PresentModes {
    /// Modes without and with vertical synchronization. Empty if the mode cannot be changed.
    dakt::vector<VkPresentModeKHR> dynamic;
    /// Those of the dynamic modes that can be used with the initial mode
    dakt::vector<VkPresentModeKHR> compatible;

    uint32t                        minImageCount = 0U;
    uint32t                        maxImageCount = 0U;
};

struct Presenter::FrameTiming {
    PresenterTimingFeedback target;
    uint64t                 deadlineHost = 0U;
    VkPresentTimingInfoEXT  info =
      vk::makeStruct<VkPresentTimingInfoEXT>(VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT);
};

Presenter::Presenter(Rc<SwvkDevice>       device,
                     Rc<sync::Signal>     signal,
                     const PresenterDesc& desc,
                     PresenterSurfaceProc proc)
    : m_device(dakt::move(device))
    , m_signal(dakt::move(signal))
    , m_vki(m_device->vki())
    , m_vkd(m_device->vkd())
    , m_surface_proc(dakt::move(proc)) {
  // Only enable FSE if the user explicitly opts in. On Windows, FSE is required to support VRR or
  // HDR, but blocks alt-tabbing or overlapping windows, which breaks a number of games.
  if (m_device->config().allowFse) {
    m_fullscreen_mode = VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT;
  }

  // KHR and EXT variants of this extension are completely identical
  m_has_swapchain_maintenance1 =
    m_device->features().khrSwapchainMaintenance1.swapchainMaintenance1
    != VK_FALSE
    || m_device->features().extSwapchainMaintenance1.swapchainMaintenance1
    != VK_FALSE;

  // Gamescope WSI is currently broken and doesn't properly signal the present fence if
  // presentation is queued but fails.
  m_has_gamescope_fence_signal_bug = env::getEnvVar("ENABLE_GAMESCOPE_WSI") == "1";

  // NV reportely does not signal the present fence when the report queue is full.
  m_has_nvidia_fence_signal_bug =
    m_device->adapter()->matchesDriver(VK_DRIVER_ID_NVIDIA_PROPRIETARY);

  // Create Vulkan surface immediately if possible, but ignore certain errors since the app window
  // may still be in use in some way at this point, e.g. by a different device. Comes last: the
  // destructor does not run if something throws.
  if (!desc.deferSurfaceCreation) {
    const VkResult Status = createSurface();

    if (Status != VK_SUCCESS && Status != VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) {
      throw SwvkError(str::format("Failed to create Vulkan surface: ", Status));
    }
  }
}

Presenter::~Presenter() {
  try {
    destroySwapchain();
    destroySurface();

    if (m_frame_thread.joinable()) {
      // A frame ID of 0 stops the thread
      pushFrame(PresenterFrame());
      m_frame_thread.join();
    }
  } catch (...) {
    // The thread would go on using this object
    dakt::terminate();
  }
}

auto Presenter::waitForPendingPresent(ConditionVariable::Lock& lock) -> VkResult {
  // Nobody notifies us when the device is lost: the submission queue then skips the present, and it
  // cannot lock our mutex, because we may hold that while we wait for the queue to become idle.
  constexpr dakt::chrono::milliseconds kStatusInterval(20);

  VkResult                             status = getDeviceStatus(*m_device);

  while (m_present_pending && status >= 0) {
    m_surface_cond.waitFor(lock, kStatusInterval);
    status = getDeviceStatus(*m_device);
  }

  return status;
}

auto Presenter::acquireVulkanImage(uint64t timeoutNs) -> VkResult {
  PresenterSync& sync   = m_semaphores.at(m_frame_index);

  const int64t   Start  = SwvkFrameLog::now();
  const bool     bReady = waitForSwapchainFence(sync, timeoutNs);
  const int64t   Ready  = SwvkFrameLog::now();
  m_call_times.fence    = Ready - Start;

  if (!bReady) {
    return VK_TIMEOUT;
  }

  const VkResult Status = m_vkd->vkAcquireNextImageKHR(
    m_vkd->device(), m_swapchain, timeoutNs, sync.acquire, VK_NULL_HANDLE, &m_image_index);
  m_call_times.acquire = SwvkFrameLog::now() - Ready;
  return Status;
}

auto Presenter::acquireNextImage(PresenterSync& sync, Rc<SwvkImage>& image) -> VkResult {
  ConditionVariable::Lock lock(m_surface_mutex);

  // Don't acquire more than one image at a time
  if (const VkResult Status = waitForPendingPresent(lock); Status < 0) {
    return Status;
  }

  // Ensure that the swap chain gets recreated if it is dirty
  const bool bHadSwapchain = m_swapchain != VK_NULL_HANDLE;

  updateSwapChain();

  // Don't acquire if we already did so after present
  if (m_acquire_status == VK_NOT_READY && m_swapchain != VK_NULL_HANDLE) {
    m_acquire_status = acquireVulkanImage(kDisplayTimeoutNs);
  } else if (m_acquire_status == VK_TIMEOUT && m_swapchain != VK_NULL_HANDLE) {
    m_acquire_status = acquireVulkanImage(kStalledTimeoutNs);
  }

  // The display still has all images. Leave this frame out, a new swap chain would not help.
  if (m_acquire_status == VK_TIMEOUT) {
    return VK_NOT_READY;
  }

  // This is a normal occurence, but may be useful for debugging purposes in case WSI goes wrong
  // somehow.
  if (m_acquire_status != VK_SUCCESS && m_swapchain != VK_NULL_HANDLE) {
    Logger::info(str::format("Presenter: Got ", m_acquire_status, ", recreating swapchain"));
  }

  // If the swap chain is out of date, recreate it and retry. It is possible that we do not get a
  // new swap chain here, e.g. because the window is minimized.
  if (m_acquire_status != VK_SUCCESS || m_swapchain == VK_NULL_HANDLE) {
    const VkResult Status = recreateSwapChain();

    if (Status == VK_NOT_READY && bHadSwapchain) {
      Logger::info("Presenter: Surface does not allow swapchain creation.");
    }

    if (Status != VK_SUCCESS) {
      return softError(Status);
    }

    m_acquire_status = acquireVulkanImage(kDisplayTimeoutNs);

    if (m_acquire_status == VK_TIMEOUT) {
      return VK_NOT_READY;
    }

    if (m_acquire_status < 0) {
      Logger::info(str::format("Presenter: Got ", m_acquire_status, " from fresh swapchain"));
      return softError(m_acquire_status);
    }
  }

  // We know that there won't be a present in flight at this point
  applyHdrMetadata();
  updateDynamicPresentMode();

  // Return relevant Vulkan objects for the acquired image
  sync              = m_semaphores.at(m_frame_index);
  image             = m_images.at(m_image_index);

  m_present_pending = true;
  return m_acquire_status;
}

auto Presenter::isImageReady() -> bool {
  const dakt::scoped_lock Lock(m_surface_mutex);
  return !m_present_pending
         && !m_dirty_surface
         && !m_dirty_swapchain
         && m_acquire_status
         == VK_SUCCESS
         && !isFifoMode(m_present_mode);
}

void Presenter::applyHdrMetadata() {
  if (!m_hdr_metadata_dirty || !m_hdr_metadata) {
    return;
  }

  m_hdr_metadata_dirty = false;

  if (m_device->features().extHdrMetadata != VK_FALSE) {
    m_vkd->vkSetHdrMetadataEXT(m_vkd->device(), 1U, &m_swapchain, &*m_hdr_metadata);
  }
}

void Presenter::updateDynamicPresentMode() {
  // Set dynamic present mode for the next frame if possible
  if (m_dynamic_modes.empty()) {
    return;
  }

  const VkPresentModeKHR Mode = m_dynamic_modes.at(m_preferred_sync_interval != 0U ? 1U : 0U);

  if (m_present_mode != Mode) {
    m_present_mode = Mode;
    Logger::info(str::format("Presenter: Changing present mode: ", m_present_mode));
  }
}

auto Presenter::prepareFrameTiming(uint64t frameId) -> FrameTiming {
  const dakt::scoped_lock Lock(m_timing_mutex);

  FrameTiming             timing;
  timing.target = computeFrameTargetTime(frameId);

  if (timing.target.presentTimeHost != 0U) {
    timing.deadlineHost =
      timing.target.presentTimeHost + getHostTicks(m_timing_mode.frameIntervalNs);
  }

  // Present timing isn't useful with Immediate or Mailbox. Mailbox can also lead to the report
  // queue overflowing when running significantly above display refresh, so don't bother with report
  // timing.
  if (!isFifoMode(m_present_mode) || m_timing_mode.presentStage == 0U) {
    return timing;
  }

  timing.info.timeDomainId        = m_timing_mode.timeDomainId;
  timing.info.presentStageQueries = m_timing_mode.presentStage;

  // Try to avoid overflowing the driver-internal report queue. We can still work with the existing
  // reports for a short period of time, though.
  if (m_report_queue_add_id >= m_report_queue_take_id + kFrameQueueSize) {
    Logger::warn("Presenter: Report queue overflow");
    timing.info.presentStageQueries = 0U;
  }

  if (m_timing_mode.relativeTiming) {
    timing.info.flags      |= VK_PRESENT_TIMING_INFO_PRESENT_AT_RELATIVE_TIME_BIT_EXT;
    timing.info.targetTime  = m_timing_mode.frameIntervalNs;
    timing.info.targetTimeDomainPresentStage = m_timing_mode.presentStage;
  } else if (m_timing_mode.absoluteTiming && timing.target.presentTimeLocal != 0U) {
    timing.info.targetTime                   = timing.target.presentTimeLocal;
    timing.info.targetTimeDomainPresentStage = m_timing_mode.presentStage;

    if (m_timing_display_info && !m_timing_display_info->isVariableRefresh) {
      timing.info.flags |= VK_PRESENT_TIMING_INFO_PRESENT_AT_NEAREST_REFRESH_CYCLE_BIT_EXT;
    }
  }

  return timing;
}

auto Presenter::willSignalFence(VkResult status) const noexcept -> bool {
  if (!m_has_swapchain_maintenance1) {
    return false;
  }

  if (m_has_nvidia_fence_signal_bug && status == VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT) {
    return false;
  }

  if (m_has_gamescope_fence_signal_bug) {
    return status >= 0;
  }

  // Spec says that 'queue' operations, i.e. the semaphore and fence signals, still happen if
  // present fails with normal swapchain errors, such as OUT_OF_DATE or SURFACE_LOST.
  return status
         != VK_ERROR_OUT_OF_DEVICE_MEMORY
         && status
         != VK_ERROR_OUT_OF_HOST_MEMORY
         && status
         != VK_ERROR_DEVICE_LOST;
}

auto Presenter::presentImage(uint64t frameId) -> VkResult {
  PresenterSync&    currSync  = m_semaphores.at(m_frame_index);

  const FrameTiming Timing    = prepareFrameTiming(frameId);

  auto              presentId = vk::makeStruct<VkPresentIdKHR>(VK_STRUCTURE_TYPE_PRESENT_ID_KHR);
  presentId.swapchainCount    = 1U;
  presentId.pPresentIds       = &frameId;

  auto presentId2             = vk::makeStruct<VkPresentId2KHR>(VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR);
  presentId2.swapchainCount   = 1U;
  presentId2.pPresentIds      = &frameId;

  auto timingsInfo =
    vk::makeStruct<VkPresentTimingsInfoEXT>(VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT);
  timingsInfo.swapchainCount = 1U;
  timingsInfo.pTimingInfos   = &Timing.info;

  auto modeInfo              = vk::makeStruct<VkSwapchainPresentModeInfoKHR>(
    VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR);
  modeInfo.swapchainCount = 1U;
  modeInfo.pPresentModes  = &m_present_mode;

  auto fenceInfo          = vk::makeStruct<VkSwapchainPresentFenceInfoKHR>(
    VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR);
  fenceInfo.swapchainCount = 1U;
  fenceInfo.pFences        = &currSync.fence;

  auto info                = vk::makeStruct<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
  info.waitSemaphoreCount  = 1U;
  info.pWaitSemaphores     = &currSync.present;
  info.swapchainCount      = 1U;
  info.pSwapchains         = &m_swapchain;
  info.pImageIndices       = &m_image_index;

  if (frameId != 0U && m_has_present_id) {
    if (m_device->features().khrPresentId2.presentId2 != VK_FALSE) {
      presentId2.pNext = dakt::exchange(info.pNext, &presentId2);
    } else {
      presentId.pNext = dakt::exchange(info.pNext, &presentId);
    }

    if (Timing.info.presentStageQueries != 0U || Timing.info.targetTimeDomainPresentStage != 0U) {
      timingsInfo.pNext = dakt::exchange(info.pNext, &timingsInfo);
    }
  }

  if (m_has_swapchain_maintenance1) {
    modeInfo.pNext  = dakt::exchange(info.pNext, &modeInfo);
    fenceInfo.pNext = dakt::exchange(info.pNext, &fenceInfo);
  }

  // Other threads must not do anything meanwhile that the driver would let them wait for
  SwvkMemoryAllocator& allocator = m_device->objects().memoryManager();
  allocator.setPresenting(true);

  const int64t   Start  = SwvkFrameLog::now();
  const VkResult Status = m_vkd->vkQueuePresentKHR(m_device->queues().graphics.queueHandle, &info);
  m_call_times          = {.present = SwvkFrameLog::now() - Start};

  allocator.setPresenting(false);

  // Maintain valid state if presentation succeeded, even if we want to recreate the swapchain.
  currSync.fenceSignaled = willSignalFence(Status);

  if (Status >= 0) {
    m_acquire_status  = VK_NOT_READY;

    m_frame_index    += 1U;
    m_frame_index    %= static_cast<uint32t>(m_semaphores.size());

    if (Timing.info.presentStageQueries != 0U) {
      m_report_queue_add_id = frameId;
    }
  }

  // Add frame to waiter queue with current properties. Without a thread that takes it out again it
  // would stay there forever, and a frame ID of 0 would stop the thread.
  if (frameId != 0U && m_frame_thread.joinable()) {
    pushFrame({
     .frameId        = frameId,
     .mode           = m_present_mode,
     .result         = Status,
     .targetTimeHost = Timing.target.presentTimeHost,
     .deadlineHost   = Timing.deadlineHost,
     .timingDomainId = Timing.info.timeDomainId,
     .targetStage    = Timing.info.targetTimeDomainPresentStage,
     .stageQueries   = Timing.info.presentStageQueries,
    });
  }

  // On a successful present, try to acquire next image already, in order to hide potential delays
  // from the application thread.
  if (Status == VK_SUCCESS) {
    m_acquire_status = acquireVulkanImage(kDisplayTimeoutNs);
  }

  // Recreate the swapchain on the next acquire, even if we get suboptimal. There is no guarantee
  // that suboptimal state is returned by both functions.
  const dakt::scoped_lock Lock(m_surface_mutex);

  if (Status != VK_SUCCESS) {
    Logger::info(str::format("Presenter: Got ", Status, ", recreating swapchain"));

    m_dirty_swapchain = true;
  }

  m_present_pending = false;

  m_surface_cond.notifyOne();
  return Status;
}

void Presenter::skipFrame(uint64t frameId) {
  // The thread completes it in order with the frames before. An error keeps it from waiting for the
  // display.
  if (frameId != 0U && m_frame_thread.joinable()) {
    PresenterFrame frame;
    frame.frameId = frameId;
    frame.result  = VK_ERROR_DEVICE_LOST;
    pushFrame(frame);
  }
}

void Presenter::signalFrame(uint64t frameId) {
  if (m_signal == nullptr || frameId == 0U) {
    return;
  }

  bool canSignal = false;

  {
    const dakt::scoped_lock Lock(m_frame_mutex);

    m_last_signaled = frameId;
    canSignal       = m_last_completed >= frameId;
  }

  if (canSignal) {
    m_signal->signal(frameId);
  }
}

auto Presenter::supportsColorSpace(VkColorSpaceKHR colorSpace) -> bool {
  const dakt::scoped_lock Lock(m_surface_mutex);

  if (m_surface == VK_NULL_HANDLE && createSurface() != VK_SUCCESS) {
    return false;
  }

  dakt::vector<VkSurfaceFormatKHR> surfaceFormats;

  if (getSupportedFormats(surfaceFormats) != VK_SUCCESS) {
    return false;
  }

  if (hasColorSpace(surfaceFormats, colorSpace)) {
    return true;
  }

  return dakt::ranges::any_of(
    kColorSpaceFallbacks, [&surfaceFormats, colorSpace](const auto& fallback) -> bool {
      return fallback.first == colorSpace && hasColorSpace(surfaceFormats, fallback.second);
    });
}

void Presenter::invalidateSurface() {
  const dakt::scoped_lock Lock(m_surface_mutex);

  m_dirty_surface = true;
}

void Presenter::destroyResources() {
  ConditionVariable::Lock lock(m_surface_mutex);

  waitForPendingPresent(lock);

  destroySwapchain();
  destroySurface();
}

void Presenter::setSyncInterval(uint32t syncInterval) {
  const dakt::scoped_lock Lock(m_surface_mutex);

  // Normalize sync interval for present modes. We currently cannot support anything other than 1
  // natively anyway.
  syncInterval = dakt::min(syncInterval, 1U);

  if (m_preferred_sync_interval != syncInterval) {
    m_preferred_sync_interval = syncInterval;

    if (m_dynamic_modes.empty()) {
      m_dirty_swapchain = true;
    }
  }
}

void Presenter::setFrameRateLimit(double frameRate) {
  const dakt::scoped_lock Lock(m_timing_mutex);

  if (m_frame_rate_limit == frameRate) {
    return;
  }

  if (frameRate == 0.0) {
    Logger::info("Presenter: Disabling frame rate limiter.");
  } else {
    const auto Tenths = static_cast<uint64t>(dakt::abs(frameRate * static_cast<double>(kTenths)));
    Logger::info(
      str::format("Presenter: Enabling frame rate limiter (", formatTenths(Tenths), " FPS)"));
  }

  m_frame_rate_limit = frameRate;
  updateTimingMode();
}

void Presenter::setSurfaceFormat(VkSurfaceFormatKHR format) {
  const dakt::scoped_lock Lock(m_surface_mutex);

  if (m_preferred_format.format
      != format.format
      || m_preferred_format.colorSpace
      != format.colorSpace) {
    m_preferred_format = format;
    m_dirty_swapchain  = true;
  }
}

void Presenter::setSurfaceExtent(VkExtent2D extent) {
  const dakt::scoped_lock Lock(m_surface_mutex);

  if (m_preferred_extent != extent) {
    m_preferred_extent = extent;
    m_dirty_swapchain  = true;
  }
}

void Presenter::setHdrMetadata(const VkHdrMetadataEXT& hdrMetadata) {
  const dakt::scoped_lock Lock(m_surface_mutex);

  if (hdrMetadata.sType != VK_STRUCTURE_TYPE_HDR_METADATA_EXT) {
    m_hdr_metadata = dakt::nullopt;
    return;
  }

  if (hdrMetadata.pNext != nullptr) {
    Logger::warn("Presenter: HDR metadata extensions not currently supported.");
  }

  m_hdr_metadata        = hdrMetadata;
  m_hdr_metadata->pNext = nullptr;

  m_hdr_metadata_dirty  = true;
}

auto Presenter::queryPresentTiming() -> PresenterTimingFeedback {
  return updatePresentTimingFeedback(0U, 0U);
}

auto Presenter::recreateSwapChain() -> VkResult {
  const SwvkFrameEventTimer Timer(m_device->diagnostics(), SwvkFrameEvent::kSwapChain, "");

  VkResult                  status = VK_SUCCESS;

  if (m_swapchain != VK_NULL_HANDLE) {
    destroySwapchain();
  }

  if (m_surface != VK_NULL_HANDLE) {
    status = createSwapChain();

    if (status == VK_ERROR_SURFACE_LOST_KHR) {
      destroySurface();
    }
  }

  if (m_surface == VK_NULL_HANDLE) {
    status = createSurface();

    if (status == VK_SUCCESS) {
      status = createSwapChain();
    }
  }

  return status;
}

void Presenter::updateSwapChain() {
  if (m_dirty_surface || m_dirty_swapchain) {
    destroySwapchain();
    m_dirty_swapchain = false;
  }

  if (m_dirty_surface) {
    destroySurface();
    m_dirty_surface = false;
  }
}

auto Presenter::createSwapChain() -> VkResult {
  const VkResult Status = createSwapChainObjects();

  // Do not keep a swap chain without images or semaphores, which could not be used
  if (Status != VK_SUCCESS && m_swapchain != VK_NULL_HANDLE) {
    destroySwapchain();
  }

  return Status;
}

auto Presenter::createSwapChainObjects() -> VkResult {
  // Query surface capabilities. Some properties might have changed, including the size limits and
  // supported present modes, so we'll just query everything again.
  SurfaceSupport support;

  if (const VkResult Status = querySurfaceSupport(support); Status != VK_SUCCESS) {
    return Status;
  }

  const VkSurfaceCapabilitiesKHR& caps = support.capabilities.surfaceCapabilities;

  // Select image extent based on current surface capabilities, and return immediately if we cannot
  // create an actual swap chain.
  const VkExtent2D Extent              = pickImageExtent(caps, m_preferred_extent);

  if (Extent.width == 0U || Extent.height == 0U) {
    return VK_NOT_READY;
  }

  // Select format based on swap chain properties
  dakt::vector<VkSurfaceFormatKHR> formats;

  if (const VkResult Status = getSupportedFormats(formats); Status != VK_SUCCESS) {
    return Status;
  }

  const VkSurfaceFormatKHR SurfaceFormat = pickSurfaceFormat(formats, m_preferred_format);

  // Select a present mode for the current sync interval. As for the minimum image count, start with
  // the most generic value that works with all present modes.
  PresentModes modes;
  modes.minImageCount = caps.minImageCount;
  modes.maxImageCount = caps.maxImageCount;

  if (const VkResult Status = selectPresentModes(modes); Status != VK_SUCCESS) {
    return Status;
  }

  selectTimingStage(support);

  auto swapInfo =
    vk::makeStruct<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
  swapInfo.surface          = m_surface;
  swapInfo.minImageCount    = pickImageCount(modes.minImageCount, modes.maxImageCount);
  swapInfo.imageFormat      = SurfaceFormat.format;
  swapInfo.imageColorSpace  = SurfaceFormat.colorSpace;
  swapInfo.imageExtent      = Extent;
  swapInfo.imageArrayLayers = 1U;
  swapInfo.imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  swapInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  swapInfo.preTransform     = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  swapInfo.compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  swapInfo.presentMode      = m_present_mode;
  swapInfo.clipped          = VK_TRUE;

  // Set up a mutable swap chain if there is an sRGB version of the format
  if (m_device->features().khrSwapchainMutableFormat
      != VK_FALSE
      && vk::getSrgbFormatPair(SurfaceFormat.format).second
      != VK_FORMAT_UNDEFINED) {
    swapInfo.flags |= VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
  }

  if (support.presentId2) {
    swapInfo.flags |= VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR;
  }

  if (support.presentWait2) {
    swapInfo.flags |= VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR;
  }

  if (m_timing_mode.presentStage != 0U) {
    swapInfo.flags |= VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT;
  }

  if (const VkResult Status = createVulkanSwapchain(swapInfo, modes); Status != VK_SUCCESS) {
    return Status;
  }

  // Import actual swap chain images
  if (const VkResult Status = importSwapImages(swapInfo); Status != VK_SUCCESS) {
    return Status;
  }

  if (const VkResult Status = createSemaphores(); Status != VK_SUCCESS) {
    return Status;
  }

  // Invalidate indices
  m_image_index    = 0U;
  m_frame_index    = 0U;

  m_dynamic_modes  = dakt::move(modes.dynamic);

  // Set up feature support for present wait / id, and launch sync thread as necessary
  m_has_present_id = support.presentId2 || m_device->features().khrPresentId.presentId != VK_FALSE;
  m_has_present_wait =
    support.presentWait2 || m_device->features().khrPresentWait.presentWait != VK_FALSE;

  if (m_signal != nullptr && !m_frame_thread.joinable()) {
    m_frame_thread = Thread([this] -> void { runFrameThread(); });
  }

  // Set up initial present timing state
  if (m_timing_mode.presentStage != 0U) {
    m_vkd->vkSetSwapchainPresentTimingQueueSizeEXT(
      m_vkd->device(), m_swapchain, static_cast<uint32t>(kFrameQueueSize));

    updateDisplayTiming();

    updateTimingDomains();
    recalibrateTimeDomains();
  }

  updateTimingMode();
  return VK_SUCCESS;
}

auto Presenter::getSurfaceInfo(VkSurfaceFullScreenExclusiveInfoEXT& fullScreenInfo) const
  -> VkPhysicalDeviceSurfaceInfo2KHR {
  fullScreenInfo = vk::makeStruct<VkSurfaceFullScreenExclusiveInfoEXT>(
    VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT);
  fullScreenInfo.fullScreenExclusive = m_fullscreen_mode;

  auto surfaceInfo                   = vk::makeStruct<VkPhysicalDeviceSurfaceInfo2KHR>(
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR);
  surfaceInfo.surface = m_surface;

  if (m_device->features().extFullScreenExclusive != VK_FALSE) {
    surfaceInfo.pNext = &fullScreenInfo;
  }

  return surfaceInfo;
}

auto Presenter::querySurfaceSupport(SurfaceSupport& support) const -> VkResult {
  const SwvkDeviceFeatures&           features       = m_device->features();

  VkSurfaceFullScreenExclusiveInfoEXT fullScreenInfo = {};
  const auto                          SurfaceInfo    = getSurfaceInfo(fullScreenInfo);

  auto timingCaps = vk::makeStruct<VkPresentTimingSurfaceCapabilitiesEXT>(
    VK_STRUCTURE_TYPE_PRESENT_TIMING_SURFACE_CAPABILITIES_EXT);
  auto presentWait2Caps = vk::makeStruct<VkSurfaceCapabilitiesPresentWait2KHR>(
    VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR);
  auto presentId2Caps = vk::makeStruct<VkSurfaceCapabilitiesPresentId2KHR>(
    VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR);
  auto caps =
    vk::makeStruct<VkSurfaceCapabilities2KHR>(VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR);

  if (features.khrPresentId2.presentId2 != VK_FALSE) {
    presentId2Caps.pNext = dakt::exchange(caps.pNext, &presentId2Caps);

    if (features.khrPresentWait2.presentWait2 != VK_FALSE) {
      presentWait2Caps.pNext = dakt::exchange(caps.pNext, &presentWait2Caps);
    }

    if (features.extPresentTiming.presentTiming != VK_FALSE) {
      timingCaps.pNext = dakt::exchange(caps.pNext, &timingCaps);
    }
  }

  VkResult status = VK_SUCCESS;

  if (m_device->instance()->extensions().khrGetSurfaceCapabilities2.specVersion != 0U) {
    status = m_vki->vkGetPhysicalDeviceSurfaceCapabilities2KHR(
      m_device->adapter()->handle(), &SurfaceInfo, &caps);
  } else {
    status = m_vki->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
      m_device->adapter()->handle(), m_surface, &caps.surfaceCapabilities);
  }

  if (status != VK_SUCCESS) {
    Logger::error(str::format("Presenter: Failed to get surface capabilities: ", status));
    return status;
  }

  support.capabilities.surfaceCapabilities = caps.surfaceCapabilities;
  support.presentId2                       = presentId2Caps.presentId2Supported != VK_FALSE;
  support.presentWait2                     = presentWait2Caps.presentWait2Supported != VK_FALSE;

  if (support.presentId2 && timingCaps.presentTimingSupported != VK_FALSE) {
    support.timingStages   = timingCaps.presentStageQueries;
    support.absoluteTiming = timingCaps.presentAtAbsoluteTimeSupported != VK_FALSE;
    support.relativeTiming = timingCaps.presentAtRelativeTimeSupported != VK_FALSE;
  }

  return VK_SUCCESS;
}

auto Presenter::selectPresentModes(PresentModes& modes) -> VkResult {
  dakt::vector<VkPresentModeKHR> supported;

  if (const VkResult Status = getSupportedPresentModes(supported); Status != VK_SUCCESS) {
    return Status;
  }

  const Tristate TearFree = m_device->config().tearFree;
  m_present_mode          = pickPresentMode(supported, m_preferred_sync_interval, TearFree);

  // Check whether we can change present modes dynamically. This may influence the image count as
  // well as further swap chain creation.
  modes.dynamic           = {
   pickPresentMode(supported, 0U, TearFree),
   pickPresentMode(supported, 1U, TearFree),
  };

  if (m_has_swapchain_maintenance1) {
    if (const VkResult Status = queryModeCompatibility(modes); Status != VK_SUCCESS) {
      return Status;
    }

    // If any required mode is not supported for dynamic present mode switching, clear the dynamic
    // mode array.
    if (!dakt::ranges::all_of(modes.dynamic, [&modes](VkPresentModeKHR mode) -> bool {
          return dakt::ranges::contains(modes.compatible, mode);
        })) {
      modes.dynamic.clear();
    }
  } else if (modes.dynamic.front() != modes.dynamic.back()) {
    // If we can't switch modes dynamically, clear the array so that setSyncInterval recreates the
    // swap chain.
    modes.dynamic.clear();
  }

  return VK_SUCCESS;
}

auto Presenter::queryModeCompatibility(PresentModes& modes) const -> VkResult {
  VkSurfaceFullScreenExclusiveInfoEXT fullScreenInfo = {};
  auto                                surfaceInfo    = getSurfaceInfo(fullScreenInfo);

  auto                                presentModeInfo =
    vk::makeStruct<VkSurfacePresentModeKHR>(VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_KHR);
  presentModeInfo.pNext       = surfaceInfo.pNext != nullptr ? &fullScreenInfo : nullptr;
  presentModeInfo.presentMode = m_present_mode;
  surfaceInfo.pNext           = &presentModeInfo;

  auto compatibility          = vk::makeStruct<VkSurfacePresentModeCompatibilityKHR>(
    VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_KHR);
  auto caps =
    vk::makeStruct<VkSurfaceCapabilities2KHR>(VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR);
  caps.pNext                   = &compatibility;

  const auto QueryCapabilities = [this, &surfaceInfo, &caps] -> VkResult {
    const VkResult Status = m_vki->vkGetPhysicalDeviceSurfaceCapabilities2KHR(
      m_device->adapter()->handle(), &surfaceInfo, &caps);

    if (Status != VK_SUCCESS) {
      Logger::error(str::format("Presenter: Failed to get surface capabilities: ", Status));
    }

    return Status;
  };

  // The first call returns the number of modes, the second one the modes
  if (const VkResult Status = QueryCapabilities(); Status != VK_SUCCESS) {
    return Status;
  }

  modes.compatible.resize(compatibility.presentModeCount);
  compatibility.pPresentModes = modes.compatible.data();

  if (const VkResult Status = QueryCapabilities(); Status != VK_SUCCESS) {
    return Status;
  }

  modes.compatible.resize(
    dakt::min<usize>(modes.compatible.size(), compatibility.presentModeCount));

  // Remove modes we don't need for the purpose of finding the minimum image count, as well as for
  // swap chain creation later.
  dakt::erase_if(modes.compatible, [&modes](VkPresentModeKHR mode) -> bool {
    return !dakt::ranges::contains(modes.dynamic, mode);
  });

  modes.minImageCount = 0U;
  caps.pNext          = nullptr;

  for (const VkPresentModeKHR Mode : modes.compatible) {
    presentModeInfo.presentMode = Mode;

    if (const VkResult Status = QueryCapabilities(); Status != VK_SUCCESS) {
      return Status;
    }

    const VkSurfaceCapabilitiesKHR& modeCaps = caps.surfaceCapabilities;
    modes.minImageCount = dakt::max(modes.minImageCount, modeCaps.minImageCount);

    if (modeCaps.maxImageCount != 0U) {
      modes.maxImageCount = modes.maxImageCount != 0U
                              ? dakt::min(modes.maxImageCount, modeCaps.maxImageCount)
                              : modeCaps.maxImageCount;
    }
  }

  return VK_SUCCESS;
}

void Presenter::selectTimingStage(const SurfaceSupport& support) noexcept {
  // Prioritize the latest available stage for absolute timing since we need to correlate with
  // timing reports.
  constexpr auto kAbsoluteStages = dakt::to_array<VkPresentStageFlagBitsEXT>({
   VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT,
   VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT,
   VK_PRESENT_STAGE_REQUEST_DEQUEUED_BIT_EXT,
  });

  constexpr auto kOtherStages    = dakt::to_array<VkPresentStageFlagBitsEXT>({
   VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT,
   VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT,
   VK_PRESENT_STAGE_REQUEST_DEQUEUED_BIT_EXT,
  });

  // Nothing may be left of an earlier attempt that failed
  m_timing_mode                  = PresenterTimingInfo();

  for (const VkPresentStageFlagBitsEXT Stage :
       support.absoluteTiming ? kAbsoluteStages : kOtherStages) {
    if ((support.timingStages & Stage) != 0U) {
      m_timing_mode.presentStage     = Stage;
      m_timing_mode.supportsRelative = support.relativeTiming;
      m_timing_mode.supportsAbsolute = support.absoluteTiming;
      break;
    }
  }
}

auto Presenter::createVulkanSwapchain(VkSwapchainCreateInfoKHR swapInfo, const PresentModes& modes)
  -> VkResult {
  auto fullScreenInfo = vk::makeStruct<VkSurfaceFullScreenExclusiveInfoEXT>(
    VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT);
  fullScreenInfo.fullScreenExclusive = m_fullscreen_mode;

  // Has to come first since its own chain pointer is not const
  if (m_device->features().extFullScreenExclusive != VK_FALSE) {
    swapInfo.pNext = &fullScreenInfo;
  }

  const auto [Unorm, Srgb]      = vk::getSrgbFormatPair(swapInfo.imageFormat);
  const dakt::array ViewFormats = {Unorm, Srgb};

  auto              formatList =
    vk::makeStruct<VkImageFormatListCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO);
  formatList.viewFormatCount = static_cast<uint32t>(ViewFormats.size());
  formatList.pViewFormats    = ViewFormats.data();

  if ((swapInfo.flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) != 0U) {
    formatList.pNext = dakt::exchange(swapInfo.pNext, &formatList);
  }

  auto modeInfo = vk::makeStruct<VkSwapchainPresentModesCreateInfoKHR>(
    VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR);
  modeInfo.presentModeCount = static_cast<uint32t>(modes.compatible.size());
  modeInfo.pPresentModes    = modes.compatible.data();

  if (m_has_swapchain_maintenance1) {
    modeInfo.pNext = dakt::exchange(swapInfo.pNext, &modeInfo);
  }

  dakt::string timing = "no";

  if (m_timing_mode.supportsAbsolute) {
    timing = m_timing_mode.supportsRelative ? "yes (absolute, relative)" : "yes (absolute)";
  } else if (m_timing_mode.supportsRelative) {
    timing = "yes (relative)";
  }

  Logger::info(str::format("Presenter: Actual swapchain properties:"
                           "\n  Format:          ",
                           swapInfo.imageFormat,
                           "\n  Color space:     ",
                           swapInfo.imageColorSpace,
                           "\n  Present mode:    ",
                           swapInfo.presentMode,
                           " (dynamic: ",
                           modes.dynamic.empty() ? "no)" : "yes)",
                           "\n  Buffer size:     ",
                           swapInfo.imageExtent.width,
                           "x",
                           swapInfo.imageExtent.height,
                           "\n  Image count:     ",
                           swapInfo.minImageCount,
                           "\n  Timing:          ",
                           timing));

  if (m_timing_mode.presentStage != 0U) {
    Logger::info(str::format("Presenter: Using present stage ",
                             static_cast<VkPresentStageFlagBitsEXT>(m_timing_mode.presentStage)));
  }

  VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
  const VkResult Status =
    m_vkd->vkCreateSwapchainKHR(m_vkd->device(), &swapInfo, nullptr, &Swapchain);

  if (Status != VK_SUCCESS) {
    Logger::error(str::format("Presenter: Failed to create Vulkan swapchain: ", Status));
    return Status;
  }

  m_swapchain = Swapchain;
  return VK_SUCCESS;
}

auto Presenter::importSwapImages(const VkSwapchainCreateInfoKHR& swapInfo) -> VkResult {
  dakt::vector<VkImage> images;

  if (const VkResult Status = getSwapImages(images); Status != VK_SUCCESS) {
    return Status;
  }

  const auto [Unorm, Srgb]        = vk::getSrgbFormatPair(swapInfo.imageFormat);
  const dakt::array   ViewFormats = {Unorm, Srgb};

  SwvkImageCreateInfo imageInfo;
  imageInfo.type        = VK_IMAGE_TYPE_2D;
  imageInfo.format      = swapInfo.imageFormat;
  imageInfo.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  imageInfo.extent      = {
   .width  = swapInfo.imageExtent.width,
   .height = swapInfo.imageExtent.height,
   .depth  = 1U,
  };
  imageInfo.numLayers  = swapInfo.imageArrayLayers;
  imageInfo.mipLevels  = 1U;
  imageInfo.usage      = swapInfo.imageUsage;
  imageInfo.tiling     = VK_IMAGE_TILING_OPTIMAL;
  imageInfo.layout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  imageInfo.colorSpace = swapInfo.imageColorSpace;
  imageInfo.shared     = VK_TRUE;

  // If possible, expose the image with an sRGB format internally so that it will be used as the
  // default format for composition.
  if ((swapInfo.flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) != 0U) {
    imageInfo.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    imageInfo.viewFormats = ViewFormats;
    imageInfo.format      = Srgb;
  }

  for (usize i = 0U; i < images.size(); i++) {
    const dakt::string DebugName = str::format("Vulkan swap image ", i);
    imageInfo.debugName          = DebugName.c_str();

    Rc<SwvkImage> image =
      m_device->importImage(imageInfo, images[i], VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

    // An imported image only keeps the pointer. This makes it store the name.
    image->setDebugName(DebugName.c_str());

    m_images.push_back(dakt::move(image));
  }

  return VK_SUCCESS;
}

auto Presenter::createSemaphores() -> VkResult {
  // Create one set of semaphores per swap image, as well as a fence that we use to ensure that
  // semaphores are safe to access. Without support for present fences, just give up and allocate
  // extra semaphores. We have no real guarantees when they are safe to access.
  m_semaphores.resize(m_images.size() * (m_has_swapchain_maintenance1 ? 1U : 2U));

  const auto SemaphoreInfo =
    vk::makeStruct<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
  const auto FenceInfo = vk::makeStruct<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);

  for (PresenterSync& sync : m_semaphores) {
    for (VkSemaphore* pSemaphore : {&sync.acquire, &sync.present}) {
      const VkResult Status =
        m_vkd->vkCreateSemaphore(m_vkd->device(), &SemaphoreInfo, nullptr, pSemaphore);

      if (Status != VK_SUCCESS) {
        Logger::error(str::format("Presenter: Failed to create semaphore: ", Status));
        return Status;
      }
    }

    const VkResult Status = m_vkd->vkCreateFence(m_vkd->device(), &FenceInfo, nullptr, &sync.fence);

    if (Status != VK_SUCCESS) {
      Logger::error(str::format("Presenter: Failed to create fence: ", Status));
      return Status;
    }
  }

  return VK_SUCCESS;
}

auto Presenter::getSupportedFormats(dakt::vector<VkSurfaceFormatKHR>& formats) const -> VkResult {
  VkSurfaceFullScreenExclusiveInfoEXT fullScreenInfo = {};
  const auto                          SurfaceInfo    = getSurfaceInfo(fullScreenInfo);
  VkPhysicalDevice                    Adapter        = m_device->adapter()->handle();

  const bool                          bUseSurfaceInfo =
    m_device->instance()->extensions().khrGetSurfaceCapabilities2.specVersion != 0U;

  uint32t  count = 0U;
  VkResult status =
    bUseSurfaceInfo
      ? m_vki->vkGetPhysicalDeviceSurfaceFormats2KHR(Adapter, &SurfaceInfo, &count, nullptr)
      : m_vki->vkGetPhysicalDeviceSurfaceFormatsKHR(Adapter, m_surface, &count, nullptr);

  if (status != VK_SUCCESS) {
    Logger::error(str::format("Presenter: Failed to query surface formats: ", status));
    return status;
  }

  if (bUseSurfaceInfo) {
    dakt::vector<VkSurfaceFormat2KHR> entries(
      count, vk::makeStruct<VkSurfaceFormat2KHR>(VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR));

    status =
      m_vki->vkGetPhysicalDeviceSurfaceFormats2KHR(Adapter, &SurfaceInfo, &count, entries.data());

    formats.clear();

    for (const VkSurfaceFormat2KHR& entry : dakt::span(entries).first(count)) {
      formats.push_back(entry.surfaceFormat);
    }
  } else {
    formats.resize(count);
    status =
      m_vki->vkGetPhysicalDeviceSurfaceFormatsKHR(Adapter, m_surface, &count, formats.data());
    formats.resize(count);
  }

  if (status != VK_SUCCESS) {
    Logger::error(str::format("Presenter: Failed to query surface formats: ", status));
  }

  return status;
}

auto Presenter::getSupportedPresentModes(dakt::vector<VkPresentModeKHR>& modes) const -> VkResult {
  VkSurfaceFullScreenExclusiveInfoEXT fullScreenInfo = {};
  const auto                          SurfaceInfo    = getSurfaceInfo(fullScreenInfo);

  const auto QueryModes = [this, &SurfaceInfo](uint32t& count, VkPresentModeKHR* out) -> VkResult {
    VkPhysicalDevice Adapter = m_device->adapter()->handle();

    const VkResult   Status =
      m_device->features().extFullScreenExclusive != VK_FALSE
        ? m_vki->vkGetPhysicalDeviceSurfacePresentModes2EXT(Adapter, &SurfaceInfo, &count, out)
        : m_vki->vkGetPhysicalDeviceSurfacePresentModesKHR(Adapter, m_surface, &count, out);

    if (Status != VK_SUCCESS) {
      Logger::error(str::format("Presenter: Failed to query present modes: ", Status));
    }

    return Status;
  };

  uint32t count = 0U;

  if (const VkResult Status = QueryModes(count, nullptr); Status != VK_SUCCESS) {
    return Status;
  }

  modes.resize(count);

  const VkResult Status = QueryModes(count, modes.data());
  modes.resize(count);
  return Status;
}

auto Presenter::getSwapImages(dakt::vector<VkImage>& images) const -> VkResult {
  const auto QueryImages = [this](uint32t& count, VkImage* out) -> VkResult {
    const VkResult Status =
      m_vkd->vkGetSwapchainImagesKHR(m_vkd->device(), m_swapchain, &count, out);

    if (Status != VK_SUCCESS) {
      Logger::error(str::format("Presenter: Failed to query swapchain images: ", Status));
    }

    return Status;
  };

  uint32t count = 0U;

  if (const VkResult Status = QueryImages(count, nullptr); Status != VK_SUCCESS) {
    return Status;
  }

  images.resize(count);
  return QueryImages(count, images.data());
}

auto Presenter::pickSurfaceFormat(dakt::span<const VkSurfaceFormatKHR> supported,
                                  VkSurfaceFormatKHR desired) -> VkSurfaceFormatKHR {
  const VkColorSpaceKHR ColorSpace = pickColorSpace(supported, desired.colorSpace);
  const VkFormat        Preferred =
    ColorSpace == desired.colorSpace ? desired.format : VK_FORMAT_UNDEFINED;

  return {.format = pickFormat(supported, ColorSpace, Preferred), .colorSpace = ColorSpace};
}

auto Presenter::pickPresentMode(dakt::span<const VkPresentModeKHR> supported,
                                uint32t                            syncInterval,
                                Tristate tearFree) noexcept -> VkPresentModeKHR {
  const auto IsSupported = [supported](VkPresentModeKHR mode) noexcept -> bool {
    return dakt::ranges::contains(supported, mode);
  };

  if (syncInterval == 0U) {
    if (tearFree != Tristate::kTrue && IsSupported(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
      return VK_PRESENT_MODE_IMMEDIATE_KHR;
    }

    if (IsSupported(VK_PRESENT_MODE_MAILBOX_KHR)) {
      return VK_PRESENT_MODE_MAILBOX_KHR;
    }
  } else if (tearFree == Tristate::kFalse && IsSupported(VK_PRESENT_MODE_FIFO_RELAXED_KHR)) {
    return VK_PRESENT_MODE_FIFO_RELAXED_KHR;
  }

  // Guaranteed to be available
  return VK_PRESENT_MODE_FIFO_KHR;
}

auto Presenter::pickImageExtent(const VkSurfaceCapabilitiesKHR& caps, VkExtent2D desired) noexcept
  -> VkExtent2D {
  if (caps.currentExtent.width != dakt::numeric_limits<uint32t>::max()) {
    return caps.currentExtent;
  }

  return {
   .width  = dakt::clamp(desired.width, caps.minImageExtent.width, caps.maxImageExtent.width),
   .height = dakt::clamp(desired.height, caps.minImageExtent.height, caps.maxImageExtent.height),
  };
}

auto Presenter::pickImageCount(uint32t minImageCount, uint32t maxImageCount) noexcept -> uint32t {
  const uint32t Count = minImageCount + 1U;
  return maxImageCount != 0U ? dakt::min(Count, maxImageCount) : Count;
}

void Presenter::updateTimingDomains() {
  // Reset domain info in case there's an error
  m_timing_domains.reset();

  uint64t                                                 updateCounter = 0U;

  SmallVector<VkTimeDomainKHR, kPresenterTimeDomainCount> domains;
  SmallVector<uint64t, kPresenterTimeDomainCount>         domainIds;

  VkResult                                                status = VK_INCOMPLETE;

  while (status == VK_INCOMPLETE) {
    auto domainInfo = vk::makeStruct<VkSwapchainTimeDomainPropertiesEXT>(
      VK_STRUCTURE_TYPE_SWAPCHAIN_TIME_DOMAIN_PROPERTIES_EXT);

    status = m_vkd->vkGetSwapchainTimeDomainPropertiesEXT(
      m_vkd->device(), m_swapchain, &domainInfo, nullptr);

    if (status != VK_SUCCESS) {
      break;
    }

    domains.resize(domainInfo.timeDomainCount);
    domainIds.resize(domainInfo.timeDomainCount);

    // Fetch update counter now. If the internal counter increases between the first and the second
    // call, we may end up with a different number of available domains, so handle VK_INCOMPLETE
    // returns here and resize the arrays appropriately.
    domainInfo.pTimeDomains   = domains.data();
    domainInfo.pTimeDomainIds = domainIds.data();

    status                    = m_vkd->vkGetSwapchainTimeDomainPropertiesEXT(
      m_vkd->device(), m_swapchain, &domainInfo, &updateCounter);

    domains.resize(domainInfo.timeDomainCount);
    domainIds.resize(domainInfo.timeDomainCount);
  }

  if (status != VK_SUCCESS) {
    Logger::warn(str::format("Presenter: Failed to query swapchain time domains: ", status));
    return;
  }

  // We're guaranteed at least one PRESENT_STAGE_LOCAL domain. Just use that for actual timing
  // purposes and ignore everything else. We will add report time domains on demand.
  PresenterTimeDomainInfo& info = m_timing_domains.emplace();
  info.updateCounter            = updateCounter;

  for (usize i = 0U; i < domains.size(); i++) {
    if (domains[i] == VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT) {
      info.domains.push_back(
        {.timeDomain = domains[i], .timeDomainId = domainIds[i], .referenceTime = 0U});

      m_timing_mode.timeDomainId = domainIds[i];
    }
  }

  addHostTimeDomain(info);
}

void Presenter::addHostTimeDomain(PresenterTimeDomainInfo& info) const {
  // Check if there is a QPC domain and add it as necessary
  SmallVector<VkTimeDomainKHR, kPresenterTimeDomainCount> domains;
  VkPhysicalDevice                                        Adapter = m_device->adapter()->handle();

  uint32t                                                 count   = 0U;
  VkResult status = m_vki->vkGetPhysicalDeviceCalibrateableTimeDomainsKHR(Adapter, &count, nullptr);

  if (status == VK_SUCCESS) {
    domains.resize(count);

    status = m_vki->vkGetPhysicalDeviceCalibrateableTimeDomainsKHR(Adapter, &count, domains.data());
  }

  if (status != VK_SUCCESS) {
    Logger::warn(str::format("Presenter: Failed to query time domains: ", status));
    return;
  }

  if (dakt::ranges::contains(domains, HighResolutionClock::getVkTimeDomain())) {
    info.domains.push_back({
     .timeDomain    = HighResolutionClock::getVkTimeDomain(),
     .timeDomainId  = 0U,
     .referenceTime = 0U,
    });
  }
}

void Presenter::updateDisplayTiming() {
  // Reset state in case of an error
  m_timing_display_info.reset();

  uint64t updateCounter = 0U;

  auto    timing        = vk::makeStruct<VkSwapchainTimingPropertiesEXT>(
    VK_STRUCTURE_TYPE_SWAPCHAIN_TIMING_PROPERTIES_EXT);
  const VkResult Status =
    m_vkd->vkGetSwapchainTimingPropertiesEXT(m_vkd->device(), m_swapchain, &timing, &updateCounter);

  if (Status != VK_SUCCESS) {
    Logger::warn(str::format("Presenter: Failed to query display timing: ", Status));
    return;
  }

  PresenterDisplayInfo& info = m_timing_display_info.emplace();
  info.updateCounter         = updateCounter;

  // Nvidia's driver reports this while the monitor sleeps. Nothing is wrong then: the display is
  // only not timed, and the counter changes when there is something to report.
  if (timing.refreshDuration == 0U && timing.refreshInterval == 0U) {
    Logger::info("Presenter: Reported refresh rate: Unknown");
    return;
  }

  // Swapchain timing is all sorts of weird, values of 0 generally indicate that the corresponding
  // property is unknown, and UINT64_MAX for refreshInterval implies variable refresh rate.
  info.isVariableRefresh = timing.refreshInterval == dakt::numeric_limits<uint64t>::max();
  info.refreshIntervalNs = timing.refreshDuration;

  if (info.refreshIntervalNs == 0U && !info.isVariableRefresh) {
    info.refreshIntervalNs = timing.refreshInterval;
  }

  if (info.isVariableRefresh) {
    // Note that VRR isn't reported correctly in some environments
    Logger::info("Presenter: Reported refresh rate: Variable");
  } else {
    Logger::info(str::format("Presenter: Reported refresh rate: ",
                             formatTenths(kNsPerSecond * kTenths / info.refreshIntervalNs),
                             " Hz"));
  }
}

void Presenter::updateTimingMode() {
  constexpr auto kNsPerSecondF     = static_cast<double>(kNsPerSecond);
  // In frames per second
  constexpr double kLimitThreshold = 0.5;

  m_timing_mode.relativeTiming     = false;
  m_timing_mode.absoluteTiming     = false;

  // Reset reference time and frame ID for absolute timing so that we don't end up submitting bogus
  // timestamps.
  m_timing_mode.reference          = PresenterTimingFeedback();

  // Compute target frame interval from frame rate limit
  const double dLimit              = dakt::abs(m_frame_rate_limit);
  m_timing_mode.frameIntervalNs = dLimit != 0.0 ? static_cast<uint64t>(kNsPerSecondF / dLimit) : 0U;

  // Can't meaningfully do timing if we don't know about display timing
  if (!m_timing_domains || !m_timing_display_info || m_calibration_failed) {
    return;
  }

  // The same if the driver does not know it either. Frames are then only limited on our side.
  if (m_timing_display_info->refreshIntervalNs == 0U && !m_timing_display_info->isVariableRefresh) {
    Logger::info("Presenter: Present timing disabled");
    return;
  }

  // Don't enable timing if we are trying to limit to less than half a frame per second below
  // maximum refresh. This catches small deltas between the refresh rates reported by win32 and the
  // Vulkan driver while running at native refresh.
  const uint64t ThresholdIntervalNs =
    dLimit != 0.0 ? static_cast<uint64t>(kNsPerSecondF / (dLimit + kLimitThreshold)) : 0U;

  if (m_timing_mode.presentStage
      == 0U
      || ThresholdIntervalNs
      <= m_timing_display_info->refreshIntervalNs) {
    Logger::info("Presenter: Present timing disabled");
    return;
  }

  if (m_timing_mode.supportsAbsolute) {
    // Always prefer absolute timimg if available. We need absolute timestamps anyway in order to
    // synchronize and return feedback to the application.
    m_timing_mode.absoluteTiming = true;
  } else if (m_timing_mode.supportsRelative) {
    updateRelativeTiming(*m_timing_display_info);
  }

  // Log frame rate target like we would for the built-in limiter
  if (m_timing_mode.relativeTiming || m_timing_mode.absoluteTiming) {
    const auto Tenths = static_cast<uint64t>(kNsPerSecondF
                                             * static_cast<double>(kTenths)
                                             / static_cast<double>(m_timing_mode.frameIntervalNs));

    Logger::info(str::format("Presenter: ",
                             m_timing_mode.relativeTiming ? "Relative" : "Absolute",
                             " timing enabled (",
                             formatTenths(Tenths),
                             " FPS)"));
  } else {
    Logger::info("Presenter: Absolute timing not supported, disabling timing.");
  }
}

void Presenter::updateRelativeTiming(const PresenterDisplayInfo& display) noexcept {
  // Share of the frame interval that it may be off by
  constexpr uint64t kToleranceDivisor = 100U;

  if (display.isVariableRefresh) {
    // In VRR mode, presentation should be driving display refresh
    m_timing_mode.relativeTiming = true;
  } else if (display.refreshIntervalNs != 0U) {
    // Otherwise, check if the frame duration is reasonably close to a multiple of the display
    // refresh rate.
    const uint64t MaxDeltaNs     = m_timing_mode.frameIntervalNs / kToleranceDivisor;
    const uint64t UpperNs        = m_timing_mode.frameIntervalNs + MaxDeltaNs;
    const uint64t RealDeltaNs    = UpperNs % display.refreshIntervalNs;

    m_timing_mode.relativeTiming = RealDeltaNs <= 2U * MaxDeltaNs;

    if (m_timing_mode.relativeTiming) {
      m_timing_mode.frameIntervalNs = UpperNs - RealDeltaNs;
    }
  }
}

auto Presenter::getCalibrationInfo(const PresenterTimeDomain&             domain,
                                   VkSwapchainCalibratedTimestampInfoEXT& swapchainInfo)
  const noexcept -> VkCalibratedTimestampInfoKHR {
  auto result =
    vk::makeStruct<VkCalibratedTimestampInfoKHR>(VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR);
  result.timeDomain = domain.timeDomain;

  if (domain.timeDomain
      == VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT
      || domain.timeDomain
      == VK_TIME_DOMAIN_SWAPCHAIN_LOCAL_EXT) {
    swapchainInfo = vk::makeStruct<VkSwapchainCalibratedTimestampInfoEXT>(
      VK_STRUCTURE_TYPE_SWAPCHAIN_CALIBRATED_TIMESTAMP_INFO_EXT);
    swapchainInfo.swapchain    = m_swapchain;
    swapchainInfo.timeDomainId = domain.timeDomainId;

    if (domain.timeDomain == VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT) {
      swapchainInfo.presentStage = m_timing_mode.presentStage;
    }

    result.pNext = &swapchainInfo;
  }

  return result;
}

auto Presenter::recalibrateTimeDomains() -> bool {
  if (!m_timing_domains) {
    return false;
  }

  // Calibrate all known time domains at once
  PresenterTimeDomainInfo& info    = *m_timing_domains;
  auto&                    domains = info.domains;

  SmallVector<VkSwapchainCalibratedTimestampInfoEXT, kPresenterTimeDomainCount> swapchainInfos(
    domains.size());
  SmallVector<VkCalibratedTimestampInfoKHR, kPresenterTimeDomainCount> calibrationInfos;
  SmallVector<uint64t, kPresenterTimeDomainCount>                      timestamps(domains.size());

  for (usize i = 0U; i < domains.size(); i++) {
    calibrationInfos.push_back(getCalibrationInfo(domains[i], swapchainInfos[i]));
  }

  if (getCalibratedTimestamps(calibrationInfos, timestamps) != VK_SUCCESS) {
    info.lastCalibration = HighResolutionClock::time_point();
    return false;
  }

  for (usize i = 0U; i < domains.size(); i++) {
    domains[i].referenceTime = timestamps[i];
  }

  // Remember when we last calibrated everything so that we can periodically re-query. Clock drift
  // is a real issue on certain hardware configurations.
  info.lastCalibration = HighResolutionClock::now();
  return true;
}

auto Presenter::updatePresentTimingFeedback(uint64t frameId, VkPresentStageFlagsEXT queryStages)
  -> PresenterTimingFeedback {
  // Need to access both timing stuff and the frame queue here
  const dakt::scoped_lock Lock(m_timing_mutex);

  PresenterTimingFeedback feedback;
  feedback.frameId         = frameId;
  feedback.presentTimeHost = frameId != 0U ? getHostTime() : 0U;

  if (m_timing_mode.presentStage == 0U) {
    const dakt::scoped_lock FrameLock(m_frame_mutex);
    const PresenterFrame*   pEntry = findFrameEntry(frameId);

    return commitTimingFeedback(
      feedback, pEntry == nullptr || feedback.presentTimeHost > pEntry->deadlineHost);
  }

  // Query reports in-order so that we can somewhat robustly track how many frames are still in the
  // report queue
  dakt::array<VkPresentStageTimeEXT, kFrameQueueSize>       stageTimes = {};
  dakt::array<VkPastPresentationTimingEXT, kFrameQueueSize> reports    = {};

  for (usize i = 0U; i < reports.size(); i++) {
    reports[i].sType             = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_EXT;
    reports[i].presentStageCount = 1U;
    reports[i].pPresentStages    = &stageTimes[i];
  }

  auto timingInfo = vk::makeStruct<VkPastPresentationTimingInfoEXT>(
    VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_INFO_EXT);
  timingInfo.swapchain  = m_swapchain;

  auto timingProperties = vk::makeStruct<VkPastPresentationTimingPropertiesEXT>(
    VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_PROPERTIES_EXT);
  timingProperties.presentationTimingCount = static_cast<uint32t>(reports.size());
  timingProperties.pPresentationTimings    = reports.data();

  const VkResult Status =
    m_vkd->vkGetPastPresentationTimingEXT(m_vkd->device(), &timingInfo, &timingProperties);

  if (Status != VK_SUCCESS) {
    Logger::warn(str::format("Presenter: Failed to query past present timings: ", Status));
    return commitTimingFeedback(feedback, true);
  }

  if (!refreshTimingProperties(timingProperties)) {
    return commitTimingFeedback(feedback, true);
  }

  // Find latest available report and update present statistics. If we run absolute timing and any
  // given frame missed its deadline, restart the sequence.
  const dakt::scoped_lock FrameLock(m_frame_mutex);

  bool                    hasMissedDeadline =
    processTimingReports(dakt::span(reports).first(timingProperties.presentationTimingCount));

  // Update feedback from timing reports only if two conditions are true:
  // - The current frame was submitted with a timing query.
  // - We successfully mapped the report timestamp back to the host domain.
  if (m_timing_mode.lastReport.presentTimeHost != 0U && (frameId == 0U || queryStages != 0U)) {
    feedback = m_timing_mode.lastReport;
  }

  if (!hasMissedDeadline) {
    const PresenterFrame* pEntry = findFrameEntry(feedback.frameId);
    hasMissedDeadline = pEntry != nullptr && feedback.presentTimeHost > pEntry->deadlineHost;
  }

  return commitTimingFeedback(feedback, hasMissedDeadline);
}

auto Presenter::refreshTimingProperties(const VkPastPresentationTimingPropertiesEXT& properties)
  -> bool {
  bool updateMode = false;

  if (!m_timing_display_info
      || m_timing_display_info->updateCounter
      != properties.timingPropertiesCounter) {
    updateMode = true;
    updateDisplayTiming();
  }

  if (!m_timing_domains || m_timing_domains->updateCounter != properties.timeDomainsCounter) {
    updateMode = true;
    updateTimingDomains();

    if (!recalibrateTimeDomains()) {
      return false;
    }
  }

  if (updateMode) {
    updateTimingMode();
  }

  return true;
}

auto Presenter::processTimingReports(dakt::span<const VkPastPresentationTimingEXT> reports)
  -> bool {
  constexpr PresenterTimeDomain kHostDomain = {
   .timeDomain    = HighResolutionClock::getVkTimeDomain(),
   .timeDomainId  = 0U,
   .referenceTime = 0U,
  };

  bool hasMissedDeadline = false;

  for (const VkPastPresentationTimingEXT& report : reports) {
    if (report.reportComplete == VK_FALSE) {
      continue;
    }

    // Write back frame ID regardless of whether we do anything with the report so that we can track
    // which frames are still in the queue
    m_report_queue_take_id             = dakt::max(m_report_queue_take_id, report.presentId);

    const VkPresentStageTimeEXT& stage = *report.pPresentStages;

    if (stage.time == 0U || stage.stage != m_timing_mode.presentStage) {
      continue;
    }

    // Find queued frame entry so we can properly correlate the report with expected timings
    const PresenterFrame* pEntry = findFrameEntry(report.presentId);

    if (pEntry == nullptr || pEntry->timingDomainId != m_timing_mode.timeDomainId) {
      Logger::warn(str::format("Presenter: Skipping report for frame ", report.presentId));
      continue;
    }

    const PresenterTimeDomain ReportDomain = {
     .timeDomain    = report.timeDomain,
     .timeDomainId  = report.timeDomainId,
     .referenceTime = 0U,
    };

    const PresenterTimeDomain LocalDomain = {
     .timeDomain    = VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT,
     .timeDomainId  = pEntry->timingDomainId,
     .referenceTime = 0U,
    };

    const uint64t LocalTime = translateTimestamp(ReportDomain, stage.time, LocalDomain);
    const uint64t HostTime  = hasTimeDomain(kHostDomain.timeDomain)
                                ? translateTimestamp(ReportDomain, stage.time, kHostDomain)
                                : 0U;

    if (LocalTime != 0U) {
      m_timing_mode.lastReport = {
       .frameId          = report.presentId,
       .presentTimeLocal = LocalTime,
       .presentTimeHost  = HostTime,
      };

      hasMissedDeadline = HostTime > pEntry->deadlineHost;
    }
  }

  return hasMissedDeadline;
}

auto Presenter::commitTimingFeedback(const PresenterTimingFeedback& feedback, bool updateReference)
  -> PresenterTimingFeedback {
  // Only commit present timing if the new frame ID is larger than the previous frame ID, in order
  // to avoid reverting the counter in case the application spins on present statistics.
  if (feedback.frameId > m_timing_feedback.frameId) {
    m_timing_feedback = feedback;

    if (m_timing_mode.reference.frameId == 0U || updateReference) {
      m_timing_mode.reference = feedback;
    }
  }

  return m_timing_feedback;
}

auto Presenter::computeFrameTargetTime(uint64t frameId) const -> PresenterTimingFeedback {
  const PresenterTimingFeedback& reference = m_timing_mode.reference;

  if (m_timing_mode.frameIntervalNs == 0U || reference.frameId == 0U) {
    return {};
  }

  const uint64t DeltaNs = (frameId - reference.frameId) * m_timing_mode.frameIntervalNs;

  return {
   .frameId          = frameId,
   .presentTimeLocal = reference.presentTimeLocal + DeltaNs,
   .presentTimeHost  = reference.presentTimeHost + getHostTicks(DeltaNs),
  };
}

auto Presenter::hasTimeDomain(VkTimeDomainKHR timeDomain) const noexcept -> bool {
  return m_timing_domains
         && dakt::ranges::contains(
           m_timing_domains->domains, timeDomain, &PresenterTimeDomain::timeDomain);
}

auto Presenter::translateTimestamp(PresenterTimeDomain src,
                                   uint64t             timestamp,
                                   PresenterTimeDomain dst) -> uint64t {
  // Don't need to do anything if the time domains already match anyway
  if (src.timeDomain == dst.timeDomain && src.timeDomainId == dst.timeDomainId) {
    return timestamp;
  }

  // Can't do anything if we can't calibrate time stamps
  if (!m_timing_domains) {
    return 0U;
  }

  PresenterTimeDomainInfo& info = *m_timing_domains;

  // If the last calibration is older than a second, recalibrate
  if (HighResolutionClock::now()
      - info.lastCalibration
      > dakt::chrono::seconds(1)
      && !recalibrateTimeDomains()) {
    return 0U;
  }

  // Check whether the source and destination time domains are known. If we couldn't find one of
  // them, try to calibrate.
  src.referenceTime = getReferenceTime(info, src);
  dst.referenceTime = getReferenceTime(info, dst);

  if ((src.referenceTime == 0U || dst.referenceTime == 0U)
      && !calibrateNewDomains(info, src, dst)) {
    return 0U;
  }

  // Compute time delta in terms of the destination time domain. Determine tick frequency for QPC
  // timestamps: our internal high resolution clock is QPC, everything else is in nanoseconds.
  static const int64t kFrequency = HighResolutionClock::getFrequency();
  constexpr auto      kNs        = static_cast<int64t>(kNsPerSecond);

  auto                delta      = static_cast<int64t>(timestamp - src.referenceTime);

  if (src.timeDomain == VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR) {
    delta = delta * kNs / kFrequency;
  }

  if (dst.timeDomain == VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR) {
    delta = delta * kFrequency / kNs;
  }

  return dst.referenceTime + static_cast<uint64t>(delta);
}

auto Presenter::calibrateNewDomains(PresenterTimeDomainInfo& info,
                                    PresenterTimeDomain&     src,
                                    PresenterTimeDomain&     dst) -> bool {
  dakt::array<VkSwapchainCalibratedTimestampInfoEXT, 2U> swapchainInfos   = {};

  const dakt::array<VkCalibratedTimestampInfoKHR, 2U>    CalibrationInfos = {
   getCalibrationInfo(src, swapchainInfos[0]),
   getCalibrationInfo(dst, swapchainInfos[1]),
  };

  // Try to get reference timestamps for the two domains
  dakt::array<uint64t, 2U> timestamps = {};
  const VkResult           Status     = getCalibratedTimestamps(CalibrationInfos, timestamps);

  if (Status != VK_SUCCESS) {
    Logger::error(str::format("Presenter: Failed to map timestamp from ",
                              static_cast<int32t>(src.timeDomain),
                              "@",
                              src.timeDomainId,
                              " to domain ",
                              static_cast<int32t>(dst.timeDomain),
                              "@",
                              dst.timeDomainId,
                              ": ",
                              Status));
    return false;
  }

  // On success, add the domains to the domain list as necessary and recalibrate all known domains
  // for subsequent steps
  for (const PresenterTimeDomain* pDomain : {&src, &dst}) {
    if (pDomain->referenceTime == 0U) {
      info.domains.push_back(*pDomain);
    }
  }

  src.referenceTime = timestamps[0];
  dst.referenceTime = timestamps[1];

  recalibrateTimeDomains();
  return true;
}

auto Presenter::getCalibratedTimestamps(
  dakt::span<const VkCalibratedTimestampInfoKHR> timestampInfos, dakt::span<uint64t> timestamps)
  -> VkResult {
  constexpr uint32t kMaxAttempts = 5U;

  // See below, don't spam the Vulkan call if we can't properly calibrate anyway
  if (m_calibration_failed) {
    return VK_ERROR_UNKNOWN;
  }

  uint64t maxDeviation = 0U;

  uint64t t0           = 0U;
  uint64t t1           = 0U;

  // Retry calibration until we get reasonable precision
  for (uint32t i = 0U; i < kMaxAttempts; i++) {
    t0 = getHostTime();
    const VkResult Status =
      m_vkd->vkGetCalibratedTimestampsKHR(m_vkd->device(),
                                          static_cast<uint32t>(timestampInfos.size()),
                                          timestampInfos.data(),
                                          timestamps.data(),
                                          &maxDeviation);
    t1 = getHostTime();

    if (Status != VK_SUCCESS && i == 0U) {
      return Status;
    }

    if (Status != VK_SUCCESS || maxDeviation <= kMaxCalibrationDeviation) {
      break;
    }
  }

  // Upstream wine currently uses different clock sources for win32 QPC functions and the
  // corresponding Vulkan function, so verify that the timestamps make sense...
  if (env::isWineVulkan()
      && !validateWineTimestamps(timestampInfos, timestamps, t0 + ((t1 - t0) / 2U), maxDeviation)) {
    return VK_ERROR_UNKNOWN;
  }

  return VK_SUCCESS;
}

auto Presenter::validateWineTimestamps(
  dakt::span<const VkCalibratedTimestampInfoKHR> timestampInfos,
  dakt::span<uint64t>                            timestamps,
  uint64t                                        hostTime,
  uint64t                                        maxDeviation) -> bool {
  constexpr uint64t kNsPerTenthMs = 100'000U;

  for (usize i = 0U; i < timestampInfos.size(); i++) {
    if (timestampInfos[i].timeDomain != VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR) {
      continue;
    }

    const auto Min     = getHostTimePoint(dakt::min(hostTime, timestamps[i]));
    const auto Max     = getHostTimePoint(dakt::max(hostTime, timestamps[i]));
    const auto DeltaNs = static_cast<uint64t>((Max - Min).count());

    if (DeltaNs <= 2U * dakt::max(maxDeviation, kMaxCalibrationDeviation)) {
      continue;
    }

    // On Mesa drivers and Nvidia, we can reasonably assume that we get a "current" timestamp from
    // the driver, so just using our own time should be fine. On other drivers, be conservative and
    // error out.
    const bool bTrustedDriver = isTrustedCalibrationDriver(m_device->properties().vk12.driverID);

    if (!dakt::exchange(m_calibration_warned, true)) {
      Logger::warn(str::format("Presenter: Got QPC delta of ",
                               formatTenths(DeltaNs / kNsPerTenthMs),
                               "ms, can't trust calibration?"));

      if (!bTrustedDriver) {
        Logger::error("Presenter: Timestamp calibration inaccurate, skipping.");
      }
    }

    if (!bTrustedDriver) {
      m_calibration_failed = true;
      return false;
    }

    timestamps[i] = hostTime;
  }

  return true;
}

auto Presenter::createSurface() -> VkResult {
  VkSurfaceKHR   Surface = VK_NULL_HANDLE;
  const VkResult Status  = m_surface_proc(&Surface);

  if (Status == VK_SUCCESS) {
    m_surface = Surface;
  } else {
    Logger::error(str::format("Presenter: Failed to create Vulkan surface: ", Status));
  }

  return Status;
}

void Presenter::destroySwapchain() {
  // Without present fence support, waiting for the queue or device to go idle is the only way to
  // properly synchronize swapchain teardown. Care must be taken not to call this method while the
  // submission queue is locked.
  if (!m_has_swapchain_maintenance1) {
    m_device->waitForIdle();
  }

  // Wait for the presentWait worker to finish using the swapchain before destroying it
  ConditionVariable::Lock lock(m_frame_mutex);

  m_frame_drain.wait(lock,
                     [this] -> bool { return m_frame_queue_pop_id == m_frame_queue_push_id; });

  for (PresenterSync& sync : m_semaphores) {
    // The objects must not be destroyed before, so there is no way around this wait
    dakt::ignore = waitForSwapchainFence(sync, kNoTimeout);
  }

  for (const PresenterSync& sync : m_semaphores) {
    m_vkd->vkDestroySemaphore(m_vkd->device(), sync.acquire, nullptr);
    m_vkd->vkDestroySemaphore(m_vkd->device(), sync.present, nullptr);
    m_vkd->vkDestroyFence(m_vkd->device(), sync.fence, nullptr);
  }

  // The conditional is here because some third party layers don't properly handle null swapchains
  if (m_swapchain != VK_NULL_HANDLE) {
    m_vkd->vkDestroySwapchainKHR(m_vkd->device(), m_swapchain, nullptr);
  }

  m_images.clear();
  m_semaphores.clear();
  m_dynamic_modes.clear();

  m_swapchain          = VK_NULL_HANDLE;
  m_acquire_status     = VK_NOT_READY;

  m_present_pending    = false;

  m_hdr_metadata_dirty = true;

  m_has_present_id     = false;
  m_has_present_wait   = false;

  m_timing_domains.reset();
  m_timing_display_info.reset();
  m_timing_mode        = PresenterTimingInfo();

  m_calibration_failed = false;
  m_calibration_warned = false;
}

void Presenter::destroySurface() {
  m_vki->vkDestroySurfaceKHR(m_vki->instance(), m_surface, nullptr);

  m_surface = VK_NULL_HANDLE;
}

auto Presenter::waitForSwapchainFence(PresenterSync& sync, uint64t timeoutNs) const -> bool {
  if (!sync.fenceSignaled) {
    return true;
  }

  const VkResult Waited =
    m_vkd->vkWaitForFences(m_vkd->device(), 1U, &sync.fence, VK_TRUE, timeoutNs);

  if (Waited == VK_TIMEOUT) {
    return false;
  }

  if (Waited != VK_SUCCESS) {
    Logger::error(str::format("Presenter: Failed to wait for WSI fence: ", Waited));
  }

  if (const VkResult Status = m_vkd->vkResetFences(m_vkd->device(), 1U, &sync.fence);
      Status != VK_SUCCESS) {
    Logger::error(str::format("Presenter: Failed to reset WSI fence: ", Status));
  }

  sync.fenceSignaled = false;
  return true;
}

void Presenter::pushFrame(const PresenterFrame& frame) {
  ConditionVariable::Lock lock(m_frame_mutex);

  // This should realistically never stall; this acts more as a safeguard in case the frame worker
  // is being starved by the system.
  m_frame_drain.wait(lock, [this] -> bool {
    return m_frame_queue_push_id - m_frame_queue_pop_id < m_frame_queue.size();
  });

  m_frame_queue[m_frame_queue_push_id % m_frame_queue.size()]  = frame;
  m_frame_queue_push_id                                       += 1U;

  m_frame_cond.notifyOne();
}

auto Presenter::findFrameEntry(uint64t frameId) const noexcept -> const PresenterFrame* {
  for (const PresenterFrame& frame : m_frame_queue) {
    if (frame.frameId == frameId) {
      return &frame;
    }
  }

  return nullptr;
}

auto Presenter::waitForPresent(const PresenterFrame& frame, uint64t timeoutNs) const -> bool {
  VkResult status = VK_SUCCESS;

  if (m_device->features().khrPresentWait2.presentWait2 != VK_FALSE) {
    auto waitInfo =
      vk::makeStruct<VkPresentWait2InfoKHR>(VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR);
    waitInfo.presentId = frame.frameId;
    waitInfo.timeout   = timeoutNs;

    status             = m_vkd->vkWaitForPresent2KHR(m_vkd->device(), m_swapchain, &waitInfo);
  } else {
    status = m_vkd->vkWaitForPresentKHR(m_vkd->device(), m_swapchain, frame.frameId, timeoutNs);
  }

  if (status < 0 && status != VK_ERROR_OUT_OF_DATE_KHR && status != VK_ERROR_SURFACE_LOST_KHR) {
    Logger::error(str::format("Presenter: vkWaitForPresentKHR failed: ", status));
  }

  return status != VK_TIMEOUT;
}

void Presenter::runFrameThread() {
  // Giving up the wait for the display releases nothing too early: a frame is only signaled if the
  // GPU is done with it as well, see signalFrame
  bool isStalled = false;

  env::setThreadName("swvk-frame");

  while (true) {
    PresenterFrame frame;

    // Wait for all GPU work for this frame to complete in order to maintain ordering guarantees of
    // the frame signal w.r.t. objects being released
    {
      ConditionVariable::Lock lock(m_frame_mutex);

      m_frame_cond.wait(lock,
                        [this] -> bool { return m_frame_queue_push_id > m_frame_queue_pop_id; });

      // Use a frame ID of 0 as an exit condition
      frame = m_frame_queue[m_frame_queue_pop_id % m_frame_queue.size()];

      if (frame.frameId == 0U) {
        m_frame_queue_pop_id += 1U;
        return;
      }
    }

    // If the frame is timed, wait for the calculated target time. This intentionally does not line
    // up with vblank in fixed refresh rate scenarios and is done so that the application's render
    // thread can see consistent frame pacing.
    const bool bWaited = frame.targetStage != 0U && waitUntilFrameTargetTime(frame);

    // If we haven't waited yet, use present_wait to
    if (!bWaited && isFifoMode(frame.mode) && frame.result >= 0 && m_has_present_wait) {
      const bool bShown = waitForPresent(frame, isStalled ? kStalledTimeoutNs : kDisplayTimeoutNs);

      if (bShown == isStalled) {
        Logger::info(bShown ? "Presenter: The display shows frames again"
                            : "Presenter: The display does not show frames, not waiting for it");
      }

      isStalled = !bShown;
    }

    // Update timing feedback. There is no guarantee when data becomes available, but if timing is
    // disabled then we should base feedback on present_wait.
    updatePresentTimingFeedback(frame.frameId, frame.stageQueries);

    // If we hit the present_wait path, issue another wait to deal with lower than native frame rate
    // limits. We should do so *after* committing present timings so that reported timings are
    // reasonably close to actual vblank.
    if (!bWaited) {
      waitUntilFrameTargetTime(frame);
    }

    // Wake up any thread that may be waiting for the queue to become empty
    bool canSignal = false;

    {
      const dakt::scoped_lock Lock(m_frame_mutex);

      m_frame_queue_pop_id += 1U;
      m_frame_drain.notifyOne();

      m_last_completed = frame.frameId;
      canSignal        = m_last_signaled >= frame.frameId;
    }

    // Always signal even on error, since failures here are transparent to the front-end
    if (canSignal) {
      m_signal->signal(frame.frameId);
    }
  }
}

DAKTLIB_END_NAMESPACE_SWVK
