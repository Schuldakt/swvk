/// @file presenter_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the presenter on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <limits>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <config/config.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_presenter.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/presenter.hxx>
#include <sync/signal.hxx>
#include <util/error.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>
#include <wsi/window.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::presenter;

static_assert(!dakt::is_copy_constructible_v<Presenter>);
static_assert(!dakt::is_move_constructible_v<Presenter>);

constexpr VkColorSpaceKHR kSrgb    = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
constexpr VkColorSpaceKHR kHdr10   = VK_COLOR_SPACE_HDR10_ST2084_EXT;
constexpr VkColorSpaceKHR kScRgb   = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;

/// What Direct3D 9 asks for with its most common back buffer format
constexpr VkSurfaceFormatKHR kBgra = {.format = VK_FORMAT_B8G8R8A8_UNORM, .colorSpace = kSrgb};

/// The features that a current driver has
constexpr fake::Features kModern   = {
 .surfaceCapabilities2  = true,
 .swapchainMaintenance1 = true,
 .mutableFormat         = true,
};

constexpr fake::Features kTiming = {
 .surfaceCapabilities2  = true,
 .swapchainMaintenance1 = true,
 .mutableFormat         = true,
 .presentTiming         = true,
};

constexpr uint64t kNsPerSecond = 1'000'000'000U;
/// 60 Hz
constexpr uint64t kRefreshNs   = 16'666'666U;

/// @brief Steps through values without any visible pattern
class Sequence {

  public:
    /// @returns A number below @p count
    [[nodiscard]] auto next(uint32t count) noexcept -> uint32t {
      constexpr uint64t kStep    = 0x9E3779B97F4A7C15ULL;
      constexpr uint64t kFactor  = 0xBF58476D1CE4E5B9ULL;
      constexpr uint32t kShift   = 32U;

      m_value                   += kStep;
      return static_cast<uint32t>(((m_value ^ (m_value >> kShift)) * kFactor) >> kShift) % count;
    }

  private:
    uint64t m_value = 0U;
};

/// Timeline semaphores of the submission queue, which every device has
constexpr usize kDeviceSemaphores = 2U;

/// @returns The number of semaphores that presenters have created and not destroyed
auto presenterSemaphores() -> usize {
  return fake::state().semaphores.size() - kDeviceSemaphores;
}

/// @returns Whether only the objects of the device are left
auto isEmpty() -> bool {
  return fake::state().surfaces.empty()
         && presenterSemaphores()
         == 0U
         && fake::state().fences.empty()
         && fake::state().liveSwapchains()
         == 0U;
}

/// @brief A presenter on the fake driver
class Setup {

  public:
    explicit Setup(const fake::Features& features = {}, const char* config = "")
        : m_device(fake::createDevice(features, config))
        , m_signal(makeRc<sync::Fence>()) {}

    [[nodiscard]] auto device() const noexcept -> const Rc<SwvkDevice>& { return m_device; }

    [[nodiscard]] auto signal() const noexcept -> sync::Fence& { return *m_signal; }

    [[nodiscard]] auto presenter() const noexcept -> Presenter& { return *m_presenter; }

    /// @brief Creates the presenter, after the test has changed the state of the driver
    void create(const PresenterDesc& desc = {}, bool useSignal = true) {
      const auto CreateSurface = [vki = m_device->vki()](VkSurfaceKHR* surface) -> VkResult {
        return wsi::createSurface(
          ::GetDesktopWindow(), vki->getLoaderProc(), vki->instance(), surface);
      };

      m_presenter = makeRc<Presenter>(
        m_device, useSignal ? Rc<sync::Signal>(m_signal) : Rc<sync::Signal>(), desc, CreateSurface);
      m_presenter->setSurfaceFormat(kBgra);
      m_presenter->setSurfaceExtent({.width = fake::kDefaultWidth, .height = fake::kDefaultHeight});
    }

    /// @brief Destroys the presenter
    void               destroy() { m_presenter = nullptr; }

    [[nodiscard]] auto acquire() -> VkResult {
      m_image = nullptr;
      return m_presenter->acquireNextImage(m_sync, m_image);
    }

    [[nodiscard]] auto sync() const noexcept -> const PresenterSync& { return m_sync; }

    [[nodiscard]] auto image() const noexcept -> const Rc<SwvkImage>& { return m_image; }

    /// @brief Presents the acquired image and waits until the frame is done
    [[nodiscard]] auto present() -> VkResult {
      m_frame_id            += 1U;
      const VkResult Status  = m_presenter->presentImage(m_frame_id);
      m_presenter->signalFrame(m_frame_id);
      m_signal->wait(m_frame_id);
      return Status;
    }

    /// @brief Acquires and presents an image
    [[nodiscard]] auto frame() -> bool {
      return acquire() == VK_SUCCESS && present() == VK_SUCCESS;
    }

    /// @returns ID of the last frame
    [[nodiscard]] auto frameId() const noexcept -> uint64t { return m_frame_id; }

  private:
    Rc<SwvkDevice>  m_device;
    Rc<sync::Fence> m_signal;
    Rc<Presenter>   m_presenter;

    PresenterSync   m_sync;
    Rc<SwvkImage>   m_image;
    uint64t         m_frame_id = 0U;
};

/// @returns The swap chain that was created last
auto lastSwapchain() -> const fake::Swapchain& {
  return *fake::state().swapchains.back();
}

/// @returns The present operation that was queued last
auto lastPresent() -> fake::Present {
  const auto Lock = fake::lock();
  return fake::state().presents.back();
}

/// @brief Destroys the presenter and checks that nothing is left and nothing was misused
void finish(test::Checker& checker, Setup& setup, dakt::string_view what) {
  setup.destroy();
  checker.check(isEmpty(), dakt::format("{}: every object is destroyed", what));
  checker.check(fake::state().errors == 0, dakt::format("{}: Vulkan is used correctly", what));
}

// Upstream's selection functions, restated

auto referenceColorSpace(dakt::span<const VkSurfaceFormatKHR> supported, VkColorSpaceKHR desired)
  -> VkColorSpaceKHR {
  VkColorSpaceKHR fallback = supported[0].colorSpace;

  for (const VkSurfaceFormatKHR& entry : supported) {
    if (entry.colorSpace == desired) {
      return desired;
    }

    if (entry.colorSpace == kSrgb) {
      fallback = entry.colorSpace;
    }
  }

  for (const auto& [From, To] : {dakt::pair(kScRgb, kHdr10), dakt::pair(kHdr10, kScRgb)}) {
    for (const VkSurfaceFormatKHR& entry : supported) {
      if (From == desired && entry.colorSpace == To) {
        return To;
      }
    }
  }

  return fallback;
}

