/// @file fake_vulkan_presenter.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Surfaces and swap chains for the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_PRESENTER_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_PRESENTER_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <rc/rc_ptr.hxx>
#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <util/library.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Usage: call @ref install once, and create devices with @ref createDevice of this namespace.
/// @ref state sets what is reported, and lists what the driver was asked to do. A presenter has a
/// thread that calls Vulkan, so access the state only with @ref lock held while frames are pending.
///
/// The functions check how they are used; every violation adds to @ref State::errors. The fake
/// plays the GPU as well: presenting an image consumes the semaphore it was acquired with.
namespace test::fake::presenter {

/// @brief Optional functionality of the fake device and instance
struct Features {
    bool surfaceCapabilities2  = false;
    /// Needs @ref surfaceCapabilities2
    bool swapchainMaintenance1 = false;
    bool mutableFormat         = false;
    bool fullScreenExclusive   = false;
    bool hdrMetadata           = false;
    bool presentId             = false;
    bool presentWait           = false;
    /// Present IDs and present wait 2, present timing and calibrated timestamps
    bool       presentTiming   = false;
    VkDriverId driver          = VK_DRIVER_ID_MESA_RADV;
};

/// @brief A semaphore. Its address is the Vulkan handle, as for all objects here.
struct Semaphore {
    /// Whether an acquire operation signaled it, and nothing has waited for it since
    bool signaled = false;
};

struct Fence {
    bool signaled = false;
};

struct Surface {
    HWND window = nullptr;
};

/// @brief An image of a swap chain
struct Image {
    bool       acquired  = false;
    Semaphore* semaphore = nullptr;
};

/// @brief A swap chain. Stays in the list after it is destroyed.
struct Swapchain {
    /// Without its @c pNext pointer
    VkSwapchainCreateInfoKHR info =
      vk::makeStruct<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    /// Types of the structures in the @c pNext chain
    dakt::vector<VkStructureType>            chain;
    dakt::vector<VkFormat>                   viewFormats;
    dakt::vector<VkPresentModeKHR>           presentModes;
    dakt::optional<VkFullScreenExclusiveEXT> fullScreen;

    dakt::vector<Image>                      images;
    usize                                    nextImage       = 0U;
    uint32t                                  timingQueueSize = 0U;
    bool                                     destroyed       = false;
};

/// @brief A call to @c vkQueuePresentKHR
struct Present {
    VkSwapchainKHR                         swapchain  = VK_NULL_HANDLE;
    uint32t                                imageIndex = 0U;
    VkSemaphore                            semaphore  = VK_NULL_HANDLE;
    VkFence                                fence      = VK_NULL_HANDLE;
    dakt::optional<uint64t>                presentId;
    dakt::optional<uint64t>                presentId2;
    dakt::optional<VkPresentModeKHR>       mode;
    dakt::optional<VkPresentTimingInfoEXT> timing;
};

/// ID of the time domain of the present stage
inline constexpr uint64t kLocalDomainId = 7U;

/// @brief A timing report that the driver has ready
struct Report {
    uint64t                presentId = 0U;
    uint64t                time      = 0U;
    VkPresentStageFlagsEXT stage     = 0U;
    bool                   complete  = true;
    VkTimeDomainKHR        domain    = VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT;
    uint64t                domainId  = kLocalDomainId;
};

/// @brief Smallest and largest image count of a present mode
struct ImageCounts {
    uint32t min = 0U;
    uint32t max = 0U;
};

/// What the clock of the present stage is ahead of the host clock, in nanoseconds
inline constexpr uint64t kLocalClockOffset = 5'000'000'000U;

inline constexpr uint32t kDefaultWidth     = 640U;
inline constexpr uint32t kDefaultHeight    = 480U;

template <typename T> using ObjectList     = dakt::vector<dakt::unique_ptr<T>>;

/// @brief What the fake driver reports, and what it was asked to do
struct State {
    Features features;

    // Surface

