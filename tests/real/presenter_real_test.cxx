/// @file presenter_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Presents images to a window on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <ratio>
#include <span>
#include <string>
#include <string_view>

#include <com/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/presenter.hxx>
#include <sync/signal.hxx>
#include <util/error.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operators)
#include <vulkan/util.hxx>
#include <wsi/window.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::real::RealDevice;

constexpr int kWidth                 = 320;
constexpr int kHeight                = 240;
/// More than any driver has images
constexpr int                kFrames = 12;

constexpr VkSurfaceFormatKHR kFormat = {
 .format     = VK_FORMAT_B8G8R8A8_UNORM,
 .colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
};

/// @brief A window without a frame that is never shown
class HiddenWindow {

  public:
    HiddenWindow()
        : m_window(::CreateWindowExW(0U,
                                     L"STATIC",
                                     L"SWVK presenter test",
                                     WS_POPUP,
                                     0,
                                     0,
                                     kWidth,
                                     kHeight,
                                     nullptr,
                                     nullptr,
                                     ::GetModuleHandleW(nullptr),
                                     nullptr)) {
      if (m_window == nullptr) {
        throw SwvkError("Failed to create a window");
      }
    }

    ~HiddenWindow() { ::DestroyWindow(m_window); }

    HiddenWindow(const HiddenWindow&)                                  = delete;
    HiddenWindow(HiddenWindow&&)                                       = delete;
    auto               operator=(const HiddenWindow&) -> HiddenWindow& = delete;
    auto               operator=(HiddenWindow&&) -> HiddenWindow&      = delete;

    [[nodiscard]] auto handle() const noexcept -> HWND { return m_window; }

    void               resize(int width, int height) const noexcept {
      ::SetWindowPos(
        m_window, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      processMessages();
    }

    /// @brief Handles the messages of the window, as every application has to
    static void processMessages() noexcept {
      MSG message = {};

      while (::PeekMessageW(&message, nullptr, 0U, 0U, PM_REMOVE) != 0) {
        ::DispatchMessageW(&message);
      }
    }

  private:
    HWND m_window = nullptr;
};

/// @brief Does what the context and the swap chain do: clears images and presents them
class Renderer {

  public:
    Renderer(test::Checker& checker, const RealDevice& real, const HiddenWindow& window)
        : m_checker(&checker)
        , m_device(real.device())
        , m_signal(makeRc<sync::Fence>()) {
      const auto CreateSurface = [vki    = m_device->vki(),
                                  Window = window.handle()](VkSurfaceKHR* surface) -> VkResult {
        return wsi::createSurface(Window, vki->getLoaderProc(), vki->instance(), surface);
      };

      m_presenter =
        makeRc<Presenter>(m_device, Rc<sync::Signal>(m_signal), PresenterDesc(), CreateSurface);
      m_presenter->setSurfaceFormat(kFormat);
      m_presenter->setSurfaceExtent({.width = kWidth, .height = kHeight});
    }

    /// The queue must not release the last reference to the presenter
    ~Renderer() { m_device->waitForIdle(); }

    Renderer(const Renderer&)                                  = delete;
    Renderer(Renderer&&)                                       = delete;
    auto               operator=(const Renderer&) -> Renderer& = delete;
    auto               operator=(Renderer&&) -> Renderer&      = delete;

    [[nodiscard]] auto presenter() const noexcept -> Presenter& { return *m_presenter; }

    [[nodiscard]] auto image() const noexcept -> const Rc<SwvkImage>& { return m_image; }

    [[nodiscard]] auto frameId() const noexcept -> uint64t { return m_frame_id; }

    [[nodiscard]] auto acquire() -> VkResult {
      HiddenWindow::processMessages();
      m_image = nullptr;
      return m_presenter->acquireNextImage(m_sync, m_image);
    }

    /// @brief Clears the acquired image, presents it and waits until the frame is done
    ///
    /// Every other frame is presented by the submission queue, as the front end does it. The queue
    /// keeps the result of a present to itself, so the others are presented here to look at it.
    [[nodiscard]] auto present() -> VkResult {
      m_frame_id += 1U;
      draw();

      const VkResult Status = m_frame_id % 2U == 0U ? presentQueued() : presentDirectly();
      m_signal->wait(m_frame_id);
      return Status;
    }

