/// @file swapchain.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 swap chains: back buffers, presenting, window and display modes
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <limits>
#include <span>
#include <string>
#include <tuple>
#include <utility>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/cursor.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/monitor.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/swapchain.hxx>
#include <d3d9/texture.hxx>
#include <d3d9/util.hxx>
#include <d3d9/window.hxx>
#include <hud/hud.hxx>
#include <hud/hud_item.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/swapchain_blitter.hxx>
#include <sync/signal.hxx>
#include <util/env.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>
#include <wsi/monitor.hxx>
#include <wsi/window.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Direct3D 9 knows no other one
constexpr VkColorSpaceKHR kColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;

/// Number of values that a gamma ramp has for each color
constexpr uint32t kGammaPointCount    = 256U;

/// Alignment of the rows of a mapped texture, in bytes
constexpr uint32t kRowAlignment       = 4U;

/// @brief Logs a message the first time
void warnOnce(dakt::atomic<bool>& shown, const char* message) {
  if (!shown.exchange(true)) {
    Logger::warn(message);
  }
}

/// @returns The value of a gamma ramp without an effect
constexpr auto getIdentityGamma(uint32t index) noexcept -> uint16t {
  constexpr float kMaxValue = dakt::numeric_limits<uint16t>::max();
  return static_cast<uint16t>(
    kMaxValue * (static_cast<float>(index) / static_cast<float>(kGammaPointCount - 1U)));
}

auto isGammaRampValid(dakt::span<const WORD, kGammaPointCount> ramp) -> bool {
  constexpr int kMaxStep = dakt::numeric_limits<uint16t>::max() / 2;

  if (ramp.front() >= ramp.back()) {
    static dakt::atomic<bool> shown = {false};
    warnOnce(shown, "ValidateGammaRamp: ramp inverted or flat");
    return false;
  }

  for (usize i = 1U; i < ramp.size(); i++) {
    const int iStep = int{ramp[i]} - int{ramp[i - 1U]};

    if (iStep < 0) {
      static dakt::atomic<bool> shown = {false};
      warnOnce(shown, "ValidateGammaRamp: ramp not monotonically increasing");
      return false;
    }

    if (iStep >= kMaxStep) {
      static dakt::atomic<bool> shown = {false};
      warnOnce(shown, "ValidateGammaRamp: huuuge jump");
      return false;
    }
  }

  return true;
}

auto getWidth(const RECT& rect) noexcept -> LONG {
  return rect.right - rect.left;
}

auto getHeight(const RECT& rect) noexcept -> LONG {
  return rect.bottom - rect.top;
}

auto makeRect(uint32t width, uint32t height) noexcept -> RECT {
  return {
   .left   = 0,
   .top    = 0,
   .right  = static_cast<LONG>(width),
   .bottom = static_cast<LONG>(height),
  };
}

auto toVkRect(const RECT& rect) noexcept -> VkRect2D {
  return {
   .offset = {                                .x = rect.left,.y = rect.top                                               },
   .extent = {.width  = static_cast<uint32t>(getWidth(rect)),
              .height = static_cast<uint32t>(getHeight(rect))},
  };
}

/// @brief Converts a refresh rate to Hz
///
/// The system reports 0 or 1 if it does not know the rate. Frames must not be limited to that.
/// @returns The rate, or 0 if it is not known
auto getRefreshRate(const wsi::WsiMode& mode) noexcept -> double {
  const wsi::WsiRational& rate = mode.refreshRate;

  return rate.denominator != 0U && rate.numerator / rate.denominator > 1U
           ? static_cast<double>(rate.numerator) / static_cast<double>(rate.denominator)
           : 0.0;
}

/// @returns Description of an image that is only used to copy the front buffer
auto makeTemporaryImageInfo(VkFormat format, VkExtent3D extent) noexcept -> SwvkImageCreateInfo {
  SwvkImageCreateInfo info;
  info.type        = VK_IMAGE_TYPE_2D;
  info.format      = format;
  info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  info.extent      = extent;
  info.numLayers   = 1U;
  info.mipLevels   = 1U;
  info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT
                     | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                     | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                     | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  info.stages      = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                     | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                     | VK_PIPELINE_STAGE_TRANSFER_BIT;
  info.access      = VK_ACCESS_SHADER_READ_BIT
                     | VK_ACCESS_TRANSFER_WRITE_BIT
                     | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                     | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  info.tiling      = VK_IMAGE_TILING_OPTIMAL;
  info.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  return info;
}

/// @returns A view of the only subresource of an image
auto createView(SwvkImage&                image,
                VkImageViewType           type,
                VkImageUsageFlags         usage,
                const VkComponentMapping& swizzle = {}) -> Rc<SwvkImageView> {
  SwvkImageViewKey info;
  info.viewType      = type;
  info.usage         = usage;
  info.format        = image.info().format;
  info.aspects       = VK_IMAGE_ASPECT_COLOR_BIT;
  info.mipCount      = 1U;
  info.layerCount    = 1U;
  info.packedSwizzle = SwvkImageViewKey::packSwizzle(swizzle);
  return image.createView(info);
}

constexpr VkImageSubresourceLayers kColorLayers = {
 .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
 .mipLevel       = 0U,
 .baseArrayLayer = 0U,
 .layerCount     = 1U,
};

} // namespace

D3D9SwapChainEx::D3D9SwapChainEx(D3D9DeviceEx*           device,
                                 D3DPRESENT_PARAMETERS&  parameters,
                                 const D3DDISPLAYMODEEX* fullscreenMode,
                                 D3D9Adapter&            adapter)
    : D3D9DeviceChild(device)
    , m_device(device->getSwvkDevice())
    , m_adapter(&adapter)
    , m_present_params(normalizePresentParameters(parameters))
    , m_ramp()
    , m_window(m_present_params.hDeviceWindow) {
  updateWindowContext();
  updatePresentRegion(nullptr, nullptr);

  if (FAILED(createBackBuffers())) {
    throw SwvkError("D3D9: Failed to create swapchain backbuffers");
  }

  createBlitter();

  for (uint32t i = 0U; i < kGammaPointCount; i++) {
    const uint16t Identity      = getIdentityGamma(i);
    dakt::span(m_ramp.red)[i]   = Identity;
    dakt::span(m_ramp.green)[i] = Identity;
    dakt::span(m_ramp.blue)[i]  = Identity;
  }

  // Apply initial window mode and fullscreen state
  if (m_present_params.Windowed
      == FALSE
      && FAILED(enterFullscreenMode(m_present_params, fullscreenMode))) {
    throw SwvkError("D3D9: Failed to set initial fullscreen state");
  }
}