/// Upstream's list for sRGB. Those for HDR10 and scRGB are the last 5 and the last one of these.
constexpr auto  kReferenceFormats = dakt::to_array<VkFormat>({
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
constexpr usize kHdr10Count       = 5U;

auto            referenceList(VkColorSpaceKHR colorSpace) -> dakt::span<const VkFormat> {
  const dakt::span<const VkFormat> All(kReferenceFormats);

  switch (colorSpace) {
    case kSrgb : return All;
    case kHdr10: return All.last(kHdr10Count);
    case kScRgb: return All.last(1U);
    default    : return {};
  }
}

auto referenceSupport(dakt::span<const VkSurfaceFormatKHR> supported,
                      VkFormat                             format,
                      VkColorSpaceKHR                      colorSpace) -> bool {
  bool result = false;

  for (const VkSurfaceFormatKHR& entry : supported) {
    result = result || (entry.colorSpace == colorSpace && entry.format == format);
  }

  return result;
}

auto referenceFormat(dakt::span<const VkSurfaceFormatKHR> supported,
                     VkColorSpaceKHR                      colorSpace,
                     VkFormat                             format) -> VkFormat {
  if (const auto Pair = vk::getSrgbFormatPair(format); Pair.first != VK_FORMAT_UNDEFINED) {
    format = Pair.first;
  }

  VkFormat fallback = VK_FORMAT_UNDEFINED;

  for (const VkSurfaceFormatKHR& entry : supported) {
    if (entry.colorSpace == colorSpace) {
      if (entry.format == format) {
        return entry.format;
      }

      if (fallback == VK_FORMAT_UNDEFINED) {
        fallback = entry.format;
      }
    }
  }

  bool desiredFound = false;

  for (const VkFormat Candidate : referenceList(colorSpace)) {
    if (Candidate == format) {
      desiredFound = true;
    }

    if (referenceSupport(supported, Candidate, colorSpace)) {
      fallback = Candidate;

      if (desiredFound) {
        break;
      }
    }
  }

  return fallback;
}

void checkFormatSelection(test::Checker& checker) {
  constexpr uint32t kRounds     = 60'000U;
  constexpr uint32t kMaxFormats = 8U;

  // Two color spaces that have fallbacks, sRGB, and one that is unknown to the presenter
  constexpr auto kColorSpaces   = dakt::to_array<VkColorSpaceKHR>(
    {kSrgb, kHdr10, kScRgb, VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT});

  dakt::vector<VkFormat> formats(kReferenceFormats.begin(), kReferenceFormats.end());
  formats.push_back(VK_FORMAT_B8G8R8A8_SRGB);
  formats.push_back(VK_FORMAT_R8G8B8A8_SRGB);
  formats.push_back(VK_FORMAT_A8B8G8R8_SRGB_PACK32);
  formats.push_back(VK_FORMAT_R8G8B8_UNORM);
  formats.push_back(VK_FORMAT_UNDEFINED);

  Sequence   sequence;
  const auto MakeFormat = [&](usize count) -> VkSurfaceFormatKHR {
    return {
     .format     = formats[sequence.next(static_cast<uint32t>(count))],
     .colorSpace = kColorSpaces[sequence.next(static_cast<uint32t>(kColorSpaces.size()))],
    };
  };

  dakt::vector<VkSurfaceFormatKHR> supported;

  for (uint32t round = 0U; round < kRounds; round++) {
    supported.clear();

    for (uint32t i = sequence.next(kMaxFormats) + 1U; i != 0U; i--) {
      // A surface never supports the undefined format, but it can be asked for
      supported.push_back(MakeFormat(formats.size() - 1U));
    }

    const VkSurfaceFormatKHR Desired    = MakeFormat(formats.size());
    const VkSurfaceFormatKHR Actual     = Presenter::pickSurfaceFormat(supported, Desired);

    const VkColorSpaceKHR    ColorSpace = referenceColorSpace(supported, Desired.colorSpace);
    const VkFormat           Format =
      referenceFormat(supported,
                      ColorSpace,
                      ColorSpace == Desired.colorSpace ? Desired.format : VK_FORMAT_UNDEFINED);

    checker.check(Actual.colorSpace == ColorSpace && Actual.format == Format,
                  "the same format as upstream");
  }
}

void checkUsualFormats(test::Checker& checker) {
  const auto Pick = [](dakt::span<const VkSurfaceFormatKHR> supported,
                       VkFormat                             format,
                       VkColorSpaceKHR                      colorSpace = kSrgb) -> VkFormat {
    return Presenter::pickSurfaceFormat(supported, {.format = format, .colorSpace = colorSpace})
      .format;
  };

  // What the Windows drivers offer
  constexpr auto kSupported = dakt::to_array<VkSurfaceFormatKHR>({
   {           .format = VK_FORMAT_B8G8R8A8_SRGB,  .colorSpace = kSrgb},
   {          .format = VK_FORMAT_B8G8R8A8_UNORM,  .colorSpace = kSrgb},
   {.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32, .colorSpace = kHdr10},
   {     .format = VK_FORMAT_R16G16B16A16_SFLOAT, .colorSpace = kScRgb},
  });

  checker.check(Pick(kSupported, VK_FORMAT_B8G8R8A8_UNORM) == VK_FORMAT_B8G8R8A8_UNORM,
                "X8R8G8B8 is supported");
  checker.check(Pick(kSupported, VK_FORMAT_B8G8R8A8_SRGB) == VK_FORMAT_B8G8R8A8_UNORM,
                "sRGB formats are replaced");
  checker.check(Pick(kSupported, VK_FORMAT_R8G8B8A8_UNORM) == VK_FORMAT_B8G8R8A8_UNORM,
                "X8B8G8R8 has the same quality");
  checker.check(Pick(kSupported, VK_FORMAT_R5G6B5_UNORM_PACK16) == VK_FORMAT_B8G8R8A8_UNORM,
                "R5G6B5 gets a better format");
  checker.check(Pick(kSupported, VK_FORMAT_A2R10G10B10_UNORM_PACK32) == VK_FORMAT_B8G8R8A8_UNORM,
                "10 bits are not available in sRGB");
  checker.check(Pick(kSupported, VK_FORMAT_B8G8R8A8_UNORM, kHdr10)
                  == VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                "8 bits are not enough for HDR10");
  checker.check(Pick(dakt::span(kSupported).first(1U), VK_FORMAT_B8G8R8A8_UNORM)
                  == VK_FORMAT_B8G8R8A8_SRGB,
                "an sRGB format is better than nothing");

  const VkSurfaceFormatKHR Nothing = Presenter::pickSurfaceFormat({}, kBgra);
  checker.check(Nothing.format == VK_FORMAT_UNDEFINED && Nothing.colorSpace == kSrgb,
                "a surface without formats");
}

/// @brief Upstream's choice of a present mode, restated
auto referenceMode(dakt::span<const VkPresentModeKHR> supported,
                   uint32t                            syncInterval,
                   Tristate                           tearFree) -> VkPresentModeKHR {
  dakt::vector<VkPresentModeKHR> desired;

  if (syncInterval == 0U) {
    if (tearFree != Tristate::kTrue) {
      desired.push_back(VK_PRESENT_MODE_IMMEDIATE_KHR);
    }

    desired.push_back(VK_PRESENT_MODE_MAILBOX_KHR);
  } else if (tearFree == Tristate::kFalse) {
    desired.push_back(VK_PRESENT_MODE_FIFO_RELAXED_KHR);
  }

  for (const VkPresentModeKHR Mode : desired) {
    for (const VkPresentModeKHR Candidate : supported) {
      if (Candidate == Mode) {
        return Mode;
      }
    }
  }

  return VK_PRESENT_MODE_FIFO_KHR;
}

void checkModeSelection(test::Checker& checker) {
  constexpr auto kModes = dakt::to_array<VkPresentModeKHR>({
   VK_PRESENT_MODE_IMMEDIATE_KHR,
   VK_PRESENT_MODE_MAILBOX_KHR,
   VK_PRESENT_MODE_FIFO_KHR,
   VK_PRESENT_MODE_FIFO_RELAXED_KHR,
  });

  for (uint32t mask = 0U; mask < (1U << kModes.size()); mask++) {
    dakt::vector<VkPresentModeKHR> supported;

    for (usize i = 0U; i < kModes.size(); i++) {
      if ((mask & (1U << i)) != 0U) {
        supported.push_back(kModes[i]);
      }
    }

    for (const uint32t SyncInterval : {0U, 1U, 2U}) {
      for (const Tristate TearFree : {Tristate::kAuto, Tristate::kFalse, Tristate::kTrue}) {
        checker.check(Presenter::pickPresentMode(supported, SyncInterval, TearFree)
                        == referenceMode(supported, SyncInterval, TearFree),
                      "the same present mode as upstream");
      }
    }
  }

  checker.check(Presenter::pickPresentMode(kModes, 1U, Tristate::kAuto) == VK_PRESENT_MODE_FIFO_KHR,
                "vertical synchronization");
  checker.check(Presenter::pickPresentMode(kModes, 0U, Tristate::kAuto)
                  == VK_PRESENT_MODE_IMMEDIATE_KHR,
                "no vertical synchronization");
  checker.check(Presenter::pickPresentMode(kModes, 0U, Tristate::kTrue)
                  == VK_PRESENT_MODE_MAILBOX_KHR,
                "no vertical synchronization without tearing");
}

void checkExtentAndCount(test::Checker& checker) {
  constexpr uint32t        kRounds   = 20'000U;
  constexpr uint32t        kMaxSize  = 5'000U;
  constexpr uint32t        kAny      = dakt::numeric_limits<uint32t>::max();
  constexpr uint32t        kMaxCount = 10U;

  Sequence                 sequence;
  VkSurfaceCapabilitiesKHR caps = fake::State::defaultCapabilities();

  // Upstream's clamp
  const auto Clamp              = [](uint32t value, uint32t min, uint32t max) -> uint32t {
    if (value < min) {
      return min;
    }

    return value > max ? max : value;
  };

  for (uint32t round = 0U; round < kRounds; round++) {
    caps.minImageExtent = {.width = sequence.next(kMaxSize), .height = sequence.next(kMaxSize)};
    caps.maxImageExtent = {
     .width  = caps.minImageExtent.width + sequence.next(kMaxSize),
     .height = caps.minImageExtent.height + sequence.next(kMaxSize),
    };

    const VkExtent2D Desired = {
     .width  = sequence.next(2U * kMaxSize),
     .height = sequence.next(2U * kMaxSize),
    };

    caps.currentExtent        = {.width = kAny, .height = kAny};
    const VkExtent2D Expected = {
     .width  = Clamp(Desired.width, caps.minImageExtent.width, caps.maxImageExtent.width),
     .height = Clamp(Desired.height, caps.minImageExtent.height, caps.maxImageExtent.height),
    };
    checker.check(Presenter::pickImageExtent(caps, Desired) == Expected, "the size is clamped");

    // The size of the window wins, also while it is minimized
    caps.currentExtent = {.width = sequence.next(4U), .height = sequence.next(kMaxSize)};
    checker.check(Presenter::pickImageExtent(caps, Desired) == caps.currentExtent,
                  "the size of the window");
  }

  for (uint32t min = 0U; min < kMaxCount; min++) {
    checker.check(Presenter::pickImageCount(min, 0U) == min + 1U, "no upper limit");

    for (uint32t max = 1U; max < kMaxCount; max++) {
      checker.check(Presenter::pickImageCount(min, max) == (min + 1U > max ? max : min + 1U),
                    "one image more than necessary");
    }
  }
}

void checkPlainSwapchain(test::Checker& checker) {
  Setup setup;
  setup.create();
  checker.check(fake::state().surfaces.size() == 1U && fake::state().swapchains.empty(),
                "only the surface is created at first");
  checker.check(fake::state().surfaces.front()->window == ::GetDesktopWindow(),
                "the surface belongs to the window");

  checker.check(setup.acquire() == VK_SUCCESS, "an image can be acquired");

  const fake::Swapchain&          swapchain = lastSwapchain();
  const VkSwapchainCreateInfoKHR& info      = swapchain.info;

  checker.check(info.imageFormat == kBgra.format && info.imageColorSpace == kBgra.colorSpace,
                "format");
  checker.check(info.imageExtent
                  == VkExtent2D{.width = fake::kDefaultWidth, .height = fake::kDefaultHeight},
                "size");
  checker.check(info.minImageCount == 3U && info.imageArrayLayers == 1U, "image count");
  checker.check(info.presentMode == VK_PRESENT_MODE_FIFO_KHR, "present mode");
  checker.check(info.imageUsage
                  == (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT),
                "usage");
  checker.check(info.flags == 0U && swapchain.chain.empty(), "no extension is used");
  checker.check(info.clipped == VK_TRUE && info.oldSwapchain == VK_NULL_HANDLE, "other fields");

  // Twice as many as images since there is no way to tell when they can be used again
  checker.check(presenterSemaphores()
                  == usize{4U}
                  * info.minImageCount
                  && fake::state().fences.size()
                  == usize{2U}
                  * info.minImageCount,
                "semaphores");

  const SwvkImageCreateInfo& image = setup.image()->info();
  checker.check(image.format == kBgra.format && image.colorSpace == kSrgb, "image format");
  checker.check(image.layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR && image.shared == VK_TRUE,
                "image layout");
  checker.check(image.extent.width == fake::kDefaultWidth && image.viewFormats.empty(),
                "image size");
  checker.check(dakt::string_view(image.debugName).starts_with("Vulkan swap image 0"),
                "image name");

  checker.check(setup.present() == VK_SUCCESS, "the image can be presented");
  const fake::Present Present = lastPresent();
  checker.check(Present.semaphore == setup.sync().present && Present.imageIndex == 0U,
                "the image that was acquired");
  checker.check(Present.fence
                  == VK_NULL_HANDLE
                  && !Present.mode
                  && !Present.presentId
                  && !Present.presentId2
                  && !Present.timing,
                "nothing is chained");

  // The next image was acquired right after
  checker.check(fake::state().acquireCalls == 2, "early acquire");
  checker.check(setup.acquire() == VK_SUCCESS && fake::state().acquireCalls == 2,
                "the image that is acquired already is returned");
  checker.check(setup.present() == VK_SUCCESS && lastPresent().imageIndex == 1U, "second image");

  constexpr int kFrames = 20;

  for (int i = 0; i < kFrames; i++) {
    checker.check(setup.frame(), "many frames");
  }

  checker.check(fake::state().swapchains.size() == 1U, "the swap chain is not recreated");
  finish(checker, setup, "plain");
}

void checkModernSwapchain(test::Checker& checker) {
  fake::Features features      = kModern;
  features.fullScreenExclusive = true;
  features.presentId           = true;
  features.presentWait         = true;

  for (const bool bAllowFse : {false, true}) {
    Setup setup(features, bAllowFse ? "swvk.allowFse = True" : "");
    setup.create();
    checker.check(setup.frame(), "a frame");

    const fake::Swapchain& swapchain = lastSwapchain();
    checker.check(swapchain.info.flags == VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR,
                  "a mutable swap chain");
    checker.check(swapchain.info.imageFormat
                    == VK_FORMAT_B8G8R8A8_UNORM
                    && swapchain.viewFormats
                    == dakt::vector{VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB},
                  "with both formats");
    checker.check(swapchain.fullScreen
                    == (bAllowFse ? VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT
                                  : VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT),
                  "fullscreen mode");
    checker.check(swapchain.chain.size() == 3U, "nothing else is chained");

    const SwvkImageCreateInfo& image = setup.image()->info();
    checker.check(image.format == VK_FORMAT_B8G8R8A8_SRGB && image.viewFormats.size() == 2U,
                  "images are written as sRGB");
    checker.check(image.flags
                    == (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT),
                  "image flags");

    checker.check(presenterSemaphores()
                    == 2U
                    * swapchain.images.size()
                    && fake::state().fences.size()
                    == swapchain.images.size(),
                  "one set of semaphores per image");

    const fake::Present Present = lastPresent();
    checker.check(Present.fence == setup.sync().fence, "present fence");
    checker.check(Present.mode == VK_PRESENT_MODE_FIFO_KHR, "present mode");
    checker.check(Present.presentId == setup.frameId() && !Present.presentId2, "present ID");

    // Every semaphore is used again only after its fence
    for (usize i = 0U; i < 3U * swapchain.images.size(); i++) {
      checker.check(setup.frame(), "many frames");
    }

    {
      const auto Lock = fake::lock();
      checker.check(fake::state().presentWaits.size() == setup.frameId(),
                    "every frame is waited for");
      checker.check(fake::state().fenceWaits != 0, "present fences are waited for");
    }

    finish(checker, setup, "modern");
  }
}

void checkFormatChange(test::Checker& checker) {
  Setup setup(kModern);
  fake::state().formats = {
   kBgra,
   {.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32, .colorSpace = kHdr10},
  };
  setup.create();
  checker.check(setup.frame(), "a frame");

  // The same format again
  setup.presenter().setSurfaceFormat(kBgra);
  checker.check(setup.frame() && fake::state().swapchains.size() == 1U, "nothing has changed");

  setup.presenter().setSurfaceFormat(
    {.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32, .colorSpace = kHdr10});
  checker.check(setup.frame() && fake::state().swapchains.size() == 2U, "the format has changed");
  checker.check(lastSwapchain().info.imageColorSpace
                  == kHdr10
                  && lastSwapchain().info.flags
                  == 0U
                  && setup.image()->info().format
                  == VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                "a format without an sRGB version");

  checker.check(setup.presenter().supportsColorSpace(kSrgb), "sRGB");
  checker.check(setup.presenter().supportsColorSpace(kHdr10), "HDR10");
  checker.check(setup.presenter().supportsColorSpace(kScRgb), "scRGB is converted to HDR10");
  checker.check(!setup.presenter().supportsColorSpace(VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT),
                "an unsupported color space");

  finish(checker, setup, "format");
}

void checkPresentModes(test::Checker& checker) {
  constexpr uint32t kFifoMin      = 2U;
  constexpr uint32t kImmediateMin = 4U;
  constexpr uint32t kImmediateMax = 16U;

  {
    // With maintenance1, one swap chain can do both
    Setup setup(kModern);
    fake::state().compatibleModes = {
     VK_PRESENT_MODE_FIFO_KHR,
     VK_PRESENT_MODE_MAILBOX_KHR,
     VK_PRESENT_MODE_IMMEDIATE_KHR,
    };
    fake::state().modeCounts = {
     {     VK_PRESENT_MODE_FIFO_KHR,                 {.min = kFifoMin, .max = 0U}},
     {VK_PRESENT_MODE_IMMEDIATE_KHR, {.min = kImmediateMin, .max = kImmediateMax}},
    };
    setup.create();
    checker.check(setup.frame() && lastPresent().mode == VK_PRESENT_MODE_FIFO_KHR,
                  "vertical synchronization is the default");
    checker.check(lastSwapchain().presentModes
                    == dakt::vector{VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR},
                  "only the modes that are used");
    checker.check(lastSwapchain().info.minImageCount == kImmediateMin + 1U,
                  "enough images for both modes");

    setup.presenter().setSyncInterval(0U);
    checker.check(setup.frame() && lastPresent().mode == VK_PRESENT_MODE_IMMEDIATE_KHR,
                  "synchronization is turned off");
    setup.presenter().setSyncInterval(3U);
    checker.check(setup.frame() && lastPresent().mode == VK_PRESENT_MODE_FIFO_KHR,
                  "synchronization is turned on");
    checker.check(fake::state().swapchains.size() == 1U, "the swap chain is kept");
    finish(checker, setup, "dynamic present modes");
  }

  for (const bool bMaintenance : {false, true}) {
    // The modes cannot be changed
    Setup setup(bMaintenance ? kModern : fake::Features());
    setup.create();
    checker.check(setup.frame(), "a frame");

    setup.presenter().setSyncInterval(0U);
    checker.check(setup.frame() && fake::state().swapchains.size() == 2U,
                  "a new swap chain is created");
    checker.check(lastSwapchain().info.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR,
                  "with the other mode");
    finish(checker, setup, "static present modes");
  }

  {
    Setup setup({}, "swvk.tearFree = True");
    fake::state().presentModes = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR};
    setup.create();
    checker.check(setup.frame(), "a frame");

    // Both intervals use the same mode, so nothing has to change
    setup.presenter().setSyncInterval(0U);
    checker.check(setup.frame()
                    && fake::state().swapchains.size()
                    == 1U
                    && lastSwapchain().info.presentMode
                    == VK_PRESENT_MODE_FIFO_KHR,
                  "tearing is not allowed");
    finish(checker, setup, "tear free");
  }
}

void checkRecreation(test::Checker& checker) {
  constexpr VkExtent2D kNewSize = {.width = 1'920U, .height = 1'080U};

  for (const VkResult Status : {VK_ERROR_OUT_OF_DATE_KHR, VK_SUBOPTIMAL_KHR}) {
    // When the image is acquired
    Setup setup(kModern);
    setup.create();
    checker.check(setup.acquire() == VK_SUCCESS, "first image");
    fake::state().capabilities.currentExtent = kNewSize;
    fake::state().acquireResults             = {Status};
    checker.check(setup.present() == VK_SUCCESS && fake::state().swapchains.size() == 1U,
                  "the swap chain is not recreated by the submission thread");
    checker.check(setup.acquire()
                    == VK_SUCCESS
                    && fake::state().swapchains.size()
                    == 2U
                    && fake::state().liveSwapchains()
                    == 1U,
                  "the swap chain is recreated");
    checker.check(lastSwapchain().info.imageExtent
                    == kNewSize
                    && setup.image()->info().extent.width
                    == kNewSize.width,
                  "with the new size");
    checker.check(setup.present() == VK_SUCCESS, "and can be used");

    // When it is presented
    checker.check(setup.acquire() == VK_SUCCESS, "next image");
    fake::state().presentResults = {Status};
    const int iAcquireCalls      = fake::state().acquireCalls;
    checker.check(setup.present() == Status && fake::state().acquireCalls == iAcquireCalls,
                  "no image is acquired after a failure");
    checker.check(setup.frame() && fake::state().swapchains.size() == 3U,
                  "the swap chain is recreated again");
    checker.check(fake::state().surfacesCreated == 1, "the surface is kept");
    finish(checker, setup, "recreation");
  }
}

void checkFreshSwapchain(test::Checker& checker) {
  Setup setup(kModern);
  setup.create();

  // One that is out of date right away is reported as no swap chain
  fake::state().acquireResults = {VK_ERROR_OUT_OF_DATE_KHR, VK_ERROR_OUT_OF_DATE_KHR};
  checker.check(setup.acquire() == VK_NOT_READY && setup.image() == nullptr, "out of date");
  checker.check(setup.acquire() == VK_NOT_READY, "still out of date");
  checker.check(setup.frame(), "back to normal");

  // Suboptimal images are used
  setup.presenter().invalidateSurface();
  fake::state().acquireResults = {VK_SUBOPTIMAL_KHR};
  checker.check(setup.acquire() == VK_SUBOPTIMAL_KHR && setup.image() != nullptr, "suboptimal");
  checker.check(setup.present() == VK_SUCCESS, "a suboptimal image is presented");

  // Other errors are passed on
  setup.presenter().invalidateSurface();
  fake::state().acquireResults = {VK_ERROR_DEVICE_LOST};
  checker.check(setup.acquire() == VK_ERROR_DEVICE_LOST, "the device is lost");
  finish(checker, setup, "fresh swap chain");
}

void checkMinimized(test::Checker& checker) {
  Setup setup;
  setup.create();
  checker.check(setup.frame(), "a frame");

  const VkExtent2D Size                    = fake::state().capabilities.currentExtent;
  fake::state().capabilities.currentExtent = {.width = 0U, .height = 0U};
  setup.presenter().setSurfaceExtent({.width = 1U, .height = 1U});

  checker.check(setup.acquire() == VK_NOT_READY && fake::state().liveSwapchains() == 0U,
                "a minimized window has no swap chain");
  checker.check(setup.acquire() == VK_NOT_READY, "it can be asked again");

  fake::state().capabilities.currentExtent = Size;
  checker.check(setup.frame(), "the window is restored");
  finish(checker, setup, "minimized");
}

void checkSurfaceLoss(test::Checker& checker) {
  Setup setup(kModern);
  setup.create();

  fake::state().capabilitiesResults = {VK_ERROR_SURFACE_LOST_KHR};
  checker.check(setup.acquire() == VK_SUCCESS && fake::state().surfacesCreated == 2,
                "a lost surface is replaced");
  checker.check(setup.present() == VK_SUCCESS, "and can be used");

  setup.presenter().invalidateSurface();
  checker.check(
    setup.frame() && fake::state().surfacesCreated == 3 && fake::state().surfaces.size() == 1U,
    "an invalidated surface is replaced");

  // The surface cannot be created again at first
  setup.presenter().invalidateSurface();
  fake::state().surfaceResults = {VK_ERROR_NATIVE_WINDOW_IN_USE_KHR};
  checker.check(setup.acquire() == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR, "the window is in use");
  checker.check(setup.frame(), "the window is free again");

  setup.presenter().destroyResources();
  checker.check(isEmpty(), "the window can be used by somebody else");
  checker.check(setup.frame(), "the presenter can still be used");
  finish(checker, setup, "surface loss");
}

void checkSurfaceCreation(test::Checker& checker) {
  Setup setup;

  setup.create({.deferSurfaceCreation = true});
  checker.check(fake::state().surfacesCreated == 0, "the surface is created later");
  checker.check(setup.presenter().supportsColorSpace(kSrgb) && fake::state().surfacesCreated == 1,
                "it is created when it is needed");
  setup.destroy();

  fake::state().surfaceResults = {VK_ERROR_NATIVE_WINDOW_IN_USE_KHR};
  setup.create();
  checker.check(setup.frame(), "a window that is in use at first");
  setup.destroy();

  fake::state().surfaceResults = {VK_ERROR_OUT_OF_HOST_MEMORY};
  bool caught                  = false;

  try {
    setup.create();
  } catch (const SwvkError&) {
    caught = true;
  }

  checker.check(caught, "other errors are thrown");
  finish(checker, setup, "surface creation");
}

/// @brief A swap chain that cannot be completed must not be used
void checkIncompleteSwapchain(test::Checker& checker) {
  for (const fake::Features& features : {fake::Features(), kModern}) {
    Setup setup(features);
    setup.create();

    fake::state().swapchainResults = {VK_ERROR_INITIALIZATION_FAILED};
    checker.check(setup.acquire() == VK_ERROR_INITIALIZATION_FAILED, "no swap chain");

    fake::state().imagesResults = {VK_SUCCESS, VK_ERROR_OUT_OF_HOST_MEMORY};
    checker.check(setup.acquire() == VK_ERROR_OUT_OF_HOST_MEMORY, "no images");
    checker.check(fake::state().liveSwapchains() == 0U, "the swap chain is destroyed");

    fake::state().semaphoreResults = {VK_SUCCESS, VK_SUCCESS, VK_ERROR_OUT_OF_HOST_MEMORY};
    checker.check(setup.acquire() == VK_ERROR_OUT_OF_HOST_MEMORY, "no semaphores");
    checker.check(fake::state().liveSwapchains()
                    == 0U
                    && presenterSemaphores()
                    == 0U
                    && fake::state().fences.empty(),
                  "nothing is left of it");

    checker.check(setup.frame(), "the next attempt succeeds");
    finish(checker, setup, "incomplete swap chain");
  }
}

void checkFences(test::Checker& checker) {
  struct Case {
      VkResult   status = VK_SUCCESS;
      VkDriverId driver = VK_DRIVER_ID_MESA_RADV;
      /// Whether the driver has the bug of the Gamescope layer
      bool gamescope    = false;
      /// Whether the fence is expected to be signaled
      bool signaled     = false;
  };

  constexpr auto kCases = dakt::to_array<Case>({
   {.status = VK_ERROR_OUT_OF_DATE_KHR, .signaled = true},
   {.status = VK_ERROR_SURFACE_LOST_KHR, .signaled = true},
   {.status = VK_ERROR_DEVICE_LOST},
   {.status = VK_ERROR_OUT_OF_HOST_MEMORY},
   {.status = VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT, .signaled = true},
   {.status = VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT, .driver = VK_DRIVER_ID_NVIDIA_PROPRIETARY},
   {.status = VK_ERROR_OUT_OF_DATE_KHR, .gamescope = true},
  });

  for (const Case& entry : kCases) {
    ::SetEnvironmentVariableA("ENABLE_GAMESCOPE_WSI", entry.gamescope ? "1" : nullptr);

    fake::Features features = kModern;
    features.driver         = entry.driver;

    Setup setup(features);
    setup.create();
    checker.check(setup.acquire() == VK_SUCCESS, "an image");

    // A wait for a fence that is not signaled counts as an error
    fake::state().fenceBug       = !entry.signaled;
    fake::state().presentResults = {entry.status};
    checker.check(setup.present() == entry.status, "presenting fails");
    checker.check(setup.frame() && fake::state().fenceWaits == (entry.signaled ? 1 : 0),
                  "only a fence that is signaled is waited for");
    finish(checker, setup, "fences");
  }

  ::SetEnvironmentVariableA("ENABLE_GAMESCOPE_WSI", nullptr);
}

void checkHdrMetadata(test::Checker& checker) {
  constexpr float kLuminance = 1000.0F;

  auto            metadata   = vk::makeStruct<VkHdrMetadataEXT>(VK_STRUCTURE_TYPE_HDR_METADATA_EXT);
  metadata.maxLuminance      = kLuminance;

  for (const bool bSupported : {true, false}) {
    fake::Features features = kModern;
    features.hdrMetadata    = bSupported;

    Setup       setup(features);
    const auto& calls = fake::state().hdrMetadata;
    setup.create();
    checker.check(setup.frame() && calls.empty(), "no metadata");

    setup.presenter().setHdrMetadata(metadata);
    checker.check(setup.frame() && setup.frame() && calls.size() == (bSupported ? 1U : 0U),
                  "metadata is set once");
    checker.check(!bSupported || calls.back().maxLuminance == kLuminance, "the right metadata");

    setup.presenter().invalidateSurface();
    checker.check(setup.frame() && calls.size() == (bSupported ? 2U : 0U),
                  "metadata is set for a new swap chain");

    setup.presenter().setHdrMetadata(
      vk::makeStruct<VkHdrMetadataEXT>(VK_STRUCTURE_TYPE_APPLICATION_INFO));
    setup.presenter().invalidateSurface();
    checker.check(setup.frame() && calls.size() == (bSupported ? 2U : 0U), "metadata is removed");
    finish(checker, setup, "HDR metadata");
  }
}

void checkSignal(test::Checker& checker) {
  {
    Setup setup;
    setup.create();

    // The GPU is done before the frame was presented, and the other way around
    checker.check(setup.acquire() == VK_SUCCESS, "an image");
    setup.presenter().signalFrame(1U);
    checker.check(setup.signal().value() == 0U, "the frame was not presented yet");
    checker.check(setup.presenter().presentImage(1U) == VK_SUCCESS, "the frame is presented");
    setup.signal().wait(1U);

    checker.check(setup.acquire() == VK_SUCCESS, "an image");
    checker.check(setup.presenter().presentImage(2U) == VK_SUCCESS, "the frame is presented");
    checker.check(setup.signal().value() == 1U, "the GPU is not done yet");
    setup.presenter().signalFrame(2U);
    setup.signal().wait(2U);

    // Frames that fail are signaled as well
    checker.check(setup.acquire() == VK_SUCCESS, "an image");
    fake::state().presentResults = {VK_ERROR_SURFACE_LOST_KHR};
    checker.check(setup.presenter().presentImage(3U) == VK_ERROR_SURFACE_LOST_KHR, "failure");
    setup.presenter().signalFrame(3U);
    setup.signal().wait(3U);
    finish(checker, setup, "signal");
  }

  {
    // More frames than the queue holds, and nobody who takes them out again
    constexpr int kFrames = 100;

    Setup         setup;
    setup.create({}, false);

    for (int i = 1; i <= kFrames; i++) {
      checker.check(setup.acquire()
                      == VK_SUCCESS
                      && setup.presenter().presentImage(static_cast<uint64t>(i))
                      == VK_SUCCESS,
                    "a frame without a signal");
    }

    finish(checker, setup, "no signal");
  }

  {
    // Must not stop the thread
    Setup setup;
    setup.create();
    checker.check(setup.acquire() == VK_SUCCESS && setup.presenter().presentImage(0U) == VK_SUCCESS,
                  "a frame without an ID");
    checker.check(setup.frame() && setup.frame(), "more frames");
    finish(checker, setup, "no frame ID");
  }
}

/// @brief The limiter without help from the driver
void checkFrameRateLimit(test::Checker& checker) {
  constexpr double                     kFrameRate = 200.0;
  constexpr dakt::chrono::milliseconds kInterval(5);
  constexpr int                        kFrames = 10;

  // The front end passes a negative limit for the display refresh rate
  for (const double dSign : {1.0, -1.0}) {
    Setup setup;
    setup.create();
    setup.presenter().setFrameRateLimit(dSign * kFrameRate);
    checker.check(setup.frame(), "the first frame is not delayed");

    const PresenterTimingFeedback First = setup.presenter().queryPresentTiming();
    const auto                    Start =
      HighResolutionClock::getTimeFromCounter(static_cast<int64t>(First.presentTimeHost));
    checker.check(First.frameId == 1U && First.presentTimeHost != 0U, "feedback of a frame");

    for (int i = 1; i <= kFrames; i++) {
      checker.check(setup.frame(), "a frame");
      checker.check(HighResolutionClock::now() - Start >= i * kInterval, "it is not early");
    }

    checker.check(setup.presenter().queryPresentTiming().frameId == setup.frameId(),
                  "feedback of the last frame");
    checker.check(!lastPresent().timing, "the driver is not told");

    // Without a limit, nothing waits. The time is generous, since machines can be busy.
    constexpr int                   kManyFrames = 100;
    constexpr dakt::chrono::seconds kFastEnough(10);
    setup.presenter().setFrameRateLimit(0.0);
    const auto Unlimited = HighResolutionClock::now();

    for (int i = 0; i < kManyFrames; i++) {
      checker.check(setup.frame(), "a frame");
    }

    checker.check(HighResolutionClock::now() - Unlimited < kFastEnough, "the limit is removed");
    finish(checker, setup, "frame rate limit");
  }
}

/// @brief Presents a frame for which the driver reports the given time
auto reportFrame(Setup& setup, uint64t time) -> bool {
  if (setup.acquire() != VK_SUCCESS) {
    return false;
  }

  {
    const auto Lock = fake::lock();
    fake::state().reports.push_back({
     .presentId = setup.frameId() + 1U,
     .time      = time,
     .stage     = VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT,
    });
  }

  return setup.present() == VK_SUCCESS;
}

void checkAbsoluteTiming(test::Checker& checker) {
  constexpr double  kFrameRate  = 40.0;
  constexpr uint64t kIntervalNs = kNsPerSecond / 40U;
  constexpr uint32t kQueueSize  = 64U;
  /// Presentation that the driver reports is this long ago
  constexpr uint64t kPastNs     = 1'000'000U;

  Setup             setup(kTiming);
  fake::state().refreshDuration = kRefreshNs;
  fake::state().refreshInterval = kRefreshNs;
  setup.create();
  setup.presenter().setFrameRateLimit(kFrameRate);

  const uint64t First = fake::toLocalTime(HighResolutionClock::getCounter()) - kPastNs;
  checker.check(reportFrame(setup, First), "the first frame");

  constexpr VkSwapchainCreateFlagsKHR kFlags = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR
                                               | VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR
                                               | VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR
                                               | VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT;
  checker.check(lastSwapchain().info.flags == kFlags, "swap chain flags");
  checker.check(lastSwapchain().timingQueueSize == kQueueSize, "report queue size");

  const fake::Present Initial = lastPresent();
  checker.check(Initial.presentId2 == 1U && !Initial.presentId, "the newer present ID");
  checker.check(Initial.timing.has_value()
                  && Initial.timing->presentStageQueries
                  == VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT
                  && Initial.timing->targetTime
                  == 0U
                  && Initial.timing->timeDomainId
                  == fake::kLocalDomainId,
                "there is no target time without a reference");

  const PresenterTimingFeedback Feedback = setup.presenter().queryPresentTiming();
  checker.check(Feedback.frameId == 1U && Feedback.presentTimeLocal == First,
                "the time that the driver reported");

  // Converted to the host clock and back, up to the resolution of the clock and the calibration
  constexpr uint64t kToleranceNs = 1'000U;
  const uint64t     RoundTrip    = fake::toLocalTime(static_cast<int64t>(Feedback.presentTimeHost));
  checker.check(RoundTrip + kToleranceNs > First && First + kToleranceNs > RoundTrip,
                "converted to the host clock");

  constexpr int kFrames = 5;

  for (int i = 0; i < kFrames; i++) {
    checker.check(setup.frame(), "a frame without a report");

    const fake::Present Present = lastPresent();
    checker.check(Present.timing.has_value()
                    && Present.timing->targetTime
                    == First
                    + ((setup.frameId() - 1U) * kIntervalNs),
                  "the target is a multiple of the interval after the reference");
    checker.check(Present.timing.has_value()
                    && Present.timing->flags
                    == VK_PRESENT_TIMING_INFO_PRESENT_AT_NEAREST_REFRESH_CYCLE_BIT_EXT
                    && Present.timing->targetTimeDomainPresentStage
                    == VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT,
                  "target flags");
  }

  {
    const auto Lock = fake::lock();
    checker.check(fake::state().presentWaits == dakt::vector<uint64t>{1U},
                  "only the frame without a target time is waited for");
  }

  // At the refresh rate of the display the driver does not need a target
  constexpr double kNativeRate = 60.0;
  setup.presenter().setFrameRateLimit(kNativeRate);
  checker.check(setup.frame(), "a frame");
  const fake::Present Native = lastPresent();
  checker.check(Native.timing.has_value()
                  && Native.timing->targetTimeDomainPresentStage
                  == 0U
                  && Native.timing->presentStageQueries
                  != 0U,
                "native refresh rate");

  // Timing is of no use without vertical synchronization
  setup.presenter().setSyncInterval(0U);
  checker.check(setup.frame() && !lastPresent().timing, "no vertical synchronization");
  finish(checker, setup, "absolute timing");
}

void checkReportQueue(test::Checker& checker) {
  constexpr uint64t kQueueSize = 64U;

  Setup             setup(kTiming);
  fake::state().refreshDuration = kRefreshNs;
  setup.create();

  // The driver never reports anything, so its queue would overflow
  for (uint64t i = 1U; i <= kQueueSize + 3U; i++) {
    checker.check(setup.frame() && lastPresent().timing.has_value() == (i <= kQueueSize),
                  "no more reports than the queue holds");
  }

  // A report that is not complete does not count, one that is does
  checker.check(setup.acquire() == VK_SUCCESS, "an image");
  {
    const auto Lock = fake::lock();
    fake::state().reports.push_back({.presentId = 3U, .complete = false});
    fake::state().reports.push_back({.presentId = 2U});
  }
  checker.check(setup.present() == VK_SUCCESS && !lastPresent().timing, "the queue is full");
  checker.check(setup.frame() && lastPresent().timing.has_value(), "there is room again");
  finish(checker, setup, "report queue");
}

/// @brief Upstream's formula for relative timing, restated
/// @returns The frame interval, or 0 if relative timing cannot be used
auto referenceInterval(double frameRate, uint64t refreshNs) -> uint64t {
  constexpr auto kSecond   = static_cast<double>(kNsPerSecond);
  constexpr auto kHalf     = 0.5;
  constexpr auto kDivisor  = 100U;

  const auto     Interval  = static_cast<uint64t>(kSecond / frameRate);
  const auto     Threshold = static_cast<uint64t>(kSecond / (frameRate + kHalf));
  const uint64t  MaxDelta  = Interval / kDivisor;
  const uint64t  RealDelta = (Interval + MaxDelta) % refreshNs;

  if (Threshold <= refreshNs || RealDelta > 2U * MaxDelta) {
    return 0U;
  }

  return (Interval + MaxDelta) - RealDelta;
}

void checkRelativeTiming(test::Checker& checker) {
  constexpr double kFirstRate = 11.0;
  constexpr double kRateStep  = 0.37;
  constexpr int    kRates     = 400;

  Setup            setup(kTiming);
  fake::state().absoluteTiming  = false;
  fake::state().refreshDuration = kRefreshNs;
  setup.create();
  checker.check(setup.acquire() == VK_SUCCESS, "an image");

  int enabled = 0;

  for (int i = 0; i < kRates; i++) {
    const double  dRate    = kFirstRate + (i * kRateStep);
    const uint64t Expected = referenceInterval(dRate, kRefreshNs);
    setup.presenter().setFrameRateLimit(dRate);

    {
      // Keeps the report queue from filling up
      const auto Lock = fake::lock();
      fake::state().reports.push_back({.presentId = setup.frameId() + 1U});
    }

    checker.check(setup.present() == VK_SUCCESS, "a frame");

    const fake::Present Present   = lastPresent();
    const uint64t       Target    = Present.timing ? Present.timing->targetTime : 0U;
    const bool          bRelative = Present.timing
                                    && Present.timing->flags
                                    == VK_PRESENT_TIMING_INFO_PRESENT_AT_RELATIVE_TIME_BIT_EXT;

    checker.check(Target == Expected && bRelative == (Expected != 0U),
                  "the same interval as upstream");
    enabled += bRelative ? 1 : 0;
    checker.check(setup.acquire() == VK_SUCCESS, "an image");
  }

  checker.check(enabled > 0 && enabled < kRates, "both cases are covered");
  finish(checker, setup, "relative timing");
}

void checkVariableRefresh(test::Checker& checker) {
  constexpr double  kFrameRate  = 47.0;
  constexpr uint64t kIntervalNs = kNsPerSecond / 47U;

  Setup             setup(kTiming);
  fake::state().absoluteTiming  = false;
  fake::state().refreshDuration = kRefreshNs;
  fake::state().refreshInterval = dakt::numeric_limits<uint64t>::max();
  setup.create();
  setup.presenter().setFrameRateLimit(kFrameRate);
  checker.check(setup.frame(), "a frame");

  const fake::Present Present = lastPresent();
  checker.check(Present.timing.has_value() && Present.timing->targetTime == kIntervalNs,
                "any interval can be used with a variable refresh rate");
  checker.check(Present.timing.has_value()
                  && Present.timing->presentStageQueries
                  == VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT,
                "the stage for relative timing");

  // The display is changed to a fixed refresh rate that does not match
  {
    const auto Lock                = fake::lock();
    fake::state().refreshInterval  = kRefreshNs;
    fake::state().timingCounter   += 1U;
  }
  checker.check(setup.frame() && setup.frame(), "a frame");
  const fake::Present Fixed = lastPresent();
  checker.check(Fixed.timing.has_value() && Fixed.timing->targetTime == 0U,
                "the new display timing is used");

  // Nothing is known about the display
  {
    const auto Lock                = fake::lock();
    fake::state().refreshDuration  = 0U;
    fake::state().refreshInterval  = 0U;
    fake::state().timingCounter   += 1U;
  }
  checker.check(setup.frame() && setup.frame(), "a frame");
  const fake::Present Unknown = lastPresent();
  checker.check(Unknown.timing.has_value() && Unknown.timing->targetTime == 0U,
                "an unknown refresh rate");
  finish(checker, setup, "variable refresh rate");
}

/// @brief A monitor that sleeps while the swap chain is created and wakes up later
void checkUnknownRefresh(test::Checker& checker) {
  constexpr double kFrameRate = 50.0;
  /// Two frames after the first one, less the precision of the clocks
  constexpr uint64t kDelayNs  = 39'000'000U;
  constexpr uint64t kPastNs   = 1'000'000U;

  Setup             setup(kTiming);
  setup.create();
  setup.presenter().setFrameRateLimit(kFrameRate);

  const uint64t First = fake::toLocalTime(HighResolutionClock::getCounter()) - kPastNs;
  checker.check(reportFrame(setup, First), "the first frame");
  checker.check(setup.frame() && setup.frame(), "more frames");

  const fake::Present Unknown = lastPresent();
  checker.check(Unknown.timing.has_value()
                  && Unknown.timing->targetTime
                  == 0U
                  && Unknown.timing->targetTimeDomainPresentStage
                  == 0U,
                "the driver gets no target for a display that it does not know");
  checker.check(fake::toLocalTime(HighResolutionClock::getCounter()) >= First + kDelayNs,
                "the limit is still there");

  {
    const auto Lock                = fake::lock();
    fake::state().refreshDuration  = kRefreshNs;
    fake::state().timingCounter   += 1U;
  }

  const uint64t Second = fake::toLocalTime(HighResolutionClock::getCounter()) - kPastNs;
  checker.check(setup.frame() && reportFrame(setup, Second) && setup.frame(), "awake");
  const fake::Present Known = lastPresent();
  checker.check(Known.timing.has_value() && Known.timing->targetTimeDomainPresentStage != 0U,
                "the driver gets a target as soon as it knows the display");
  finish(checker, setup, "unknown refresh rate");
}

/// @brief A display that does not show any frame must not stop the application
void checkStalledDisplay(test::Checker& checker) {
  constexpr uint64t kStalledNs = kNsPerSecond / 20U;

  fake::Features    features   = kModern;
  features.presentId           = true;
  features.presentWait         = true;

  Setup setup(features);
  setup.create();
  fake::state().presentWaitResults = {VK_SUCCESS, VK_TIMEOUT, VK_TIMEOUT, VK_SUCCESS, VK_SUCCESS};

  for (int i = 0; i <= 4; i++) {
    checker.check(setup.frame(), "every frame is signaled");
  }

  {
    const auto Lock = fake::lock();
    checker.check(
      fake::state().presentWaitTimeouts
        == dakt::vector<uint64t>{kNsPerSecond, kNsPerSecond, kStalledNs, kStalledNs, kNsPerSecond},
      "waits are short until the display shows frames again");
  }

  // The display keeps all images: after a frame, and for the next attempt as well
  fake::state().acquireResults = {VK_TIMEOUT, VK_TIMEOUT};
  checker.check(setup.frame(), "a frame");
  checker.check(setup.acquire() == VK_NOT_READY, "the frame is left out");
  checker.check(setup.frame() && fake::state().swapchains.size() == 1U,
                "it goes on with the same swap chain");

  // The same for the fence of an earlier frame. All of them have been used by now.
  for (usize i = 0U; i < 2U * lastSwapchain().images.size(); i++) {
    checker.check(setup.frame(), "a frame");
  }

  fake::state().fenceWaitResults = {VK_TIMEOUT, VK_TIMEOUT};
  checker.check(setup.frame() && setup.acquire() == VK_NOT_READY, "the frame is left out");
  checker.check(setup.frame() && fake::state().swapchains.size() == 1U,
                "it goes on with the same swap chain");

  // A new swap chain without an image
  setup.presenter().setSurfaceExtent({.width = 1U, .height = 1U});
  fake::state().acquireResults = {VK_TIMEOUT};
  checker.check(setup.acquire() == VK_NOT_READY && setup.frame(), "a fresh swap chain");

  finish(checker, setup, "stalled display");
}

void checkTimingOption(test::Checker& checker) {
  Setup setup(kTiming, "swvk.enablePresentTiming = False");
  fake::state().refreshDuration = kRefreshNs;
  setup.create();
  checker.check(setup.frame()
                  && !lastPresent().timing
                  && (lastSwapchain().info.flags & VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT)
                  == 0U,
                "present timing can be turned off");
  finish(checker, setup, "timing option");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkFormatSelection(checker);
  checkUsualFormats(checker);
  checkModeSelection(checker);
  checkExtentAndCount(checker);

  checkPlainSwapchain(checker);
  checkModernSwapchain(checker);
  checkFormatChange(checker);
  checkPresentModes(checker);
  checkRecreation(checker);
  checkFreshSwapchain(checker);
  checkMinimized(checker);
  checkSurfaceLoss(checker);
  checkSurfaceCreation(checker);
  checkIncompleteSwapchain(checker);
  checkFences(checker);
  checkHdrMetadata(checker);

  checkSignal(checker);
  checkFrameRateLimit(checker);
  checkAbsoluteTiming(checker);
  checkReportQueue(checker);
  checkRelativeTiming(checker);
  checkVariableRefresh(checker);
  checkUnknownRefresh(checker);
  checkStalledDisplay(checker);
  checkTimingOption(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