    /// @brief Presents a number of frames
    void run(int count) {
      for (int i = 0; i < count; i++) {
        m_checker->check(acquire() == VK_SUCCESS && m_image != nullptr, "an image is acquired");

        if (m_image == nullptr) {
          return;
        }

        m_checker->check(present() == VK_SUCCESS, "an image is presented");
      }
    }

  private:
    test::Checker*     m_checker = nullptr;
    Rc<SwvkDevice>     m_device;
    Rc<sync::Fence>    m_signal;
    Rc<Presenter>      m_presenter;

    PresenterSync      m_sync;
    Rc<SwvkImage>      m_image;
    uint64t            m_frame_id = 0U;

    [[nodiscard]] auto presentQueued() -> VkResult {
      m_device->presentImage(m_presenter, m_frame_id);
      m_device->waitForIdle();
      return m_device->getDeviceStatus();
    }

    [[nodiscard]] auto presentDirectly() -> VkResult {
      m_device->lockSubmission();
      const VkResult Status = m_presenter->presentImage(m_frame_id);
      m_device->unlockSubmission();

      m_device->waitForIdle();
      m_presenter->signalFrame(m_frame_id);
      return Status;
    }

    void transition(const Rc<SwvkCommandList>& list, VkImageLayout from, VkImageLayout to) const {
      auto barrier =
        vk::makeStruct<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
      barrier.srcStageMask        = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
      barrier.srcAccessMask       = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      barrier.dstStageMask        = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
      barrier.dstAccessMask       = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      barrier.oldLayout           = from;
      barrier.newLayout           = to;
      barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.image               = m_image->handle();
      barrier.subresourceRange    = m_image->getAvailableSubresources();

      auto info = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
      info.imageMemoryBarrierCount = 1U;
      info.pImageMemoryBarriers    = &barrier;
      list->cmdPipelineBarrier(SwvkCmdBuffer::kExecBuffer, info);
    }