    VkSurfaceCapabilitiesKHR capabilities = defaultCapabilities();
    /// Image counts for a given present mode. Others have those of @ref capabilities.
    dakt::map<VkPresentModeKHR, ImageCounts> modeCounts;
    dakt::vector<VkSurfaceFormatKHR>         formats = {
     {.format = VK_FORMAT_B8G8R8A8_UNORM, .colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
     { .format = VK_FORMAT_B8G8R8A8_SRGB, .colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
    };
    dakt::vector<VkPresentModeKHR> presentModes = {
     VK_PRESENT_MODE_FIFO_KHR,
     VK_PRESENT_MODE_FIFO_RELAXED_KHR,
     VK_PRESENT_MODE_MAILBOX_KHR,
     VK_PRESENT_MODE_IMMEDIATE_KHR,
    };
    /// Modes that a swap chain can change between. A mode that is not in here is only compatible
    /// with itself.
    dakt::vector<VkPresentModeKHR> compatibleModes;

    // Present timing

    bool                   absoluteTiming  = true;
    bool                   relativeTiming  = true;
    VkPresentStageFlagsEXT timingStages    = VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT
                                             | VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT
                                             | VK_PRESENT_STAGE_REQUEST_DEQUEUED_BIT_EXT;
    uint64t                refreshDuration = 0U;
    uint64t                refreshInterval = 0U;
    /// Change it to make the presenter query display timing again
    uint64t timingCounter                  = 1U;
    /// Returned by the next call to @c vkGetPastPresentationTimingEXT
    dakt::vector<Report> reports;

    // Results of the next calls. When they are used up, calls succeed.

    dakt::vector<VkResult> surfaceResults;
    dakt::vector<VkResult> capabilitiesResults;
    dakt::vector<VkResult> swapchainResults;
    dakt::vector<VkResult> imagesResults;
    dakt::vector<VkResult> semaphoreResults;
    dakt::vector<VkResult> acquireResults;
    dakt::vector<VkResult> presentResults;
    dakt::vector<VkResult> presentWaitResults;
    dakt::vector<VkResult> fenceWaitResults;
    /// Whether a present operation that fails does not signal its fence
    bool fenceBug = false;

    // Objects and calls

    ObjectList<Surface>            surfaces;
    ObjectList<Semaphore>          semaphores;
    ObjectList<Fence>              fences;
    ObjectList<Swapchain>          swapchains;

    dakt::vector<Present>          presents;
    dakt::vector<VkHdrMetadataEXT> hdrMetadata;
    /// Frames that were waited for with either version of present wait
    dakt::vector<uint64t> presentWaits;
    /// The timeouts of these waits, in nanoseconds
    dakt::vector<uint64t> presentWaitTimeouts;
    int                   surfacesCreated = 0;
    int                   acquireCalls    = 0;
    int                   fenceWaits      = 0;
    /// Invalid uses, such as unknown handles or waits that would never end
    int                       errors      = 0;

    [[nodiscard]] static auto defaultCapabilities() noexcept -> VkSurfaceCapabilitiesKHR {
      constexpr uint32t kMaxSize  = 16'384U;
      constexpr uint32t kMaxCount = 8U;

      auto              result =
        vk::makeStruct<VkSurfaceCapabilities2KHR>(VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR)
          .surfaceCapabilities;
      result.minImageCount           = 2U;
      result.maxImageCount           = kMaxCount;
      result.currentExtent           = {.width = kDefaultWidth, .height = kDefaultHeight};
      result.minImageExtent          = {.width = 1U, .height = 1U};
      result.maxImageExtent          = {.width = kMaxSize, .height = kMaxSize};
      result.maxImageArrayLayers     = 1U;
      result.supportedTransforms     = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
      result.currentTransform        = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
      result.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
      result.supportedUsageFlags =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      return result;
    }

    /// @returns The number of swap chains that are not destroyed
    [[nodiscard]] auto liveSwapchains() const -> usize {
      return static_cast<usize>(dakt::ranges::count_if(
        swapchains, [](const auto& swapchain) -> bool { return !swapchain->destroyed; }));
    }

    /// @returns Whether no object is alive
    [[nodiscard]] auto empty() const -> bool {
      return surfaces.empty() && semaphores.empty() && fences.empty() && liveSwapchains() == 0U;
    }
};

/// @returns The one state of the test. Assign a new object to it to start over.
inline auto state() -> State& {
  static State instance;
  return instance;
}

/// @brief Keeps the fake functions from changing the state
[[nodiscard]] inline auto lock() -> dakt::unique_lock<Mutex> {
  static Mutex mutex;
  return dakt::unique_lock<Mutex>(mutex);
}

/// @returns The time of the present stage's clock for a value of the host clock
[[nodiscard]] inline auto toLocalTime(int64t hostTicks) noexcept -> uint64t {
  const auto Time = HighResolutionClock::getTimeFromCounter(hostTicks).time_since_epoch();
  return static_cast<uint64t>(Time.count()) + kLocalClockOffset;
}

namespace detail {

/// @brief Counts a violation if @p valid is not set
inline void expect(bool valid) {
  state().errors += valid ? 0 : 1;
}

/// @returns The next of the given results, or success if there is none
inline auto takeResult(dakt::vector<VkResult>& results) -> VkResult {
  if (results.empty()) {
    return VK_SUCCESS;
  }

  const VkResult Result = results.front();
  results.erase(results.begin());
  return Result;
}

/// @brief Adds an object and returns its handle
template <typename Handle, typename T> auto add(ObjectList<T>& objects) -> Handle {
  return static_cast<Handle>(
    static_cast<void*>(objects.emplace_back(dakt::make_unique<T>()).get()));
}

/// @returns The object with the given handle, or @c nullptr if there is none
template <typename T, typename Handle>
[[nodiscard]] auto find(const ObjectList<T>& objects, Handle handle) -> T* {
  const void* pHandle = handle;

  for (const auto& object : objects) {
    if (object.get() == pHandle) {
      return object.get();
    }
  }

  expect(false);
  return nullptr;
}

/// @brief Destroys the object with the given handle, which may be null
template <typename T, typename Handle> void remove(ObjectList<T>& objects, Handle handle) {
  if (handle != VK_NULL_HANDLE) {
    const void* pHandle = handle;

    expect(dakt::erase_if(objects,
                          [pHandle](const auto& object) -> bool { return object.get() == pHandle; })
           == 1U);
  }
}

/// @returns The swap chain with the given handle, or @c nullptr if there is none or it is destroyed
[[nodiscard]] inline auto findSwapchain(VkSwapchainKHR handle) -> Swapchain* {
  Swapchain* pSwapchain = find(state().swapchains, handle);
  expect(pSwapchain == nullptr || !pSwapchain->destroyed);
  return pSwapchain != nullptr && !pSwapchain->destroyed ? pSwapchain : nullptr;
}

/// @returns The structure with the given type, or @c nullptr if the chain has none
template <typename T>
[[nodiscard]] auto findInput(const void* pNext, VkStructureType sType) noexcept -> const T* {
  return static_cast<const T*>(vk::scanChain(pNext, sType));
}

/// @returns Whether a surface has a swap chain that is not destroyed
[[nodiscard]] inline auto hasSwapchain(VkSurfaceKHR surface) -> bool {
  return dakt::ranges::any_of(state().swapchains, [surface](const auto& swapchain) -> bool {
    return !swapchain->destroyed && swapchain->info.surface == surface;
  });
}

VKAPI_ATTR inline auto VKAPI_CALL createSurface(VkInstance /*instance*/,
                                                const VkWin32SurfaceCreateInfoKHR* info,
                                                const VkAllocationCallbacks* /*allocator*/,
                                                VkSurfaceKHR* out) -> VkResult {
  const auto     Lock   = lock();
  const VkResult Status = takeResult(state().surfaceResults);

  if (Status == VK_SUCCESS) {
    *out                             = add<VkSurfaceKHR>(state().surfaces);
    state().surfaces.back()->window  = info->hwnd;
    state().surfacesCreated         += 1;
  }

  return Status;
}

VKAPI_ATTR inline void VKAPI_CALL destroySurface(VkInstance /*instance*/,
                                                 VkSurfaceKHR handle,
                                                 const VkAllocationCallbacks* /*allocator*/) {
  const auto Lock = lock();
  // Its swap chain has to go first
  expect(!hasSwapchain(handle));
  remove(state().surfaces, handle);
}

/// @returns The capabilities of the surface for a present mode, or for all if there is none
[[nodiscard]] inline auto getCapabilities(const VkSurfacePresentModeKHR* mode)
  -> VkSurfaceCapabilitiesKHR {
  VkSurfaceCapabilitiesKHR result = state().capabilities;

  if (mode != nullptr) {
    if (const auto Counts = state().modeCounts.find(mode->presentMode);
        Counts != state().modeCounts.end()) {
      result.minImageCount = Counts->second.min;
      result.maxImageCount = Counts->second.max;
    }
  }

  return result;
}

VKAPI_ATTR inline auto VKAPI_CALL getSurfaceCapabilities(VkPhysicalDevice /*device*/,
                                                         VkSurfaceKHR              surface,
                                                         VkSurfaceCapabilitiesKHR* out)
  -> VkResult {
  const auto Lock = lock();
  // The newer function has to be used if it exists
  expect(find(state().surfaces, surface) != nullptr && !state().features.surfaceCapabilities2);
  *out = getCapabilities(nullptr);
  return takeResult(state().capabilitiesResults);
}

/// @brief Lists the present modes that are compatible with a given one
inline void fillCompatibility(VkPresentModeKHR mode, VkSurfacePresentModeCompatibilityKHR& out) {
  const auto&                          compatible = state().compatibleModes;
  const dakt::vector<VkPresentModeKHR> Modes =
    dakt::ranges::contains(compatible, mode) ? compatible : dakt::vector<VkPresentModeKHR>{mode};

  fake::detail::enumerate(Modes,
                          &out.presentModeCount,
                          out.pPresentModes,
                          [](VkPresentModeKHR item) -> VkPresentModeKHR { return item; });
}

VKAPI_ATTR inline auto VKAPI_CALL
getSurfaceCapabilities2(VkPhysicalDevice /*device*/,
                        const VkPhysicalDeviceSurfaceInfo2KHR* info,
                        VkSurfaceCapabilities2KHR*             out) -> VkResult {
  const auto Lock = lock();
  expect(find(state().surfaces, info->surface) != nullptr);

  const auto* pMode =
    findInput<VkSurfacePresentModeKHR>(info->pNext, VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_KHR);
  expect(pMode == nullptr || state().features.swapchainMaintenance1);
  out->surfaceCapabilities = getCapabilities(pMode);

  if (auto* pModes = findStruct<VkSurfacePresentModeCompatibilityKHR>(
        out->pNext, VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_KHR);
      pModes != nullptr) {
    // Vulkan requires the mode for this
    expect(pMode != nullptr);

    if (pMode != nullptr) {
      fillCompatibility(pMode->presentMode, *pModes);
    }
  }

  const VkBool32 Timing = state().features.presentTiming ? VK_TRUE : VK_FALSE;

  if (auto* pId = findStruct<VkSurfaceCapabilitiesPresentId2KHR>(
        out->pNext, VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR);
      pId != nullptr) {
    pId->presentId2Supported = Timing;
  }

  if (auto* pWait = findStruct<VkSurfaceCapabilitiesPresentWait2KHR>(
        out->pNext, VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR);
      pWait != nullptr) {
    pWait->presentWait2Supported = Timing;
  }

  if (auto* pTiming = findStruct<VkPresentTimingSurfaceCapabilitiesEXT>(
        out->pNext, VK_STRUCTURE_TYPE_PRESENT_TIMING_SURFACE_CAPABILITIES_EXT);
      pTiming != nullptr) {
    pTiming->presentTimingSupported         = Timing;
    pTiming->presentAtAbsoluteTimeSupported = state().absoluteTiming ? VK_TRUE : VK_FALSE;
    pTiming->presentAtRelativeTimeSupported = state().relativeTiming ? VK_TRUE : VK_FALSE;
    pTiming->presentStageQueries            = state().timingStages;
  }

  return takeResult(state().capabilitiesResults);
}

VKAPI_ATTR inline auto VKAPI_CALL getSurfaceFormats(VkPhysicalDevice /*device*/,
                                                    VkSurfaceKHR        surface,
                                                    uint32t*            count,
                                                    VkSurfaceFormatKHR* out) -> VkResult {
  const auto Lock = lock();
  expect(find(state().surfaces, surface) != nullptr);
  return fake::detail::enumerate(
    state().formats, count, out, [](const VkSurfaceFormatKHR& item) -> VkSurfaceFormatKHR {
      return item;
    });
}

VKAPI_ATTR inline auto VKAPI_CALL getSurfaceFormats2(VkPhysicalDevice /*device*/,
                                                     const VkPhysicalDeviceSurfaceInfo2KHR* info,
                                                     uint32t*                               count,
                                                     VkSurfaceFormat2KHR* out) -> VkResult {
  const auto Lock = lock();
  expect(find(state().surfaces, info->surface) != nullptr);
  return fake::detail::enumerate(
    state().formats, count, out, [](const VkSurfaceFormatKHR& item) -> VkSurfaceFormat2KHR {
      auto result = vk::makeStruct<VkSurfaceFormat2KHR>(VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR);
      result.surfaceFormat = item;
      return result;
    });
}

VKAPI_ATTR inline auto VKAPI_CALL getSurfacePresentModes(VkPhysicalDevice /*device*/,
                                                         VkSurfaceKHR      surface,
                                                         uint32t*          count,
                                                         VkPresentModeKHR* out) -> VkResult {
  const auto Lock = lock();
  expect(find(state().surfaces, surface) != nullptr);
  return fake::detail::enumerate(state().presentModes,
                                 count,
                                 out,
                                 [](VkPresentModeKHR item) -> VkPresentModeKHR { return item; });
}

VKAPI_ATTR inline auto VKAPI_CALL
getSurfacePresentModes2(VkPhysicalDevice                       device,
                        const VkPhysicalDeviceSurfaceInfo2KHR* info,
                        uint32t*                               count,
                        VkPresentModeKHR*                      out) -> VkResult {
  return getSurfacePresentModes(device, info->surface, count, out);
}

VKAPI_ATTR inline auto VKAPI_CALL getCalibrateableTimeDomains(VkPhysicalDevice /*device*/,
                                                              uint32t*         count,
                                                              VkTimeDomainKHR* out) -> VkResult {
  constexpr auto kDomains = dakt::to_array<VkTimeDomainKHR>({
   VK_TIME_DOMAIN_DEVICE_KHR,
   VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR,
  });

  return fake::detail::enumerate(
    kDomains, count, out, [](VkTimeDomainKHR item) -> VkTimeDomainKHR { return item; });
}

VKAPI_ATTR inline auto VKAPI_CALL createSwapchain(VkDevice /*device*/,
                                                  const VkSwapchainCreateInfoKHR* info,
                                                  const VkAllocationCallbacks* /*allocator*/,
                                                  VkSwapchainKHR* out) -> VkResult {
  const auto     Lock   = lock();
  const VkResult Status = takeResult(state().swapchainResults);

  // A surface can only have one
  expect(find(state().surfaces, info->surface) != nullptr && !hasSwapchain(info->surface));

  if (Status != VK_SUCCESS) {
    return Status;
  }

  *out                 = add<VkSwapchainKHR>(state().swapchains);
  Swapchain& swapchain = *state().swapchains.back();
  swapchain.info       = *info;
  swapchain.info.pNext = nullptr;
  swapchain.images.resize(info->minImageCount);

  vk::iterChain(info->pNext, [&swapchain](const VkBaseInStructure* item) -> void {
    swapchain.chain.push_back(item->sType);
  });

  if (const auto* pList = findInput<VkImageFormatListCreateInfo>(
        info->pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO);
      pList != nullptr) {
    const dakt::span Formats(pList->pViewFormats, pList->viewFormatCount);
    swapchain.viewFormats.assign(Formats.begin(), Formats.end());
  }

  if (const auto* pModes = findInput<VkSwapchainPresentModesCreateInfoKHR>(
        info->pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR);
      pModes != nullptr) {
    const dakt::span Modes(pModes->pPresentModes, pModes->presentModeCount);
    swapchain.presentModes.assign(Modes.begin(), Modes.end());
    // The initial mode has to be one of them
    expect(dakt::ranges::contains(Modes, info->presentMode));
  }

  if (const auto* pScreen = findInput<VkSurfaceFullScreenExclusiveInfoEXT>(
        info->pNext, VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT);
      pScreen != nullptr) {
    swapchain.fullScreen = pScreen->fullScreenExclusive;
  }

  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroySwapchain(VkDevice /*device*/,
                                                   VkSwapchainKHR handle,
                                                   const VkAllocationCallbacks* /*allocator*/) {
  const auto Lock = lock();

  if (Swapchain* pSwapchain = findSwapchain(handle); pSwapchain != nullptr) {
    pSwapchain->destroyed = true;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL getSwapchainImages(VkDevice /*device*/,
                                                     VkSwapchainKHR handle,
                                                     uint32t*       count,
                                                     VkImage*       out) -> VkResult {
  const auto Lock = lock();

  if (const VkResult Status = takeResult(state().imagesResults); Status != VK_SUCCESS) {
    return Status;
  }

  Swapchain* pSwapchain = findSwapchain(handle);

  if (pSwapchain == nullptr) {
    return VK_ERROR_UNKNOWN;
  }

  // The address of an image is its handle
  dakt::vector<Image*> images;
  images.reserve(pSwapchain->images.size());

  for (Image& image : pSwapchain->images) {
    images.push_back(&image);
  }

  return fake::detail::enumerate(images, count, out, [](Image* image) -> VkImage {
    return static_cast<VkImage>(static_cast<void*>(image));
  });
}

VKAPI_ATTR inline auto VKAPI_CALL acquireNextImage(VkDevice /*device*/,
                                                   VkSwapchainKHR handle,
                                                   uint64t /*timeout*/,
                                                   VkSemaphore semaphore,
                                                   VkFence /*fence*/,
                                                   uint32t* index) -> VkResult {
  const auto Lock            = lock();
  state().acquireCalls      += 1;

  const VkResult Status      = takeResult(state().acquireResults);
  Swapchain*     pSwapchain  = findSwapchain(handle);
  Semaphore*     pSemaphore  = find(state().semaphores, semaphore);

  if (Status < 0 || Status == VK_TIMEOUT || pSwapchain == nullptr || pSemaphore == nullptr) {
    return Status;
  }

  *index       = static_cast<uint32t>(pSwapchain->nextImage);
  Image& image = pSwapchain->images[pSwapchain->nextImage];
  expect(!image.acquired && !pSemaphore->signaled);

  image.acquired        = true;
  image.semaphore       = pSemaphore;
  pSemaphore->signaled  = true;
  pSwapchain->nextImage = (pSwapchain->nextImage + 1U) % pSwapchain->images.size();
  return Status;
}

/// @brief Copies what is chained to a present info
inline void recordPresentChain(const VkPresentInfoKHR& info, Present& present) {
  if (const auto* pId = findInput<VkPresentIdKHR>(info.pNext, VK_STRUCTURE_TYPE_PRESENT_ID_KHR);
      pId != nullptr) {
    present.presentId = *pId->pPresentIds;
  }

  if (const auto* pId = findInput<VkPresentId2KHR>(info.pNext, VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR);
      pId != nullptr) {
    present.presentId2 = *pId->pPresentIds;
  }

  if (const auto* pMode = findInput<VkSwapchainPresentModeInfoKHR>(
        info.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR);
      pMode != nullptr) {
    present.mode = *pMode->pPresentModes;
  }

  if (const auto* pFence = findInput<VkSwapchainPresentFenceInfoKHR>(
        info.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR);
      pFence != nullptr) {
    present.fence = *pFence->pFences;
  }

  if (const auto* pTiming =
        findInput<VkPresentTimingsInfoEXT>(info.pNext, VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT);
      pTiming != nullptr) {
    present.timing = *pTiming->pTimingInfos;
  }
}

VKAPI_ATTR inline auto VKAPI_CALL queuePresent(VkQueue /*queue*/, const VkPresentInfoKHR* info)
  -> VkResult {
  const auto Lock = lock();

  expect(info->swapchainCount == 1U && info->waitSemaphoreCount == 1U);

  const VkResult Status  = takeResult(state().presentResults);

  Present&       present = state().presents.emplace_back();
  present.swapchain      = *info->pSwapchains;
  present.imageIndex     = *info->pImageIndices;
  present.semaphore      = *info->pWaitSemaphores;
  recordPresentChain(*info, present);

  expect(find(state().semaphores, present.semaphore) != nullptr);

  if (Swapchain* pSwapchain = findSwapchain(present.swapchain); pSwapchain != nullptr) {
    Image& image = pSwapchain->images[present.imageIndex];
    expect(image.acquired);

    if (image.semaphore != nullptr) {
      image.semaphore->signaled = false;
    }

    image = Image();

    // The mode can only be one that the swap chain was created with
    expect(!present.mode || dakt::ranges::contains(pSwapchain->presentModes, *present.mode));
  }

  const bool bQueued = Status
                       != VK_ERROR_DEVICE_LOST
                       && Status
                       != VK_ERROR_OUT_OF_DEVICE_MEMORY
                       && Status
                       != VK_ERROR_OUT_OF_HOST_MEMORY;

  if (present.fence != VK_NULL_HANDLE && bQueued && (Status >= 0 || !state().fenceBug)) {
    if (Fence* pFence = find(state().fences, present.fence); pFence != nullptr) {
      expect(!pFence->signaled);
      pFence->signaled = true;
    }
  }

  return Status;
}

VKAPI_ATTR inline auto VKAPI_CALL createSemaphore(VkDevice /*device*/,
                                                  const VkSemaphoreCreateInfo* /*info*/,
                                                  const VkAllocationCallbacks* /*allocator*/,
                                                  VkSemaphore* out) -> VkResult {
  const auto     Lock   = lock();
  const VkResult Status = takeResult(state().semaphoreResults);

  if (Status == VK_SUCCESS) {
    *out = add<VkSemaphore>(state().semaphores);
  }

  return Status;
}

VKAPI_ATTR inline void VKAPI_CALL destroySemaphore(VkDevice /*device*/,
                                                   VkSemaphore handle,
                                                   const VkAllocationCallbacks* /*allocator*/) {
  const auto Lock = lock();
  remove(state().semaphores, handle);
}

VKAPI_ATTR inline auto VKAPI_CALL createFence(VkDevice /*device*/,
                                              const VkFenceCreateInfo* /*info*/,
                                              const VkAllocationCallbacks* /*allocator*/,
                                              VkFence* out) -> VkResult {
  const auto Lock = lock();
  *out            = add<VkFence>(state().fences);
  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL destroyFence(VkDevice /*device*/,
                                               VkFence handle,
                                               const VkAllocationCallbacks* /*allocator*/) {
  const auto Lock = lock();
  remove(state().fences, handle);
}

VKAPI_ATTR inline auto VKAPI_CALL waitForFences(VkDevice /*device*/,
                                                uint32t        count,
                                                const VkFence* handles,
                                                VkBool32 /*waitAll*/,
                                                uint64t /*timeout*/) -> VkResult {
  const auto Lock     = lock();
  state().fenceWaits += 1;

  if (const VkResult Status = takeResult(state().fenceWaitResults); Status != VK_SUCCESS) {
    return Status;
  }

  for (VkFence Handle : dakt::span(handles, count)) {
    // A real driver would never return if it is not signaled
    const Fence* pFence = find(state().fences, Handle);
    expect(pFence != nullptr && pFence->signaled);
  }

  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL resetFences(VkDevice /*device*/,
                                              uint32t        count,
                                              const VkFence* handles) -> VkResult {
  const auto Lock = lock();

  for (VkFence Handle : dakt::span(handles, count)) {
    if (Fence* pFence = find(state().fences, Handle); pFence != nullptr) {
      pFence->signaled = false;
    }
  }

  return VK_SUCCESS;
}

VKAPI_ATTR inline void VKAPI_CALL setHdrMetadata(VkDevice /*device*/,
                                                 uint32t                 count,
                                                 const VkSwapchainKHR*   swapchains,
                                                 const VkHdrMetadataEXT* metadata) {
  const auto Lock = lock();
  expect(count == 1U && findSwapchain(*swapchains) != nullptr && metadata->pNext == nullptr);
  state().hdrMetadata.push_back(*metadata);
}

VKAPI_ATTR inline auto VKAPI_CALL waitForPresent(VkDevice /*device*/,
                                                 VkSwapchainKHR swapchain,
                                                 uint64t        presentId,
                                                 uint64t        timeout) -> VkResult {
  const auto Lock = lock();
  expect(findSwapchain(swapchain) != nullptr);
  state().presentWaits.push_back(presentId);
  state().presentWaitTimeouts.push_back(timeout);
  return takeResult(state().presentWaitResults);
}

VKAPI_ATTR inline auto VKAPI_CALL waitForPresent2(VkDevice                     device,
                                                  VkSwapchainKHR               swapchain,
                                                  const VkPresentWait2InfoKHR* info) -> VkResult {
  return waitForPresent(device, swapchain, info->presentId, info->timeout);
}

VKAPI_ATTR inline auto VKAPI_CALL setTimingQueueSize(VkDevice /*device*/,
                                                     VkSwapchainKHR handle,
                                                     uint32t        size) -> VkResult {
  const auto Lock = lock();

  if (Swapchain* pSwapchain = findSwapchain(handle); pSwapchain != nullptr) {
    pSwapchain->timingQueueSize = size;
  }

  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL getSwapchainTiming(VkDevice /*device*/,
                                                     VkSwapchainKHR                  handle,
                                                     VkSwapchainTimingPropertiesEXT* out,
                                                     uint64t* counter) -> VkResult {
  const auto Lock = lock();
  expect(findSwapchain(handle) != nullptr);
  out->refreshDuration = state().refreshDuration;
  out->refreshInterval = state().refreshInterval;
  *counter             = state().timingCounter;
  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL getSwapchainTimeDomains(VkDevice /*device*/,
                                                          VkSwapchainKHR handle,
                                                          VkSwapchainTimeDomainPropertiesEXT* out,
                                                          uint64t* counter) -> VkResult {
  const auto Lock = lock();
  expect(findSwapchain(handle) != nullptr);

  if (counter != nullptr) {
    *counter = 1U;
  }

  if (out->pTimeDomains != nullptr && out->timeDomainCount != 0U) {
    *out->pTimeDomains   = VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT;
    *out->pTimeDomainIds = kLocalDomainId;
  }

  out->timeDomainCount = 1U;
  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL
getPastPresentationTiming(VkDevice /*device*/,
                          const VkPastPresentationTimingInfoEXT* info,
                          VkPastPresentationTimingPropertiesEXT* out) -> VkResult {
  const auto Lock = lock();
  expect(findSwapchain(info->swapchain) != nullptr);

  auto&            reports = state().reports;
  const dakt::span Out(out->pPresentationTimings, out->presentationTimingCount);
  const usize      Count = dakt::min(reports.size(), Out.size());

  for (usize i = 0U; i < Count; i++) {
    const Report& report   = reports[i];
    Out[i].presentId       = report.presentId;
    Out[i].timeDomain      = report.domain;
    Out[i].timeDomainId    = report.domainId;
    Out[i].reportComplete  = report.complete ? VK_TRUE : VK_FALSE;
    *Out[i].pPresentStages = {.stage = report.stage, .time = report.time};
  }

  reports.clear();

  out->presentationTimingCount = static_cast<uint32t>(Count);
  out->timingPropertiesCounter = state().timingCounter;
  out->timeDomainsCounter      = 1U;
  return VK_SUCCESS;
}

VKAPI_ATTR inline auto VKAPI_CALL getCalibratedTimestamps(VkDevice /*device*/,
                                                          uint32t                             count,
                                                          const VkCalibratedTimestampInfoKHR* infos,
                                                          uint64t* timestamps,
                                                          uint64t* maxDeviation) -> VkResult {
  const int64t     Now = HighResolutionClock::getCounter();
  const dakt::span Infos(infos, count);
  const dakt::span Timestamps(timestamps, count);

  for (usize i = 0U; i < Infos.size(); i++) {
    if (Infos[i].timeDomain == VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR) {
      Timestamps[i] = static_cast<uint64t>(Now);
    } else {
      Timestamps[i] = toLocalTime(Now);
    }
  }

  *maxDeviation = 0U;
  return VK_SUCCESS;
}

/// @brief Sets a feature flag if the chain has the structure
template <typename T>
void enable(const VkPhysicalDeviceFeatures2& features,
            VkStructureType                  sType,
            VkBool32 T::* member,
            bool          value) {
  if (T* pFeature = findStruct<T>(features.pNext, sType); pFeature != nullptr) {
    pFeature->*member = value ? VK_TRUE : VK_FALSE;
  }
}

inline void adjustFeatures(VkPhysicalDeviceFeatures2& features) {
  const Features& wanted = state().features;

  enable(features,
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR,
         &VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR::swapchainMaintenance1,
         wanted.swapchainMaintenance1);
  enable(features,
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR,
         &VkPhysicalDevicePresentIdFeaturesKHR::presentId,
         wanted.presentId);
  enable(features,
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR,
         &VkPhysicalDevicePresentWaitFeaturesKHR::presentWait,
         wanted.presentWait);
  enable(features,
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR,
         &VkPhysicalDevicePresentId2FeaturesKHR::presentId2,
         wanted.presentTiming);
  enable(features,
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR,
         &VkPhysicalDevicePresentWait2FeaturesKHR::presentWait2,
         wanted.presentTiming);
  enable(features,
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT,
         &VkPhysicalDevicePresentTimingFeaturesEXT::presentTiming,
         wanted.presentTiming);
}

/// @returns The device extensions that the wanted features need
[[nodiscard]] inline auto getExtensions(const Features& features)
  -> dakt::vector<dakt::string_view> {
  const auto                      Wanted = dakt::to_array<dakt::pair<bool, dakt::string_view>>({
   {features.swapchainMaintenance1,  VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME},
   {        features.mutableFormat, VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_EXTENSION_NAME},
   {  features.fullScreenExclusive,    VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME},
   {          features.hdrMetadata,             VK_EXT_HDR_METADATA_EXTENSION_NAME},
   {            features.presentId,               VK_KHR_PRESENT_ID_EXTENSION_NAME},
   {          features.presentWait,             VK_KHR_PRESENT_WAIT_EXTENSION_NAME},
   {        features.presentTiming,             VK_KHR_PRESENT_ID_2_EXTENSION_NAME},
   {        features.presentTiming,           VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME},
   {        features.presentTiming,           VK_EXT_PRESENT_TIMING_EXTENSION_NAME},
   {        features.presentTiming,    VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME},
  });

  dakt::vector<dakt::string_view> result;

  for (const auto& [IsWanted, Name] : Wanted) {
    if (IsWanted) {
      result.push_back(Name);
    }
  }

  return result;
}

} // namespace detail

/// @brief Adds the device-level functions to the fake driver. Call once per test program.
///
/// Installs the functions of @c fake_vulkan_memory.hxx as well, so do not do that again.
inline void install() {
  using util::functionCast;

  memory::install();

  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkCreateSwapchainKHR", functionCast<PFN_vkVoidFunction>(&detail::createSwapchain)},
    {"vkDestroySwapchainKHR", functionCast<PFN_vkVoidFunction>(&detail::destroySwapchain)},
    {"vkGetSwapchainImagesKHR", functionCast<PFN_vkVoidFunction>(&detail::getSwapchainImages)},
    {"vkAcquireNextImageKHR", functionCast<PFN_vkVoidFunction>(&detail::acquireNextImage)},
    {"vkQueuePresentKHR", functionCast<PFN_vkVoidFunction>(&detail::queuePresent)},
    {"vkCreateSemaphore", functionCast<PFN_vkVoidFunction>(&detail::createSemaphore)},
    {"vkDestroySemaphore", functionCast<PFN_vkVoidFunction>(&detail::destroySemaphore)},
    {"vkCreateFence", functionCast<PFN_vkVoidFunction>(&detail::createFence)},
    {"vkDestroyFence", functionCast<PFN_vkVoidFunction>(&detail::destroyFence)},
    {"vkWaitForFences", functionCast<PFN_vkVoidFunction>(&detail::waitForFences)},
    {"vkResetFences", functionCast<PFN_vkVoidFunction>(&detail::resetFences)},
    {"vkSetHdrMetadataEXT", functionCast<PFN_vkVoidFunction>(&detail::setHdrMetadata)},
    {"vkWaitForPresentKHR", functionCast<PFN_vkVoidFunction>(&detail::waitForPresent)},
    {"vkWaitForPresent2KHR", functionCast<PFN_vkVoidFunction>(&detail::waitForPresent2)},
    {"vkSetSwapchainPresentTimingQueueSizeEXT", functionCast<PFN_vkVoidFunction>(&detail::setTimingQueueSize)},
    {"vkGetSwapchainTimingPropertiesEXT", functionCast<PFN_vkVoidFunction>(&detail::getSwapchainTiming)},
    {"vkGetSwapchainTimeDomainPropertiesEXT", functionCast<PFN_vkVoidFunction>(&detail::getSwapchainTimeDomains)},
    {"vkGetPastPresentationTimingEXT", functionCast<PFN_vkVoidFunction>(&detail::getPastPresentationTiming)},
    {"vkGetCalibratedTimestampsKHR", functionCast<PFN_vkVoidFunction>(&detail::getCalibratedTimestamps)},
  }));
  // clang-format on
}

/// @brief Entry point of the fake driver with the instance-level functions of surfaces
VKAPI_ATTR inline auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  using util::functionCast;

  // clang-format off
  static const auto kFunctions = dakt::to_array<FunctionEntry>({
    {"vkCreateWin32SurfaceKHR", functionCast<PFN_vkVoidFunction>(&detail::createSurface)},
    {"vkDestroySurfaceKHR", functionCast<PFN_vkVoidFunction>(&detail::destroySurface)},
    {"vkGetPhysicalDeviceSurfaceCapabilitiesKHR", functionCast<PFN_vkVoidFunction>(&detail::getSurfaceCapabilities)},
    {"vkGetPhysicalDeviceSurfaceCapabilities2KHR", functionCast<PFN_vkVoidFunction>(&detail::getSurfaceCapabilities2)},
    {"vkGetPhysicalDeviceSurfaceFormatsKHR", functionCast<PFN_vkVoidFunction>(&detail::getSurfaceFormats)},
    {"vkGetPhysicalDeviceSurfaceFormats2KHR", functionCast<PFN_vkVoidFunction>(&detail::getSurfaceFormats2)},
    {"vkGetPhysicalDeviceSurfacePresentModesKHR", functionCast<PFN_vkVoidFunction>(&detail::getSurfacePresentModes)},
    {"vkGetPhysicalDeviceSurfacePresentModes2EXT", functionCast<PFN_vkVoidFunction>(&detail::getSurfacePresentModes2)},
    {"vkGetPhysicalDeviceCalibrateableTimeDomainsKHR", functionCast<PFN_vkVoidFunction>(&detail::getCalibrateableTimeDomains)},
  });
  // clang-format on

  auto* pfnFunction = fake::detail::findFunction(kFunctions, name);
  return pfnFunction != nullptr ? pfnFunction : memory::getInstanceProcAddr(instance, name);
}

/// @brief Resets the state and creates a backend device on the fake driver
/// @param features What the driver supports
/// @param config Configuration in the form of the @c SWVK_CONFIG environment variable
[[nodiscard]] inline auto createDevice(const Features& features = {}, const char* config = "")
  -> Rc<SwvkDevice> {
  constexpr VkDeviceSize kLocalHeap = 256U * memory::kMib;
  constexpr VkDeviceSize kHostHeap  = 128U * memory::kMib;

  state()                           = State();
  state().features                  = features;

  Device device;
  device.driverId       = features.driver;
  device.driverVersion  = ~0U;
  device.adjustFeatures = &detail::adjustFeatures;
  device.heaps          = {
   {.size = kLocalHeap, .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT},
   { .size = kHostHeap,                              .flags = 0U},
  };

  for (const dakt::string_view Name : detail::getExtensions(features)) {
    device.extensions.emplace_back(Name);
  }

  driver().devices            = {device};
  driver().instanceExtensions = {
   VK_KHR_SURFACE_EXTENSION_NAME,
   VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
  };

  if (features.surfaceCapabilities2) {
    driver().instanceExtensions.emplace_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    driver().instanceExtensions.emplace_back(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
  }

  ::SetEnvironmentVariableA("SWVK_CONFIG", config);

  // The device keeps the instance alive
  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &presenter::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

} // namespace test::fake::presenter

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_PRESENTER_HXX