D3D9SwapChainEx::~D3D9SwapChainEx() {
  // Avoids hanging when in this state, see comment in SwvkDevice::~SwvkDevice.
  if (this_thread::isInModuleDetachment()) {
    return;
  }

  try {
    parent()->forgetSwapChain(*this);

    // The blitter and the HUD must not go away while the GPU uses them
    parent()->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
    m_device->waitForIdle();

    destroyBackBuffers();

    for (const auto& [window, context] : m_presenters) {
      context.presenter->destroyResources();
    }

    if (m_fullscreen_window != nullptr) {
      resetWindowProc(m_fullscreen_window);
      dakt::ignore = restoreDisplayMode();
    }
  } catch (...) {
    // The CS thread may still use the members
    dakt::terminate();
  }

  parent()->decrementLosableCounter();
}

auto STDMETHODCALLTYPE D3D9SwapChainEx::QueryInterface(REFIID riid, void** ppvObject) -> HRESULT {
  if (ppvObject == nullptr) {
    return E_POINTER;
  }

  *ppvObject = nullptr;

  if (riid
      == __uuidof(IUnknown)
      || riid
      == __uuidof(IDirect3DSwapChain9)
      || (riid == __uuidof(IDirect3DSwapChain9Ex) && parent()->isExtended())) {
    *ppvObject = ref<IDirect3DSwapChain9Ex>(this);
    return S_OK;
  }

  if (logQueryInterfaceError(__uuidof(IDirect3DSwapChain9), riid)) {
    Logger::warn("D3D9SwapChainEx::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

// Presenting

auto STDMETHODCALLTYPE D3D9SwapChainEx::Present(const RECT* pSourceRect,
                                                const RECT* pDestRect,
                                                HWND        hDestWindowOverride,
                                                const RGNDATA* /*pDirtyRegion*/,
                                                DWORD dwFlags) -> HRESULT {
  const auto Timer = parent()->timeCall(SwvkFrameCall::kPresentSwapChain);
  const auto Lock  = parent()->lockDevice();

  parent()->setMostRecentlyUsedSwapChain(*this);

  if (parent()->isDeviceLost()) [[unlikely]] {
    return D3DERR_DEVICELOST;
  }

  // If we have no back buffers, there is nothing to show. This handles the case where a Reset
  // failed due to OOM or whatever.
  if (m_back_buffers.empty()) {
    return D3D_OK;
  }

  const HWND Window =
    hDestWindowOverride != nullptr ? hDestWindowOverride : m_present_params.hDeviceWindow;

  if (m_window != Window) {
    m_window                     = Window;
    m_display_refresh_rate_dirty = true;
  }

  if (!updateWindowContext()) {
    return D3D_OK;
  }

  if (parent()->getOptions().deferSurfaceCreation && isDeviceReset(*m_wctx)) {
    m_wctx->presenter->invalidateSurface();
  }

  const uint32t SyncInterval = getSyncInterval(dwFlags);
  m_wctx->presenter->setSyncInterval(SyncInterval);

  updatePresentRegion(pSourceRect, pDestRect);
  updatePresentParameters();

  if (hasExtraFrontBuffer()) {
    // We never actually rotate in the front buffer. Just blit to it for GetFrontBufferData.
    //
    // When we have multiple buffers, the last buffer always acts as the front buffer. (See comment
    // in presentImage for an explanation why.) Games with a buffer count of 1 rely on the contents
    // of the previous frame still being there, so we can't just add another buffer to the rotation.
    // At the same time, they could call GetFrontBufferData after already rendering to the back
    // buffer. So we have to do a copy of the back buffer that will be copied to the Vulkan back
    // buffer and keep that around for the next frame.
    if (FAILED(parent()->StretchRect(m_back_buffers.front().ptr(),
                                     nullptr,
                                     m_back_buffers.back().ptr(),
                                     nullptr,
                                     D3DTEXF_NONE))) {
      Logger::error("Failed to blit to front buffer");
    }
  }

  if (m_partial_copy && !swapsWithFrontBuffer()) {
    return presentImageGdi();
  }

  try {
    updateWindowedRefreshRate();
    updateTargetFrameRate(SyncInterval);
    presentImage();
    return D3D_OK;
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return presentImageGdi();
  }
}

auto D3D9SwapChainEx::getSyncInterval(DWORD flags) const noexcept -> uint32t {
  const int32t Override = parent()->getOptions().presentInterval;

  if (Override >= 0) {
    return static_cast<uint32t>(Override);
  }

  if (m_present_params.PresentationInterval
      == D3DPRESENT_INTERVAL_IMMEDIATE
      || (flags & D3DPRESENT_FORCEIMMEDIATE)
      != 0U) {
    return 0U;
  }

  // This is not true directly in d3d9 due to timing differences that don't matter for us. For our
  // purposes D3DPRESENT_INTERVAL_DEFAULT (0) == D3DPRESENT_INTERVAL_ONE (1), which means VSYNC.
  return dakt::max(uint32t{m_present_params.PresentationInterval}, 1U);
}

void D3D9SwapChainEx::presentImage() {
  // If the image is there already, the frame and the copy to the image are one submission. If not,
  // submit the frame first, so that the GPU works on it while we wait.
  const bool bSubmitOnce = m_wctx->presenter->isImageReady();

  if (!bSubmitOnce) {
    parent()->flush(SwvkFrameFlush::kPresent);
  }

  // Presentation semaphores and WSI swap chain image
  PresenterSync  sync;
  Rc<SwvkImage>  image;

  const int64t   Start  = SwvkFrameLog::now();
  const VkResult Status = m_wctx->presenter->acquireNextImage(sync, image);
  m_device->frameLog().addWait(SwvkFrameWait::kImage, Start);

  if (Status >= 0 && Status != VK_NOT_READY) {
    // Bump frame ID
    m_wctx->frameId += 1U;

    if (bSubmitOnce) {
      const uint64t SubmissionId = parent()->beginSubmission(SwvkFrameFlush::kPresent);
      emitPresent(image, sync, SubmissionId);
      parent()->endSubmission(SubmissionId);
    } else {
      emitPresent(image, sync, 0U);
      parent()->flushCsChunk();
    }
  } else if (bSubmitOnce) {
    parent()->flush(SwvkFrameFlush::kPresent);
  }

  syncFrameLatency();

  // Rotate swap chain buffers so that the back buffer at index 0 becomes the front buffer. The
  // extra front buffer only exists for GetFrontBufferData, and the application cannot observe
  // buffer swapping in GetBackBuffer.
  const usize RotatingBufferCount = m_back_buffers.size() - (hasExtraFrontBuffer() ? 1U : 0U);

  // Back buffer 0 is the one that gets copied to the Vulkan swapchain back buffer.
  // => m_back_buffers[1] is the next one that gets presented and the current m_back_buffers[0] ends
  // up at the end of the vector.
  for (usize i = 1U; i < RotatingBufferCount; i++) {
    m_back_buffers[i]->swap(*m_back_buffers[i - 1U].ptr());
  }

  parent()->m_dirty.set(D3D9DeviceDirtyFlag::kFramebuffer);
}

void D3D9SwapChainEx::emitPresent(const Rc<SwvkImage>& image,
                                  const PresenterSync& sync,
                                  uint64t              submissionId) {
  // Present from CS thread so that we don't have to synchronize with it first
  parent()->emitCs<false>(
    [cDevice       = m_device,
     cPresenter    = m_wctx->presenter,
     cBlitter      = m_blitter,
     cHud          = m_hud,
     cSrcView      = m_back_buffers.front()->getCommonTexture()->getSampleView(false),
     cSrcRect      = toVkRect(m_src_rect),
     cDstView      = createView(*image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT),
     cDstRect      = toVkRect(m_dst_rect),
     cSync         = sync,
     cFrameId      = m_wctx->frameId,
     cSubmissionId = submissionId,
     cRecord = parent()->endFrameRecord(m_wctx->frameId)](SwvkContext* context) mutable -> void {
      cHud->update(*cPresenter);

      // Update back buffer color space as necessary
      const Rc<SwvkImage> SrcImage(cSrcView->image());

      if (SrcImage->info().colorSpace != kColorSpace) {
        SwvkImageUsageInfo usage;
        usage.colorSpace = kColorSpace;

        context->ensureImageCompatibility(SrcImage, usage);
      }

      // Blit back buffer onto Vulkan swap chain
      const Rc<SwvkCommandList> CommandList = context->beginExternalRendering();
      cBlitter->present(
        CommandList, cHud, VkClearColorValue(), cDstView, cDstRect, cSrcView, cSrcRect);

      // Submit command list and present
      context->endFrame();
      context->synchronizeWsi(cSync);
      context->flushCommandList(nullptr, cSubmissionId);
      context->prepareCommandList();

      SwvkFrameLog::setExecuted(cRecord);
      cDevice->presentImage(cPresenter, cFrameId, cRecord);
    });
}

auto D3D9SwapChainEx::presentImageGdi() -> HRESULT {
  /// Not declared by the SDK
  constexpr DWORD kUseStyle = 0x0001'0000U;

  parent()->emitCs([](SwvkContext* context) -> void { context->endFrame(); });
  parent()->flush();

  if (!dakt::exchange(m_warned_about_gdi_fallback, true)) {
    Logger::warn("Using GDI for swapchain presentation. This will impact performance.");
  }

  const Com<D3D9Surface, false> Source = getReadableBackBuffer();

  if (Source == nullptr) {
    return D3DERR_DEVICEREMOVED;
  }

  HDC SrcDc = nullptr;

  if (FAILED(Source->GetDC(&SrcDc))) {
    Logger::error("D3D9SwapChainEx::BlitGDI Surface GetDC failed");
    return D3DERR_DEVICEREMOVED;
  }

  HDC DstDc = ::GetDCEx(m_window, nullptr, DCX_CACHE | kUseStyle);

  if (DstDc == nullptr) {
    Logger::error("D3D9SwapChainEx::BlitGDI: GetDCEx failed");
    Source->ReleaseDC(SrcDc);
    return D3DERR_DEVICEREMOVED;
  }

  const bool bSuccess = ::StretchBlt(DstDc,
                                     m_dst_rect.left,
                                     m_dst_rect.top,
                                     getWidth(m_dst_rect),
                                     getHeight(m_dst_rect),
                                     SrcDc,
                                     m_src_rect.left,
                                     m_src_rect.top,
                                     getWidth(m_src_rect),
                                     getHeight(m_src_rect),
                                     SRCCOPY)
                        != FALSE;

  Source->ReleaseDC(SrcDc);
  ::ReleaseDC(m_window, DstDc);

  if (!bSuccess) {
    Logger::error("D3D9SwapChainEx::BlitGDI: StretchBlt failed");
    return D3DERR_DEVICEREMOVED;
  }

  return S_OK;
}

auto D3D9SwapChainEx::getReadableBackBuffer() -> Com<D3D9Surface, false> {
  const Com<D3D9Surface, false>& backBuffer = m_back_buffers.front();
  D3D9CommonTextureDesc          desc       = backBuffer->getCommonTexture()->desc();

  if (desc.isLockable) {
    return backBuffer;
  }

  // Vulkan cannot copy a multisampled image to a buffer
  desc.multiSample        = D3DMULTISAMPLE_NONE;
  desc.multisampleQuality = 0U;
  desc.isBackBuffer       = false;
  desc.isLockable         = true;

  try {
    Com<D3D9Surface, false> resolved(new D3D9Surface(parent(), desc, parent()->isExtended()));
    parent()->incrementLosableCounter();

    if (SUCCEEDED(parent()->StretchRect(
          backBuffer.ptr(), nullptr, resolved.ptr(), nullptr, D3DTEXF_NONE))) {
      return resolved;
    }
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
  }

  return nullptr;
}

void D3D9SwapChainEx::updatePresentRegion(const RECT* sourceRect, const RECT* destRect) {
  // Tests show that present regions are ignored in fullscreen
  const bool         bWindowed = m_present_params.Windowed != FALSE;
  const wsi::WsiSize Size      = wsi::getWindowSize(m_window);

  m_src_rect = sourceRect != nullptr && bWindowed
                 ? *sourceRect
                 : makeRect(m_present_params.BackBufferWidth, m_present_params.BackBufferHeight);

  m_dst_rect = destRect != nullptr && bWindowed ? *destRect : makeRect(Size.width, Size.height);

  m_partial_copy     = m_dst_rect.left
                       != 0
                       || m_dst_rect.top
                       != 0
                       || dakt::cmp_not_equal(getWidth(m_dst_rect), Size.width)
                       || dakt::cmp_not_equal(getHeight(m_dst_rect), Size.height);

  m_swapchain_extent = {.width = Size.width, .height = Size.height};
}

void D3D9SwapChainEx::updatePresentParameters() {
  if (m_wctx != nullptr) {
    m_wctx->presenter->setSurfaceExtent(m_swapchain_extent);
    m_wctx->presenter->setSurfaceFormat(getSurfaceFormat());
  }
}

void D3D9SwapChainEx::updateTargetFrameRate(uint32t syncInterval) {
  auto frameRate = static_cast<double>(parent()->getOptions().maxFrameRate);

  // The limiter is left alone
  if (frameRate == -1.0) {
    return;
  }

  // Follow the display if the driver may not do it: with more than one vertical blank for each
  // frame, or in full screen mode
  if (frameRate == 0.0 && (syncInterval > 1U || (syncInterval == 1U && m_monitor != nullptr))) {
    frameRate = -m_display_refresh_rate / static_cast<double>(syncInterval);
  }

  // Head 0 paces presentation for the whole adapter group
  if (isGroupSubordinate()) {
    frameRate = 0.0;
  }

  m_wctx->presenter->setFrameRateLimit(frameRate);
}

void D3D9SwapChainEx::updateWindowedRefreshRate() {
  // Ignore call if we are in fullscreen mode and know the active display mode already anyway
  if (!m_display_refresh_rate_dirty || m_monitor != nullptr) {
    return;
  }

  const wsi::WsiMode Mode =
    wsi::getCurrentDisplayMode(wsi::getWindowMonitor(m_window)).value_or(wsi::WsiMode());

  m_display_refresh_rate       = getRefreshRate(Mode);
  m_display_refresh_rate_dirty = false;
}

void D3D9SwapChainEx::syncFrameLatency() {
  // There is no window context before the first frame in a window that another swap chain had
  if (m_wctx != nullptr) {
    // Wait for the sync event so that we respect the maximum frame latency
    const int64t Start = SwvkFrameLog::now();
    m_wctx->frameLatencySignal->wait(m_wctx->frameId - getActualFrameLatency());
    m_device->frameLog().addWait(SwvkFrameWait::kLatency, Start);
  }
}

auto D3D9SwapChainEx::getActualFrameLatency() const noexcept -> uint32t {
  const auto Cap     = static_cast<uint32t>(parent()->getOptions().maxFrameLatency);
  uint32t    latency = parent()->getFrameLatency();

  if (Cap != 0U) {
    latency = dakt::min(latency, Cap);
  }

  return dakt::min(latency, uint32t{m_present_params.BackBufferCount} + 1U);
}

auto D3D9SwapChainEx::isDeviceReset(D3D9WindowContext& context) const noexcept -> bool {
  const uint32t Counter = parent()->getResetCounter();
  return dakt::exchange(context.deviceResetCounter, Counter) != Counter;
}

auto D3D9SwapChainEx::getSurfaceFormat() const -> VkSurfaceFormatKHR {
  const D3D9Format Format = enumerateFormat(m_present_params.BackBufferFormat);

  switch (Format) {
    default:
      Logger::warn(str::format("D3D9SwapChainEx: Unexpected format: ", Format));
      [[fallthrough]];

    case D3D9Format::kA8R8G8B8:
    case D3D9Format::kX8R8G8B8:
      return {.format = VK_FORMAT_B8G8R8A8_UNORM, .colorSpace = kColorSpace};

    // Only an additional swap chain can have one of these, its format is not checked
    case D3D9Format::kA8B8G8R8:
    case D3D9Format::kX8B8G8R8:
      return {.format = VK_FORMAT_R8G8B8A8_UNORM, .colorSpace = kColorSpace};

    case D3D9Format::kA2B10G10R10:
      return {.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32, .colorSpace = kColorSpace};

    case D3D9Format::kA2R10G10B10:
      return {.format = VK_FORMAT_A2R10G10B10_UNORM_PACK32, .colorSpace = kColorSpace};

    case D3D9Format::kX1R5G5B5:
    case D3D9Format::kA1R5G5B5:
      return {.format = VK_FORMAT_A1R5G5B5_UNORM_PACK16, .colorSpace = kColorSpace};

    case D3D9Format::kR5G6B5:
      return {.format = VK_FORMAT_R5G6B5_UNORM_PACK16, .colorSpace = kColorSpace};
  }
}

auto D3D9SwapChainEx::createPresenter(HWND window, Rc<sync::Signal> signal) const -> Rc<Presenter> {
  const PresenterDesc Desc = {
   .deferSurfaceCreation = parent()->getOptions().deferSurfaceCreation,
  };

  auto presenter = makeRc<Presenter>(
    m_device,
    dakt::move(signal),
    Desc,
    [cInstance = m_device->vki(), window](VkSurfaceKHR* surface) -> VkResult {
      return wsi::createSurface(window, cInstance->getLoaderProc(), cInstance->instance(), surface);
    });

  presenter->setSurfaceExtent(m_swapchain_extent);
  presenter->setSurfaceFormat(getSurfaceFormat());
  return presenter;
}

auto D3D9SwapChainEx::updateWindowContext() -> bool {
  if (m_window == nullptr) {
    return false;
  }

  auto entry = m_presenters.find(m_window);

  if (entry == m_presenters.end()) {
    D3D9WindowContext context;
    context.frameLatencySignal = makeRc<sync::Fence>(context.frameId);
    context.presenter          = createPresenter(m_window, context.frameLatencySignal);

    entry                      = m_presenters.emplace(m_window, dakt::move(context)).first;
  }

  m_wctx = &entry->second;
  return true;
}

void D3D9SwapChainEx::invalidate(HWND window) {
  const auto Entry = m_presenters.find(window != nullptr ? window : parent()->getWindow());

  if (Entry == m_presenters.end()) {
    return;
  }

  Entry->second.presenter->destroyResources();

  if (m_wctx == &Entry->second) {
    m_wctx = nullptr;
  }

  m_presenters.erase(Entry);
}

// Back buffers

auto D3D9SwapChainEx::swapsWithFrontBuffer() const noexcept -> bool {
  if (m_present_params.SwapEffect == D3DSWAPEFFECT_COPY) {
    return false;
  }

  // Tests show that SWAPEFFECT_DISCARD with 1 back buffer in windowed mode behaves identically to
  // SWAPEFFECT_COPY. For SWAPEFFECT_COPY we don't swap buffers but do another blit to the front
  // buffer instead.
  return m_present_params.SwapEffect
         != D3DSWAPEFFECT_DISCARD
         || m_present_params.BackBufferCount
         != 1U
         || m_present_params.Windowed
         == FALSE;
}

auto D3D9SwapChainEx::hasExtraFrontBuffer() const noexcept -> bool {
  return parent()->getOptions().extraFrontbuffer && !swapsWithFrontBuffer();
}

auto D3D9SwapChainEx::createBackBuffers() -> HRESULT {
  // Explicitly destroy current swap image before creating a new one to free up resources
  destroyBackBuffers();

  const uint32t FrontBufferCount = swapsWithFrontBuffer() || hasExtraFrontBuffer() ? 1U : 0U;
  const uint32t BufferCount      = m_present_params.BackBufferCount + FrontBufferCount;

  m_back_buffers.reserve(BufferCount);

  VkSampleCountFlagBits sampleCount = VK_SAMPLE_COUNT_1_BIT;

  // Upstream asks the driver for an image without a valid sample count
  const HRESULT Decoded             = decodeMultiSampleType(
    m_present_params.MultiSampleType, m_present_params.MultiSampleQuality, &sampleCount);

  if (FAILED(Decoded)) {
    return Decoded;
  }

  const D3D9CommonTextureDesc Desc = {
   .width              = dakt::max(m_present_params.BackBufferWidth, 1U),
   .height             = dakt::max(m_present_params.BackBufferHeight, 1U),
   .depth              = 1U,
   .arraySize          = 1U,
   .mipLevels          = 1U,
   .usage              = D3DUSAGE_RENDERTARGET,
   .format             = enumerateFormat(m_present_params.BackBufferFormat),
   .pool               = D3DPOOL_DEFAULT,
   .multiSample        = m_present_params.MultiSampleType,
   .multisampleQuality = m_present_params.MultiSampleQuality,
   .discard            = false,
   .isBackBuffer       = true,
   // The texture will get sampled for presentation
   .isAttachmentOnly   = false,
   // We cannot respect D3DPRESENTFLAG_LOCKABLE_BACKBUFFER here because we might need to lock for
   // the GDI fallback path. A multisampled image cannot be locked at all.
   .isLockable         = sampleCount == VK_SAMPLE_COUNT_1_BIT,
  };

  try {
    for (uint32t i = 0U; i < BufferCount; i++) {
      Com<D3D9Surface, false> surface(
        new D3D9Surface(parent(), Desc, parent()->isExtended(), this));
      m_back_buffers.push_back(dakt::move(surface));
      parent()->incrementLosableCounter();
    }
  } catch (const SwvkError& error) {
    destroyBackBuffers();
    Logger::error(error.msg());
    return D3DERR_OUTOFVIDEOMEMORY;
  }

  // Initialize the images so that we can use them. Clearing to black prevents garbled output for
  // the first frame.
  SwvkCsChunkRef chunk = parent()->allocCsChunk();

  for (const Com<D3D9Surface, false>& backBuffer : m_back_buffers) {
    auto command = [cImage =
                      backBuffer->getCommonTexture()->getImage()](SwvkContext* context) -> void {
      context->initImage(cImage, VK_IMAGE_LAYOUT_UNDEFINED);
    };

    // An empty chunk has room for every command
    while (!chunk->push(command)) {
      parent()->injectCsChunk(dakt::move(chunk));
      chunk = parent()->allocCsChunk();
    }
  }

  parent()->injectCsChunk(dakt::move(chunk));
  return D3D_OK;
}

void D3D9SwapChainEx::destroyBackBuffers() {
  for (const Com<D3D9Surface, false>& backBuffer : m_back_buffers) {
    backBuffer->clearContainer();
  }

  m_back_buffers.clear();
}

auto D3D9SwapChainEx::getBackBuffer(UINT index) const noexcept -> D3D9Surface* {
  return index < m_present_params.BackBufferCount && index < m_back_buffers.size()
           ? m_back_buffers[index].ptr()
           : nullptr;
}

auto STDMETHODCALLTYPE D3D9SwapChainEx::GetBackBuffer(UINT iBackBuffer,
                                                      D3DBACKBUFFER_TYPE /*type*/,
                                                      IDirect3DSurface9** ppBackBuffer) -> HRESULT {
  // Could be doing a device reset...
  const auto Lock = parent()->lockDevice();

  if (ppBackBuffer == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (iBackBuffer >= m_present_params.BackBufferCount) [[unlikely]] {
    Logger::error(str::format("D3D9: GetBackBuffer: Invalid back buffer index: ", iBackBuffer));
    return D3DERR_INVALIDCALL;
  }

  // Null if the back buffers were destroyed and not recreated. This can happen when a call to Reset
  // fails.
  *ppBackBuffer = ref(getBackBuffer(iBackBuffer));
  return D3D_OK;
}

// Front buffer

auto STDMETHODCALLTYPE D3D9SwapChainEx::GetFrontBufferData(IDirect3DSurface9* pDestSurface)
  -> HRESULT {
  const auto Timer        = parent()->timeCall(SwvkFrameCall::kGetSwapChainFrontBufferData);
  const auto Lock         = parent()->lockDevice();

  // This function can do absolutely everything! Copies the front buffer between formats with an
  // implicit resolve. Oh, and the destination is in system memory...
  // This is a slow function anyway, it waits for the copy to finish, so there's no reason to not
  // just make and throw away temporary images.
  //
  // For SWAPEFFECT_COPY and windowed SWAPEFFECT_DISCARD with 1 back buffer, we just copy the back
  // buffer data instead, to avoid having to do another blit. This mostly impacts windowed mode and
  // our implementation was not accurate in that case anyway as Windows D3D9 takes a screenshot of
  // the entire screen.

  const D3D9Surface* pDst = getSurface(pDestSurface);

  if (pDst == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3D9CommonTexture& dstTexture = *pDst->getCommonTexture();

  if (dstTexture.getPool() != D3DPOOL_SYSTEMMEM && dstTexture.getPool() != D3DPOOL_SCRATCH)
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (parent()->isDeviceLost()) [[unlikely]] {
    return D3DERR_DEVICELOST;
  }

  // The last Reset has failed
  if (m_back_buffers.empty()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const D3D9CommonTexture& srcTexture     = *m_back_buffers.back()->getCommonTexture();
  const uint32t            DstSubresource = pDst->getSubresource();
  const VkExtent3D         DstExtent      = dstTexture.getExtentMip(DstSubresource);

  const bool bConvert = !areFormatsSimilar(srcTexture.desc().format, dstTexture.desc().format)
                        || srcTexture.getExtent()
                        != DstExtent;

  if (bConvert) {
    const SwvkFormatInfo* pFormat = lookupFormatInfo(dstTexture.getFormatMapping().format());

    // The contents are drawn to an image of this format
    if (pFormat
        == nullptr
        || pFormat->aspectMask
        != VK_IMAGE_ASPECT_COLOR_BIT
        || pFormat->flags.test(SwvkFormatFlag::kBlockCompressed)) [[unlikely]] {
      return D3DERR_INVALIDCALL;
    }
  }

  try {
    // The copy does not write anything else if there are other levels
    dstTexture.ensureBufferExists(dstTexture.desc().mipLevels > 1U);

    Rc<SwvkImage> image = resolveFrontBuffer(srcTexture);

    if (bConvert) {
      image = convertFrontBuffer(image, *pDst);
    }

    parent()->emitCs([cSlice  = dstTexture.getBufferSlice(DstSubresource),
                      cImage  = dakt::move(image),
                      cExtent = DstExtent](SwvkContext* context) -> void {
      context->copyImageToBuffer(cSlice.buffer(),
                                 cSlice.offset(),
                                 kRowAlignment,
                                 0U,
                                 VK_FORMAT_UNDEFINED,
                                 cImage,
                                 kColorLayers,
                                 VkOffset3D(),
                                 cExtent);
    });
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return D3DERR_OUTOFVIDEOMEMORY;
  }

  dstTexture.setNeedsReadback(DstSubresource, true);
  dstTexture.trackMappingBufferSequenceNumber(DstSubresource, parent()->getCurrentSequenceNumber());

  if (dstTexture.getImportedPointer() != nullptr) [[unlikely]] {
    // See D3D9DeviceEx::GetRenderTargetData
    Logger::warn("Stalling in GetFrontBufferData because we have to sync an imported pointer.");
    dakt::ignore =
      parent()->waitForResource(*dstTexture.getBuffer(),
                                dstTexture.getMappingBufferSequenceNumber(DstSubresource),
                                D3DLOCK_READONLY);
    dstTexture.copyBufferToImportedPointer();
    dstTexture.setNeedsReadback(DstSubresource, false);
  }

  return D3D_OK;
}

auto D3D9SwapChainEx::resolveFrontBuffer(const D3D9CommonTexture& texture) -> Rc<SwvkImage> {
  const Rc<SwvkImage>& image = texture.getImage();

  if (image->info().sampleCount == VK_SAMPLE_COUNT_1_BIT) {
    return image;
  }

  SwvkImageCreateInfo info = makeTemporaryImageInfo(image->info().format, image->info().extent);

  if (texture.isSrgbCompatible()) {
    info.flags       |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    info.viewFormats  = texture.getFormatMapping().formats;
  }

  Rc<SwvkImage> resolved = m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  parent()->emitCs([cDstImage = resolved, cSrcImage = image, cFormat = texture.getResolveFormat()](
                     SwvkContext* context) -> void {
    const VkImageResolve Region = {
     .srcSubresource = kColorLayers,
     .srcOffset      = {},
     .dstSubresource = kColorLayers,
     .dstOffset      = {},
     .extent         = cSrcImage->info().extent,
    };

    context->resolveImage(
      cDstImage, cSrcImage, Region, cFormat, VK_RESOLVE_MODE_AVERAGE_BIT, VK_RESOLVE_MODE_NONE);
  });

  return resolved;
}

auto D3D9SwapChainEx::convertFrontBuffer(const Rc<SwvkImage>& image, const D3D9Surface& target)
  -> Rc<SwvkImage> {
  const VkExtent2D DstExtent = target.getSurfaceExtent();
  const VkExtent3D SrcExtent = image->info().extent;
  const auto&      mapping   = target.getCommonTexture()->getFormatMapping();

  Rc<SwvkImage>    converted = m_device->createImage(
    makeTemporaryImageInfo(mapping.format(),
                           {.width = DstExtent.width, .height = DstExtent.height, .depth = 1U}),
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  // In windowed mode, GetFrontBufferData takes a screenshot of the entire screen. So place the copy
  // of the front buffer at the position of the window.
  POINT position = {.x = 0, .y = 0};

  if (m_present_params.Windowed != FALSE && ::ClientToScreen(m_window, &position) == FALSE) {
    position = {.x = 0, .y = 0};
  }

  // The part of the window that is inside of the target
  const VkOffset3D DstStart = {
   .x = dakt::max(position.x, LONG{0}),
   .y = dakt::max(position.y, LONG{0}),
   .z = 0,
  };
  const VkOffset3D DstEnd = {
   .x =
     dakt::min(position.x + static_cast<LONG>(SrcExtent.width), static_cast<LONG>(DstExtent.width)),
   .y = dakt::min(position.y + static_cast<LONG>(SrcExtent.height),
                  static_cast<LONG>(DstExtent.height)),
   .z = 1,
  };

  // Everything else is black
  parent()->emitCs([cImage = converted](SwvkContext* context) -> void {
    context->initImage(cImage, VK_IMAGE_LAYOUT_UNDEFINED);
  });

  if (DstStart.x >= DstEnd.x || DstStart.y >= DstEnd.y) {
    return converted;
  }

  using Offsets            = dakt::array<VkOffset3D, 2U>;
  const Offsets DstOffsets = {DstStart, DstEnd};
  const Offsets SrcOffsets = {
   VkOffset3D{.x = DstStart.x - position.x, .y = DstStart.y - position.y, .z = 0},
   VkOffset3D{  .x = DstEnd.x - position.x,   .y = DstEnd.y - position.y, .z = 1},
  };

  parent()->emitCs(
    [cDstView = createView(
       *converted, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_USAGE_TRANSFER_DST_BIT, mapping.swizzle),
     cSrcView = createView(*image,
                           VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                           m_back_buffers.back()->getCommonTexture()->getFormatMapping().swizzle),
     cDstOffsets = DstOffsets,
     cSrcOffsets = SrcOffsets](SwvkContext* context) -> void {
      context->blitImageView(cDstView, cDstOffsets, cSrcView, cSrcOffsets, VK_FILTER_NEAREST);
    });

  return converted;
}

// Queries

auto D3D9SwapChainEx::computeRasterStatus(const D3DDISPLAYMODEEX&         mode,
                                          HighResolutionClock::time_point time) noexcept
  -> D3DRASTER_STATUS {
  using dakt::chrono::nanoseconds;

  // Assume there's 20 lines in a vBlank
  constexpr int64t kVBlankLineCount  = 20;
  // If the system does not know the refresh rate, it is 0 or 1
  constexpr UINT kDefaultRefreshRate = 60U;

  const UINT     uiRefreshRate = mode.RefreshRate > 1U ? mode.RefreshRate : kDefaultRefreshRate;
  const int64t   FrameTime = nanoseconds(dakt::chrono::seconds(1)).count() / int64t{uiRefreshRate};
  const int64t   LineCount = int64t{mode.Height} + kVBlankLineCount;

  // The refresh rate is far too low for this to overflow or to be a division by 0
  const int64t Line        = (time.time_since_epoch().count() % FrameTime) * LineCount / FrameTime;
  const bool   bInVBlank   = Line >= int64t{mode.Height};

  return {
   .InVBlank = bInVBlank ? TRUE : FALSE,
   .ScanLine = bInVBlank ? 0U : static_cast<UINT>(Line),
  };
}

auto STDMETHODCALLTYPE D3D9SwapChainEx::GetRasterStatus(D3DRASTER_STATUS* pRasterStatus)
  -> HRESULT {
  if (pRasterStatus == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3DDISPLAYMODEEX mode = {};
  mode.Size             = sizeof(mode);

  if (FAILED(GetDisplayModeEx(&mode, nullptr))) {
    return D3DERR_INVALIDCALL;
  }

  *pRasterStatus = computeRasterStatus(mode, HighResolutionClock::now());
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9SwapChainEx::GetDisplayMode(D3DDISPLAYMODE* pMode) -> HRESULT {
  if (pMode == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pMode                = {};

  D3DDISPLAYMODEEX mode = {};
  mode.Size             = sizeof(mode);

  const HRESULT Result  = GetDisplayModeEx(&mode, nullptr);

  if (FAILED(Result)) {
    return Result;
  }

  *pMode = {
   .Width       = mode.Width,
   .Height      = mode.Height,
   .RefreshRate = mode.RefreshRate,
   .Format      = mode.Format,
  };

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9SwapChainEx::GetDisplayModeEx(D3DDISPLAYMODEEX*   pMode,
                                                         D3DDISPLAYROTATION* pRotation) -> HRESULT {
  if (pMode == nullptr && pRotation == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (pRotation != nullptr) {
    *pRotation = D3DDISPLAYROTATION_IDENTITY;
  }

  if (pMode != nullptr) {
    if (pMode->Size != sizeof(D3DDISPLAYMODEEX)) [[unlikely]] {
      return D3DERR_INVALIDCALL;
    }

    const auto Mode = queryDisplayMode(m_adapter->getMonitor());

    if (!Mode) {
      Logger::error("D3D9SwapChainEx::GetDisplayModeEx: Failed to enum display settings");
      return D3DERR_INVALIDCALL;
    }

    *pMode = convertDisplayMode(*Mode);
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE
D3D9SwapChainEx::GetPresentParameters(D3DPRESENT_PARAMETERS* pPresentationParameters) -> HRESULT {
  if (pPresentationParameters == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pPresentationParameters = m_present_params;
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9SwapChainEx::GetLastPresentCount(UINT* pLastPresentCount) -> HRESULT {
  static dakt::atomic<bool> shown = {false};
  warnOnce(shown, "D3D9SwapChainEx::GetLastPresentCount: Stub");

  if (pLastPresentCount != nullptr) [[likely]] {
    *pLastPresentCount = 0U;
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9SwapChainEx::GetPresentStats(D3DPRESENTSTATS* pPresentationStatistics)
  -> HRESULT {
  static dakt::atomic<bool> shown = {false};
  warnOnce(shown, "D3D9SwapChainEx::GetPresentStats: Stub");

  if (pPresentationStatistics != nullptr) [[likely]] {
    *pPresentationStatistics = {};
  }

  return D3D_OK;
}

// Gamma ramp and cursor

void D3D9SwapChainEx::setGammaRamp(const D3DGAMMARAMP* ramp) {
  const auto Lock = parent()->lockDevice();

  if (ramp == nullptr) [[unlikely]] {
    return;
  }

  // Only rejected if every color is invalid
  const bool bRedValid   = isGammaRampValid(ramp->red);
  const bool bBlueValid  = isGammaRampValid(ramp->blue);
  const bool bGreenValid = isGammaRampValid(ramp->green);

  if (!bRedValid && !bBlueValid && !bGreenValid) [[unlikely]] {
    return;
  }

  m_ramp = *ramp;

  const dakt::span<const WORD, kGammaPointCount> Red(m_ramp.red);
  const dakt::span<const WORD, kGammaPointCount> Green(m_ramp.green);
  const dakt::span<const WORD, kGammaPointCount> Blue(m_ramp.blue);

  dakt::array<SwvkGammaCp, kGammaPointCount>     points;
  bool                                           isIdentity = true;

  for (uint32t i = 0U; i < kGammaPointCount; i++) {
    const uint16t Identity = getIdentityGamma(i);
    points[i]              = {.r = Red[i], .g = Green[i], .b = Blue[i], .a = 0U};
    isIdentity = isIdentity && Red[i] == Identity && Green[i] == Identity && Blue[i] == Identity;
  }

  if (!isIdentity && m_present_params.Windowed == FALSE) {
    m_blitter->setGammaRamp(points);
  } else {
    m_blitter->setGammaRamp({});
  }
}

void D3D9SwapChainEx::getGammaRamp(D3DGAMMARAMP* ramp) {
  const auto Lock = parent()->lockDevice();

  if (ramp != nullptr) [[likely]] {
    *ramp = m_ramp;
  }
}

void D3D9SwapChainEx::setCursorTexture(VkExtent2D extent, dakt::span<const dakt::byte> bitmap) {
  m_blitter->setCursorTexture(extent, VK_FORMAT_B8G8R8A8_SRGB, bitmap);
}

void D3D9SwapChainEx::setCursorPosition(const D3D9SoftwareCursor& cursor) {
  VkRect2D rect = {
   .offset = {.x = cursor.x - static_cast<int32t>(cursor.xHotSpot),
              .y = cursor.y - static_cast<int32t>(cursor.yHotSpot)},
   .extent = {},
  };

  if (cursor.drawCursor) {
    rect.extent = {.width = cursor.width, .height = cursor.height};
  }

  parent()->emitCs([cBlitter = m_blitter, cRect = rect](SwvkContext* /*context*/) -> void {
    cBlitter->setCursorPos(cRect);
  });
}

// Parameters and reset

auto D3D9SwapChainEx::getBackBufferExtent(const D3DPRESENT_PARAMETERS& parameters,
                                          const D3D9Adapter&           adapter) -> VkExtent2D {
  const wsi::WsiSize Size = parameters.Windowed != FALSE
                              ? wsi::getWindowSize(parameters.hDeviceWindow)
                              : wsi::getMonitorClientSize(adapter.getMonitor());

  return {
   .width  = parameters.BackBufferWidth != 0U ? parameters.BackBufferWidth : Size.width,
   .height = parameters.BackBufferHeight != 0U ? parameters.BackBufferHeight : Size.height,
  };
}

auto D3D9SwapChainEx::normalizePresentParameters(D3DPRESENT_PARAMETERS& parameters) const
  -> const D3DPRESENT_PARAMETERS& {
  if (parameters.hDeviceWindow == nullptr) {
    parameters.hDeviceWindow = parent()->getWindow();
  }

  parameters.BackBufferCount = dakt::max(parameters.BackBufferCount, 1U);

  const VkExtent2D Extent    = getBackBufferExtent(parameters, *m_adapter);
  parameters.BackBufferWidth  = Extent.width;
  parameters.BackBufferHeight = Extent.height;

  if (parameters.BackBufferFormat == D3DFMT_UNKNOWN) {
    parameters.BackBufferFormat = D3DFMT_X8R8G8B8;
  }

  if (env::getEnvVar("SWVK_FORCE_WINDOWED") == "1") {
    parameters.Windowed = TRUE;
  }

  return parameters;
}

auto D3D9SwapChainEx::reset(D3DPRESENT_PARAMETERS&  parameters,
                            const D3DDISPLAYMODEEX* fullscreenMode) -> HRESULT {
  const auto Lock = parent()->lockDevice();

  normalizePresentParameters(parameters);

  const bool bFullscreen    = parameters.Windowed == FALSE;
  const bool bWasFullscreen = m_fullscreen_window != nullptr;

  // Another window has to be brought to full screen mode as well
  const bool bStays =
    bWasFullscreen && bFullscreen && m_fullscreen_window == parameters.hDeviceWindow;

  if (bWasFullscreen && !bStays) {
    leaveFullscreenMode();
  }

  m_window                     = parameters.hDeviceWindow;
  // The display can be another one, or awake again
  m_display_refresh_rate_dirty = true;

  if (bFullscreen) {
    // Device loss on focus loss only tracks head 0's window
    if (!isGroupSubordinate()) {
      parent()->notifyFullscreen(m_window, true);
    }

    if (!bStays) {
      const HRESULT Result = enterFullscreenMode(parameters, fullscreenMode);

      if (FAILED(Result)) {
        return Result;
      }
    } else {
      const D3D9WindowMessageFilter Filter(m_window);
      const HRESULT                 Result = changeDisplayMode(parameters, fullscreenMode);

      if (FAILED(Result)) {
        return Result;
      }

      // Handles of monitors change when displays are switched
      m_monitor = m_adapter->getMonitor();
      wsi::updateFullscreenWindow(m_monitor, m_window, true);
    }
  }

  m_present_params = parameters;

  // The ramp only has an effect in full screen mode
  if (bWasFullscreen != bFullscreen) {
    const D3DGAMMARAMP Ramp = m_ramp;
    setGammaRamp(&Ramp);
  }

  updatePresentParameters();

  return createBackBuffers();
}

void D3D9SwapChainEx::createBlitter() {
  m_hud = makeRc<hud::Hud>(m_device);
  m_hud->addItem<hud::HudClientApiItem>(
    "api", 1, dakt::string(parent()->isExtended() ? "D3D9Ex" : "D3D9"));

  m_blitter = makeRc<SwvkSwapchainBlitter>(m_device);
}

// Full screen

auto D3D9SwapChainEx::isGroupSubordinate() const noexcept -> bool {
  return m_adapter != &parent()->getAdapter();
}

auto D3D9SwapChainEx::enterFullscreenMode(const D3DPRESENT_PARAMETERS& parameters,
                                          const D3DDISPLAYMODEEX*      fullscreenMode) -> HRESULT {
  if (FAILED(changeDisplayMode(parameters, fullscreenMode))) {
    Logger::error("D3D9: EnterFullscreenMode: Failed to change display mode");
    return D3DERR_INVALIDCALL;
  }

  m_monitor           = m_adapter->getMonitor();
  m_fullscreen_window = m_window;

  // Testing shows we shouldn't hook WM_NCCALCSIZE but we shouldn't change windows style either.
  //
  // Some games restore window styles after we have changed it, so hooking is also required. Doing
  // it will allow us to create fullscreen windows regardless of their style and it also appears to
  // work on Windows.
  hookWindowProc(m_window, *this);

  const D3D9WindowMessageFilter Filter(m_window);

  wsi::saveWindowState(m_window, m_window_state, true);
  wsi::enterFullscreenMode(m_monitor, m_window, m_window_state);

  if (!isGroupSubordinate()) {
    parent()->notifyFullscreen(m_window, true);
  }

  return D3D_OK;
}

void D3D9SwapChainEx::leaveFullscreenMode() {
  const HWND Window = dakt::exchange(m_fullscreen_window, nullptr);

  if (!restoreDisplayMode()) {
    Logger::warn("D3D9: LeaveFullscreenMode: Failed to restore display mode");
  }

  m_monitor = nullptr;

  resetWindowProc(Window);

  // The application may have destroyed it
  if (wsi::isWindow(Window)) {
    wsi::leaveFullscreenMode(Window, m_window_state);
    wsi::restoreWindowState(Window, m_window_state, false);
  }

  if (!isGroupSubordinate()) {
    parent()->notifyFullscreen(Window, false);
  }
}

auto D3D9SwapChainEx::changeDisplayMode(const D3DPRESENT_PARAMETERS& parameters,
                                        const D3DDISPLAYMODEEX*      fullscreenMode) -> HRESULT {
  const D3DDISPLAYMODEEX Mode       = fullscreenMode != nullptr
                                        ? *fullscreenMode
                                        : D3DDISPLAYMODEEX{
                                           .Size             = sizeof(D3DDISPLAYMODEEX),
                                           .Width            = parameters.BackBufferWidth,
                                           .Height           = parameters.BackBufferHeight,
                                           .RefreshRate      = parameters.FullScreen_RefreshRateInHz,
                                           .Format           = parameters.BackBufferFormat,
                                           .ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE,
                                          };

  const wsi::WsiMode     WantedMode = convertDisplayMode(Mode);
  const HMONITOR         Monitor    = m_adapter->getMonitor();

  // Only head 0 changes and restores display modes, subordinate heads are scaled to the desktop
  // mode.
  if (!isGroupSubordinate() && !wsi::setWindowMode(Monitor, WantedMode)) {
    return D3DERR_NOTAVAILABLE;
  }

  const wsi::WsiMode CurrentMode = wsi::getCurrentDisplayMode(Monitor).value_or(wsi::WsiMode());

  if (isGroupSubordinate()
      && CurrentMode.width
      != 0U
      && (CurrentMode.width != WantedMode.width || CurrentMode.height != WantedMode.height)) {
    Logger::warn(str::format("D3D9SwapChainEx::ChangeDisplayMode: Keeping desktop mode ",
                             CurrentMode.width,
                             "x",
                             CurrentMode.height,
                             " for adapter group head"));
  }

  m_display_refresh_rate       = getRefreshRate(CurrentMode);
  m_display_refresh_rate_dirty = false;
  return D3D_OK;
}

auto D3D9SwapChainEx::restoreDisplayMode() -> bool {
  // Head 0 restores every display
  if (isGroupSubordinate()) {
    return true;
  }

  m_display_refresh_rate_dirty = true;
  return wsi::restoreDisplayMode().has_value();
}

// For the window procedure

auto D3D9SwapChainEx::allowsWindowChanges() const -> bool {
  return !parent()->hasBehaviorFlag(D3DCREATE_NOWINDOWCHANGES);
}

auto D3D9SwapChainEx::hasOtherHeads() const -> bool {
  return parent()->GetNumberOfSwapChains() > 1U;
}

auto D3D9SwapChainEx::getActiveRect() const -> RECT {
  RECT rect = wsi::getDesktopCoordinates(m_adapter->getMonitor()).value_or(RECT{});

  // Subordinate heads keep the desktop mode, so cover their monitor
  if (!isGroupSubordinate()) {
    rect.right  = rect.left + static_cast<LONG>(m_present_params.BackBufferWidth);
    rect.bottom = rect.top + static_cast<LONG>(m_present_params.BackBufferHeight);
  }

  return rect;
}

void D3D9SwapChainEx::notifyWindowActivated(HWND window, bool activated) {
  parent()->notifyWindowActivated(window, activated);
}

DAKTLIB_END_NAMESPACE_SWVK