    /// @brief Submits a command list that clears the image
    void draw() const {
      const VkClearColorValue       Color = {};
      const VkImageSubresourceRange Range = m_image->getAvailableSubresources();

      const Rc<SwvkCommandList>     List  = m_device->createCommandList();
      List->init();
      List->setTrackingId(m_frame_id);
      List->setWsiSemaphores(m_sync);
      List->track(m_image, SwvkAccess::kWrite);

      transition(List, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      List->cmdClearColorImage(SwvkCmdBuffer::kExecBuffer,
                               m_image->handle(),
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               Color,
                               dakt::span(&Range, 1U));
      transition(List, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, m_image->info().layout);

      List->finalize();
      m_device->submitCommandList(List, 0U);
    }
};

/// @returns Whether a message is a known mistake of the validation layer
///
/// The presenter's thread waits for a frame with @c vkWaitForPresentKHR while other threads acquire
/// and present images. Vulkan allows that: the swap chain of the wait functions is an exception to
/// the rules for externally synchronized objects. Layers up to at least SDK 1.4.350 do not know
/// about the exception; later ones do.
auto isFalsePositive(dakt::string_view message) -> bool {
  constexpr auto kFunctions = dakt::to_array<dakt::string_view>({
   "vkAcquireNextImageKHR():",
   "vkQueuePresentKHR():",
   "vkWaitForPresentKHR():",
   "vkWaitForPresent2KHR():",
  });

  return message.starts_with("UNASSIGNED-Threading-MultipleThreads")
         && message.contains("VkSwapchainKHR")
         && dakt::ranges::any_of(kFunctions, [message](dakt::string_view name) -> bool {
              return message.contains(name);
            });
}

/// @brief Checks the messages of the validation layer except known mistakes, and ends the device
void finish(test::Checker& checker, RealDevice& real) {
  usize ignored = 0U;

  for (const dakt::string& message : real.takeMessages()) {
    if (isFalsePositive(message)) {
      ignored += 1U;
    } else {
      test::real::totals().messages += 1U;
      dakt::cerr << "validation message: " << message << '\n';
      checker.check(false, "no validation messages");
    }
  }

  if (ignored != 0U) {
    dakt::cout << "  ignored " << ignored << " threading messages about waiting for a present\n";
  }

  real.finish();
}

/// @brief Prints which of the optional features the driver has, since they decide what is tested
void printFeatures(const SwvkDevice& device) {
  const SwvkDeviceFeatures& features = device.features();
  const auto                Print    = [](dakt::string_view name, VkBool32 enabled) -> void {
    dakt::cout << "  " << name << ": " << (enabled != VK_FALSE ? "yes" : "no") << '\n';
  };

  Print("swapchain maintenance 1",
        features.khrSwapchainMaintenance1.swapchainMaintenance1
          | features.extSwapchainMaintenance1.swapchainMaintenance1);
  Print("mutable swap chain", features.khrSwapchainMutableFormat);
  Print("fullscreen exclusive", features.extFullScreenExclusive);
  Print("present ID", features.khrPresentId.presentId);
  Print("present wait", features.khrPresentWait.presentWait);
  Print("present ID 2", features.khrPresentId2.presentId2);
  Print("present wait 2", features.khrPresentWait2.presentWait2);
  Print("present timing", features.extPresentTiming.presentTiming);
}

/// @brief Presents with every present mode that one value of the option leads to
void checkPresentModes(test::Checker& checker, const HiddenWindow& window, const char* config) {
  RealDevice real(checker, {.config = config});

  {
    Renderer renderer(checker, real, window);
    renderer.run(kFrames);

    // Changes the present mode of the swap chain or creates a new one
    renderer.presenter().setSyncInterval(0U);
    renderer.run(kFrames);
    renderer.presenter().setSyncInterval(1U);
    renderer.run(kFrames);

    checker.check(renderer.presenter().queryPresentTiming().frameId != 0U, "timing feedback");
  }

  dakt::cout << "  present modes with " << config << ": done\n";
  finish(checker, real);
}

void checkRecreation(test::Checker& checker, const HiddenWindow& window) {
  constexpr int kNewWidth  = 500;
  constexpr int kNewHeight = 400;

  RealDevice    real(checker);
  printFeatures(*real.device());

  {
    Renderer renderer(checker, real, window);
    renderer.run(3);
    checker.check(renderer.image()->info().extent.width == static_cast<uint32t>(kWidth),
                  "the image has the size of the window");

    // Presenting to a window whose size has changed may or may not fail, but the image after that
    // has the new size
    window.resize(kNewWidth, kNewHeight);
    renderer.presenter().setSurfaceExtent({.width = kNewWidth, .height = kNewHeight});
    renderer.run(kFrames);

    const VkExtent3D Extent = renderer.image()->info().extent;
    checker.check(Extent.width
                    == static_cast<uint32t>(kNewWidth)
                    && Extent.height
                    == static_cast<uint32t>(kNewHeight),
                  "the image has the new size");

    // The window has no area, as while it is minimized
    window.resize(0, 0);
    renderer.presenter().setSurfaceExtent({.width = 0U, .height = 0U});
    checker.check(renderer.acquire() == VK_NOT_READY && renderer.image() == nullptr,
                  "there is no swap chain for a window without an area");

    window.resize(kWidth, kHeight);
    renderer.presenter().setSurfaceExtent({.width = kWidth, .height = kHeight});
    renderer.run(3);

    // An image that is acquired but not presented
    renderer.presenter().invalidateSurface();
    renderer.run(3);

    renderer.presenter().destroyResources();
    Renderer other(checker, real, window);
    other.run(3);
  }

  finish(checker, real);
}

void checkFrameRateLimit(test::Checker& checker, const HiddenWindow& window) {
  constexpr double                     kFrameRate = 50.0;
  constexpr dakt::chrono::milliseconds kInterval(20);

  RealDevice                           real(checker);

  {
    Renderer renderer(checker, real, window);
    renderer.presenter().setSyncInterval(0U);
    renderer.presenter().setFrameRateLimit(kFrameRate);
    renderer.run(1);

    const auto Start = HighResolutionClock::now();
    renderer.run(kFrames);
    const auto Elapsed = HighResolutionClock::now() - Start;

    // The first frame may have been done for a while when the time is taken
    checker.check(Elapsed >= (kFrames - 1) * kInterval, "the frame rate is limited");
    checker.check(renderer.presenter().queryPresentTiming().frameId == renderer.frameId(),
                  "feedback of the last frame");
  }

  finish(checker, real);
}

void checkColorSpaces(test::Checker& checker, const HiddenWindow& window) {
  RealDevice real(checker);

  {
    Renderer renderer(checker, real, window);
    checker.check(renderer.presenter().supportsColorSpace(VK_COLOR_SPACE_SRGB_NONLINEAR_KHR),
                  "sRGB is always supported");

    // What Direct3D 9 back buffers can have
    for (const VkFormat Format : {VK_FORMAT_R8G8B8A8_UNORM,
                                  VK_FORMAT_A2R10G10B10_UNORM_PACK32,
                                  VK_FORMAT_R5G6B5_UNORM_PACK16}) {
      renderer.presenter().setSurfaceFormat(
        {.format = Format, .colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR});
      renderer.run(2);
      dakt::cout
        << "  "
        << Format
        << " is presented as "
        << renderer.image()->info().format
        << '\n';
    }
  }

  finish(checker, real);
}

/// @brief Creates, uses and drops textures on another thread while images are presented
///
/// The driver would let that thread wait for each present. The window is hidden, so the driver
/// waits for the GPU in there. How long the thread took is only printed, since other programs keep
/// the machine busy as well.
void checkTexturesDuringPresents(test::Checker& checker, const HiddenWindow& window) {
  using Microseconds                   = dakt::chrono::duration<double, dakt::micro>;

  constexpr int              kPresents = 200;
  constexpr VkExtent3D       kExtent   = {.width = 512U, .height = 512U, .depth = 1U};

  constexpr SwvkImageViewKey kView     = {
   .viewType   = VK_IMAGE_VIEW_TYPE_2D,
   .usage      = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
   .format     = VK_FORMAT_B8G8R8A8_UNORM,
   .aspects    = VK_IMAGE_ASPECT_COLOR_BIT,
   .mipCount   = 1U,
   .layerCount = 1U,
  };

  RealDevice real(checker);

  {
    SwvkImageCreateInfo info;
    info.format      = kView.format;
    info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
    info.extent      = kExtent;
    info.numLayers   = 1U;
    info.mipLevels   = 1U;
    info.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.stages      = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    info.access      = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    info.layout      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    dakt::atomic<bool> stopped = {false};
    dakt::atomic<bool> usable  = {true};
    usize              count   = 0U;
    Microseconds       longest = {};

    Thread             worker([&]() -> void {
      while (!stopped.load()) {
        const auto    Start = HighResolutionClock::now();
        Rc<SwvkImage> image = real.device()->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        const Microseconds Created = HighResolutionClock::now() - Start;

        // Every other texture is dropped without having been used
        if (count % 2U == 0U && image->createView(kView)->handle() == VK_NULL_HANDLE) {
          usable = false;
        }

        const auto Drop             = HighResolutionClock::now();
        image                       = nullptr;
        const Microseconds Dropped  = HighResolutionClock::now() - Drop;

        longest                     = dakt::max({longest, Created, Dropped});
        count                      += 1U;
      }
    });

    Renderer           renderer(checker, real, window);
    renderer.presenter().setSyncInterval(0U);
    renderer.run(kPresents);

    stopped = true;
    worker.join();

    checker.check(count != 0U && usable, "textures can be used during presents");
    dakt::cout
      << "  "
      << count
      << " textures during "
      << kPresents
      << " presents, longest creation or release "
      << longest.count()
      << " us\n";
  }

  finish(checker, real);
}

void run(test::Checker& checker) {
  const HiddenWindow Window;

  checkRecreation(checker, Window);

  for (const char* szConfig :
       {"swvk.tearFree = Auto", "swvk.tearFree = True", "swvk.tearFree = False"}) {
    checkPresentModes(checker, Window, szConfig);
  }

  checkFrameRateLimit(checker, Window);
  checkColorSpaces(checker, Window);
  checkTexturesDuringPresents(checker, Window);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
