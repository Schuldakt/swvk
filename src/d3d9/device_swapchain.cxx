/// @file device_swapchain.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The methods of the device that reset it, present, and hand calls to its swap chains
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/object.hxx>
#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/cursor.hxx>
#include <d3d9/device.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <d3d9/monitor.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/state.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/swapchain.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <util/error.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The bytes of a locked image
auto getLockedBytes(const D3DLOCKED_BOX& box, usize height) noexcept
  -> dakt::span<const dakt::byte> {
  return {static_cast<const dakt::byte*>(box.pBits), static_cast<usize>(box.RowPitch) * height};
}

/// @brief Copies the rows of an image that both have, as much of each as both have
void copyRows(dakt::span<dakt::byte>       dst,
              usize                        dstPitch,
              dakt::span<const dakt::byte> src,
              usize                        srcPitch) {
  const usize Length = dakt::min(dstPitch, srcPitch);

  while (dst.size() >= dstPitch && src.size() >= srcPitch) {
    dakt::ranges::copy(src.first(Length), dst.begin());
    dst = dst.subspan(dstPitch);
    src = src.subspan(srcPitch);
  }
}

auto isPowerOfTwo(UINT value) noexcept -> bool {
  return (value & (value - 1U)) == 0U;
}

/// @returns Whether the back buffers of a swap chain can be created like this
auto isBackBufferValid(const D3DPRESENT_PARAMETERS& parameters, D3DDEVTYPE deviceType) -> bool {
  // Black Desert creates a D3DDEVTYPE_NULLREF device and expects this validation to not prevent a
  // swapchain reset.
  if (deviceType
      != D3DDEVTYPE_NULLREF
      && parameters.Windowed
      == FALSE
      && (parameters.BackBufferWidth == 0U || parameters.BackBufferHeight == 0U)) [[unlikely]] {
    return false;
  }

  const D3D9Format Format = enumerateFormat(parameters.BackBufferFormat);

  if (!isSupportedBackBufferFormat(Format)) {
    Logger::error(
      str::format("D3D9DeviceEx::ResetSwapChain: Unsupported backbuffer format: ", Format));
    return false;
  }

  return true;
}

void logParameters(const D3DPRESENT_PARAMETERS& parameters) {
  const auto Format = [](bool value) -> const char* { return value ? "true" : "false"; };

  Logger::info(str::format("D3D9DeviceEx::ResetSwapChain:\n",
                           "  Requested Presentation Parameters\n",
                           "    - Width:              ",
                           parameters.BackBufferWidth,
                           "\n    - Height:             ",
                           parameters.BackBufferHeight,
                           "\n    - Format:             ",
                           enumerateFormat(parameters.BackBufferFormat),
                           "\n    - Auto Depth Stencil: ",
                           Format(parameters.EnableAutoDepthStencil != FALSE),
                           "\n                ^ Format: ",
                           enumerateFormat(parameters.AutoDepthStencilFormat),
                           "\n    - Windowed:           ",
                           Format(parameters.Windowed != FALSE),
                           "\n    - Swap effect:        ",
                           static_cast<uint32t>(parameters.SwapEffect),
                           "\n"));
}

} // namespace

// Reset

auto D3D9DeviceEx::initialReset(D3DPRESENT_PARAMETERS* parameters, D3DDISPLAYMODEEX* fullscreenMode)
  -> HRESULT {
  resetState(parameters->EnableAutoDepthStencil != FALSE);

  const HRESULT Result = resetSwapChain(parameters, fullscreenMode);

  if (FAILED(Result)) {
    return Result;
  }

  executeFlush(false);
  synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

  if (m_dlaa != nullptr) [[unlikely]] {
    updateDlaaBackBuffer();
    applyDlaaActivity(m_dlaa->isActive());
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::Reset(D3DPRESENT_PARAMETERS* pPresentationParameters)
  -> HRESULT {
  const SwvkFrameEventTimer Timer(m_device->diagnostics(), SwvkFrameEvent::kReset, "");
  const auto                Lock = lockDevice();

  if (pPresentationParameters == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  m_device_lost_state = D3D9DeviceLostState::kOk;

  if (m_dlaa != nullptr) [[unlikely]] {
    observeDlaaReset();
  }

  if (isExtended()) {
    releaseTargetsForReset();
  } else {
    // The internal references are always cleared, regardless of whether the Reset call succeeds
    releaseForReset(pPresentationParameters->EnableAutoDepthStencil != FALSE);
  }

  const HRESULT Result = tryReset(pPresentationParameters);

  if (FAILED(Result)) [[unlikely]] {
    if (!isExtended()) {
      m_device_lost_state = D3D9DeviceLostState::kNotReset;
    }

    // Commands still refer to what was created before the error. Upstream keeps that memory until
    // something else is submitted, so that the next attempt has even less.
    executeFlush(true);
    m_device->waitForIdle();
    return Result;
  }

  executeFlush(true);
  synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

  if (m_dlaa != nullptr) [[unlikely]] {
    updateDlaaBackBuffer();
    applyDlaaActivity(m_dlaa->isActive());
  }

  if (m_options.deferSurfaceCreation) {
    m_reset_counter++;
  }

  return D3D_OK;
}

void D3D9DeviceEx::releaseForReset(bool autoDepthStencil) {
  resetState(autoDepthStencil);

  m_implicit_swapchain->destroyBackBuffers();

  for (const Com<D3D9SwapChainEx, false>& head : m_group_heads) {
    head->destroyBackBuffers();
  }

  m_auto_depth_stencil = nullptr;

  // Unbind all buffers that were still bound to the backend to avoid leaks
  emitCs([](SwvkContext* context) -> void {
    context->bindIndexBuffer(SwvkBufferSlice(), VK_INDEX_TYPE_UINT32);

    for (uint32t i = 0U; i < caps::kMaxStreams; i++) {
      context->bindVertexBuffer(i, SwvkBufferSlice(), 0U);
    }
  });

  // Tests show that regular D3D9 ends the scene in Reset while D3D9Ex doesn't. Observed in Empires:
  // Dawn of the Modern World (D3D8) and the OSU compatibility mode (D3D9Ex).
  m_in_scene = false;
}

void D3D9DeviceEx::releaseTargetsForReset() {
  // Extended devices will not reset the MinZ/MaxZ viewport values
  const float fMinZ = m_state.viewport.MinZ;
  const float fMaxZ = m_state.viewport.MaxZ;

  // Extended devices only reset the bound render targets
  for (uint32t i = 0U; i < caps::kMaxSimultaneousRenderTargets; i++) {
    setRenderTargetInternal(i, nullptr);
  }

  m_state.viewport.MinZ = fMinZ;
  m_state.viewport.MaxZ = fMaxZ;

  SetDepthStencilSurface(nullptr);
}

auto D3D9DeviceEx::tryReset(D3DPRESENT_PARAMETERS* parameters) -> HRESULT {
  // Black Desert creates a D3DDEVTYPE_NULLREF device and expects reset to work despite passing
  // invalid parameters.
  if (m_device_type != D3DDEVTYPE_NULLREF) [[likely]] {
    HRESULT result = D3D9InterfaceEx::validatePresentationParameters(parameters, isExtended());

    if (SUCCEEDED(result) && getHeadCount() > 1U) {
      result = D3D9InterfaceEx::validateAdapterGroupParameters(
        m_window, {parameters, getHeadCount()}, isExtended());
    }

    if (FAILED(result)) [[unlikely]] {
      return result;
    }
  }

  m_cursor.resetCursor();

  // Before calling the IDirect3DDevice9::Reset method for a device, an application should release
  // any explicit render targets, depth stencil surfaces, additional swap chains, state blocks, and
  // D3DPOOL_DEFAULT resources associated with the device.
  //
  // We have to check after the references held by SetTexture, etc. are cleared. This matches what
  // Windows D3D9 does.
  if (const uint32t Remaining = getLosableCounter();
      Remaining != 0U && !isExtended() && m_options.countLosableResources) [[unlikely]] {
    Logger::warn(str::format("D3D9DeviceEx::Reset: Device reset failed due to pending losable "
                             "resources. Remaining resources: ",
                             Remaining));
    return D3DERR_INVALIDCALL;
  }

  return resetSwapChainNoThrow(parameters, nullptr);
}

auto D3D9DeviceEx::resetSwapChainNoThrow(D3DPRESENT_PARAMETERS* parameters,
                                         D3DDISPLAYMODEEX*      fullscreenMode) -> HRESULT {
  try {
    return resetSwapChain(parameters, fullscreenMode);
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return D3DERR_OUTOFVIDEOMEMORY;
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::ResetEx(D3DPRESENT_PARAMETERS* pPresentationParameters,
                                             D3DDISPLAYMODEEX* pFullscreenDisplayMode) -> HRESULT {
  const SwvkFrameEventTimer Timer(m_device->diagnostics(), SwvkFrameEvent::kReset, "");
  const auto                Lock = lockDevice();

  if (pPresentationParameters == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (m_device_type != D3DDEVTYPE_NULLREF) [[likely]] {
    HRESULT result = D3D9InterfaceEx::validatePresentationParametersEx(
      pPresentationParameters, pFullscreenDisplayMode, isExtended());

    if (SUCCEEDED(result) && getHeadCount() > 1U) {
      result = D3D9InterfaceEx::validateAdapterGroupParameters(
        m_window, {pPresentationParameters, getHeadCount()}, isExtended());
    }

    if (FAILED(result)) [[unlikely]] {
      return result;
    }
  }

  return resetSwapChainNoThrow(pPresentationParameters, pFullscreenDisplayMode);
}

void D3D9DeviceEx::resetState(bool autoDepthStencil) {
  using enum D3D9DeviceDirtyFlag;

  SetDepthStencilSurface(nullptr);

  for (uint32t i = 0U; i < caps::kMaxSimultaneousRenderTargets; i++) {
    setRenderTargetInternal(i, nullptr);
  }

  D3D9RenderStates& states = *m_state.renderStates;
  setDefaultRenderStates(
    states, autoDepthStencil, m_device->properties().core.properties.limits.pointSizeRange[1]);

  bindBlendFactor();
  bindDepthStencilReference();

  // The next draw binds all of it again, and writes all push data
  m_dirty.set(kBlendState,
              kDepthStencilState,
              kRasterizerState,
              kDepthBias,
              kAlphaTestState,
              kMultiSampleState,
              kFfVertexData,
              kFog,
              kClipPlanes,
              kPointScale,
              kFfVertexBlend,
              kSharedPixelShaderData,
              kFfPixelShader,
              kInputLayout,
              kPushDataShared,
              kPushDataVs,
              kPushDataFfvs,
              kPushDataFfps);

  // The states that are kept somewhere else as well. Upstream forgets the one for specular, which
  // then stays on until the application turns it on and off.
  for (const D3DRENDERSTATETYPE State : {D3DRS_ALPHAREF,
                                         D3DRS_TEXTUREFACTOR,
                                         D3DRS_SPECULARENABLE,
                                         D3DRS_POINTSIZE_MIN,
                                         D3DRS_POINTSIZE_MAX,
                                         D3DRS_POINTSIZE}) {
    applyRenderState(State, 0U, states[State]);
  }

  updatePointMode(false);

  setDefaultTextureStages(*m_state.textureStages);
  setDefaultSamplerStates(*m_state.samplerStates);

  m_state.streamFreq.fill(1U);

  // Belongs to the stream frequencies. Upstream forgets it, and a later SetStreamSourceFreq with
  // the default value changes nothing, so that the stream would stay instanced.
  m_vb_slot_tracking.instanced               = 0U;

  // Belongs to D3DSAMP_MIPMAPLODBIAS. Forgotten by upstream as well.
  m_texture_slot_tracking.fetch4SamplerState = 0U;

  // Depends on D3DTSS_TEXTURETRANSFORMFLAGS
  m_texture_slot_tracking.projected          = 0U;

  for (uint32t i = 0U; i < kD3D9SamplerCount; i++) {
    setStateTexture(i, nullptr);
  }

  emitCs([](SwvkContext* context) -> void {
    for (uint32t i = 0U; i < kD3D9SamplerCount; i++) {
      const D3D9TextureSlot Slot = getTextureSlot(i);
      context->bindResourceImageView(Slot.stage, Slot.index, nullptr);
    }
  });

  m_texture_slot_tracking.textureDirty      = 0U;
  m_texture_slot_tracking.depth             = 0U;
  m_texture_slot_tracking.samplerStateDirty = (1U << kD3D9SamplerCount) - 1U;

  constexpr dakt::array<float, 4U> kNoPlane = {};

  for (uint32t i = 0U; i < caps::kMaxClipPlanes; i++) {
    SetClipPlane(i, kNoPlane.data());
  }

  for (uint32t i = 0U; i < caps::kMaxSimultaneousRenderTargets; i++) {
    updateAnyColorWrites(i);
  }

  SetIndices(nullptr);

  for (uint32t i = 0U; i < caps::kMaxStreams; i++) {
    SetStreamSource(i, nullptr, 0U, 0U);
  }

  m_alpha_test_enabled = false;
  m_atoc_enabled       = false;
  m_nvdb_enabled       = false;
}

auto D3D9DeviceEx::resetSwapChain(D3DPRESENT_PARAMETERS* parameters,
                                  D3DDISPLAYMODEEX*      fullscreenMode) -> HRESULT {
  logParameters(*parameters);

  // One for each head. Checked before head 0 is touched.
  const dakt::span<D3DPRESENT_PARAMETERS> Heads(parameters, getHeadCount());

  if (!dakt::ranges::all_of(Heads, [this](const D3DPRESENT_PARAMETERS& head) -> bool {
        return isBackBufferValid(head, m_device_type);
      })) {
    return D3DERR_INVALIDCALL;
  }

  D3DPRESENT_PARAMETERS& first = Heads.front();

  if (m_dlaa != nullptr) [[unlikely]] {
    decideDlaa(first);
  }

  if (m_implicit_swapchain != nullptr) {
    const HRESULT Result = m_implicit_swapchain->reset(first, fullscreenMode);

    if (FAILED(Result)) {
      return Result;
    }
  } else {
    m_implicit_swapchain =
      Com<D3D9SwapChainEx, false>(new D3D9SwapChainEx(this, first, fullscreenMode, *m_adapter));
    m_recent_swapchain = m_implicit_swapchain.ptr();
  }

  if (first.EnableAutoDepthStencil != FALSE) {
    const HRESULT Result = createAutoDepthStencil(first);

    if (FAILED(Result)) {
      return Result;
    }
  }

  // Extended devices will not reset the MinZ/MaxZ viewport values
  const float fMinZ = m_state.viewport.MinZ;
  const float fMaxZ = m_state.viewport.MaxZ;

  SetRenderTarget(0U, m_implicit_swapchain->getBackBuffer(0U));

  if (isExtended()) {
    m_state.viewport.MinZ = fMinZ;
    m_state.viewport.MaxZ = fMaxZ;
  }

  // Force this if we end up binding the same RT to make scissor change go into effect
  m_dirty.set(D3D9DeviceDirtyFlag::kViewportScissor);

  // Subordinate heads come last so that head 0 stays bound if one fails. Heads with an auto depth
  // stencil match head 0's size and format, so they share it.
  return resetOtherHeads(Heads.subspan(1U),
                         fullscreenMode != nullptr
                           ? dakt::span(fullscreenMode, Heads.size()).subspan(1U)
                           : dakt::span<D3DDISPLAYMODEEX>());
}

auto D3D9DeviceEx::createAutoDepthStencil(const D3DPRESENT_PARAMETERS& parameters) -> HRESULT {
  const D3D9Format      Format = enumerateFormat(parameters.AutoDepthStencilFormat);

  D3D9CommonTextureDesc desc   = {
   .width              = parameters.BackBufferWidth,
   .height             = parameters.BackBufferHeight,
   .depth              = 1U,
   .arraySize          = 1U,
   .mipLevels          = 1U,
   .usage              = D3DUSAGE_DEPTHSTENCIL,
   .format             = Format,
   .pool               = D3DPOOL_DEFAULT,
   .multiSample        = parameters.MultiSampleType,
   .multisampleQuality = parameters.MultiSampleQuality,
   .discard            = (parameters.Flags & D3DPRESENTFLAG_DISCARD_DEPTHSTENCIL) != 0U,
   .isBackBuffer       = false,
   .isAttachmentOnly   = true,
   .isLockable         = isLockableDepthStencilFormat(Format),
  };

  if (FAILED(D3D9CommonTexture::normalizeTextureProperties(*this, D3DRTYPE_SURFACE, desc))) {
    return D3DERR_NOTAVAILABLE;
  }

  m_auto_depth_stencil = Com<D3D9Surface, false>(new D3D9Surface(this, desc, isExtended()));
  initTexture(*m_auto_depth_stencil->getCommonTexture());
  SetDepthStencilSurface(m_auto_depth_stencil.ptr());
  return D3D_OK;
}

auto D3D9DeviceEx::resetOtherHeads(dakt::span<D3DPRESENT_PARAMETERS> parameters,
                                   dakt::span<D3DDISPLAYMODEEX>      fullscreenModes) -> HRESULT {
  for (usize i = 0U; i < parameters.size(); i++) {
    const D3DDISPLAYMODEEX* pMode = fullscreenModes.empty() ? nullptr : &fullscreenModes[i];

    if (i < m_group_heads.size()) {
      const HRESULT Result = m_group_heads[i]->reset(parameters[i], pMode);

      if (FAILED(Result)) {
        return Result;
      }
    } else {
      Com<D3D9SwapChainEx, false> head(
        new D3D9SwapChainEx(this, parameters[i], pMode, *m_adapter->getAdapterGroup()[i + 1U]));
      m_group_heads.push_back(dakt::move(head));
    }
  }

  return D3D_OK;
}

auto D3D9DeviceEx::getHeadCount() const noexcept -> uint32t {
  if (!hasBehaviorFlag(D3DCREATE_ADAPTERGROUP_DEVICE)) {
    return 1U;
  }

  return dakt::max(static_cast<uint32t>(m_adapter->getAdapterGroup().size()), 1U);
}

// Swap chains

auto D3D9DeviceEx::getHeadSwapChain(UINT index) const noexcept -> D3D9SwapChainEx* {
  if (index == 0U) [[likely]] {
    return m_implicit_swapchain.ptr();
  }

  return index <= m_group_heads.size() ? m_group_heads[index - 1U].ptr() : nullptr;
}

void D3D9DeviceEx::forgetSwapChain(const D3D9SwapChainEx& swapchain) noexcept {
  // Ensures that GetFrontBufferData on another thread doesn't accidentally access a stale pointer
  const auto Lock = lockDevice();

  if (m_recent_swapchain == &swapchain) {
    m_recent_swapchain = m_implicit_swapchain.ptr();
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateAdditionalSwapChain(
  D3DPRESENT_PARAMETERS* pPresentationParameters, IDirect3DSwapChain9** pSwapChain) -> HRESULT {
  const auto Lock = lockDevice();

  initReturnPtr(pSwapChain);

  if (pSwapChain == nullptr || pPresentationParameters == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  // Additional fullscreen swapchains are forbidden, and we can't make another swapchain if we are
  // fullscreen.
  if (pPresentationParameters->Windowed
      == FALSE
      || m_implicit_swapchain->getPresentParameters().Windowed
      == FALSE) {
    return D3DERR_INVALIDCALL;
  }

  if (isDeviceLost()) [[unlikely]] {
    return D3DERR_DEVICELOST;
  }

  m_implicit_swapchain->invalidate(pPresentationParameters->hDeviceWindow);

  try {
    const auto SwapChain =
      makeCom<D3D9SwapChainEx>(this, *pPresentationParameters, nullptr, *m_adapter);
    incrementLosableCounter();

    *pSwapChain = SwapChain.ref();
    return D3D_OK;
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return D3DERR_NOTAVAILABLE;
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetSwapChain(UINT iSwapChain, IDirect3DSwapChain9** pSwapChain)
  -> HRESULT {
  const auto Lock = lockDevice();

  initReturnPtr(pSwapChain);

  if (pSwapChain == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // This only returns the implicit head swapchains...
  D3D9SwapChainEx* pHead = getHeadSwapChain(iSwapChain);

  if (pHead == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pSwapChain = ref(pHead);
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetNumberOfSwapChains() -> UINT {
  // This only counts the implicit head swapchains...
  return static_cast<UINT>(m_group_heads.size()) + 1U;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetBackBuffer(UINT                iSwapChain,
                                                   UINT                iBackBuffer,
                                                   D3DBACKBUFFER_TYPE  type,
                                                   IDirect3DSurface9** ppBackBuffer) -> HRESULT {
  initReturnPtr(ppBackBuffer);

  D3D9SwapChainEx* pHead = getHeadSwapChain(iSwapChain);
  return pHead != nullptr ? pHead->GetBackBuffer(iBackBuffer, type, ppBackBuffer)
                          : D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetFrontBufferData(UINT               iSwapChain,
                                                        IDirect3DSurface9* pDestSurface)
  -> HRESULT {
  const auto Lock = lockDevice();

  // In windowed mode, GetFrontBufferData takes a screenshot of the entire screen. We use the last
  // used swapchain as a workaround. Total War: Medieval 2 relies on this.
  D3D9SwapChainEx* pSwapChain =
    iSwapChain == 0U ? m_recent_swapchain : getHeadSwapChain(iSwapChain);

  return pSwapChain != nullptr ? pSwapChain->GetFrontBufferData(pDestSurface) : D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetRasterStatus(UINT              iSwapChain,
                                                     D3DRASTER_STATUS* pRasterStatus) -> HRESULT {
  D3D9SwapChainEx* pHead = getHeadSwapChain(iSwapChain);
  return pHead != nullptr ? pHead->GetRasterStatus(pRasterStatus) : D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetDisplayMode(UINT iSwapChain, D3DDISPLAYMODE* pMode)
  -> HRESULT {
  D3D9SwapChainEx* pHead = getHeadSwapChain(iSwapChain);
  return pHead != nullptr ? pHead->GetDisplayMode(pMode) : D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetDisplayModeEx(UINT                iSwapChain,
                                                      D3DDISPLAYMODEEX*   pMode,
                                                      D3DDISPLAYROTATION* pRotation) -> HRESULT {
  D3D9SwapChainEx* pHead = getHeadSwapChain(iSwapChain);
  return pHead != nullptr ? pHead->GetDisplayModeEx(pMode, pRotation) : D3DERR_INVALIDCALL;
}

void STDMETHODCALLTYPE D3D9DeviceEx::SetGammaRamp(UINT iSwapChain,
                                                  DWORD /*flags*/,
                                                  const D3DGAMMARAMP* pRamp) {
  D3D9SwapChainEx* pHead = getHeadSwapChain(iSwapChain);

  if (pHead != nullptr) [[likely]] {
    pHead->setGammaRamp(pRamp);
  }
}

void STDMETHODCALLTYPE D3D9DeviceEx::GetGammaRamp(UINT iSwapChain, D3DGAMMARAMP* pRamp) {
  D3D9SwapChainEx* pHead = getHeadSwapChain(iSwapChain);

  if (pHead != nullptr) [[likely]] {
    pHead->getGammaRamp(pRamp);
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::WaitForVBlank(UINT iSwapChain) -> HRESULT {
  if (getHeadSwapChain(iSwapChain) == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  static dakt::atomic<bool> shown = {false};

  if (!shown.exchange(true)) {
    Logger::warn("D3D9SwapChainEx::WaitForVBlank: Stub");
  }

  return D3D_OK;
}

// Presenting

auto STDMETHODCALLTYPE D3D9DeviceEx::Present(const RECT*    pSourceRect,
                                             const RECT*    pDestRect,
                                             HWND           hDestWindowOverride,
                                             const RGNDATA* pDirtyRegion) -> HRESULT {
  return PresentEx(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, 0U);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::PresentEx(const RECT*    pSourceRect,
                                               const RECT*    pDestRect,
                                               HWND           hDestWindowOverride,
                                               const RGNDATA* pDirtyRegion,
                                               DWORD          dwFlags) -> HRESULT {
  const auto Lock = lockDevice();

  if (m_dlaa != nullptr) [[unlikely]] {
    endDlaaFrame();
  }

  if (m_cursor.isSoftwareCursor()) {
    D3D9SoftwareCursor& cursor = m_cursor.getSoftwareCursor();
    m_implicit_swapchain->setCursorPosition(cursor);

    // Once a hardware cursor has been set or the device has been reset, we need to ensure that we
    // render a 0-sized rectangle first, and only then fully clear the software cursor.
    if (cursor.clearCursor) [[unlikely]] {
      cursor.width       = 0U;
      cursor.height      = 0U;
      cursor.xHotSpot    = 0U;
      cursor.yHotSpot    = 0U;
      cursor.clearCursor = false;
    }
  }

  // Head 0 presents last since it paces the whole adapter group
  HRESULT result = D3D_OK;

  for (const Com<D3D9SwapChainEx, false>& head : m_group_heads) {
    const HRESULT HeadResult = head->Present(nullptr, nullptr, nullptr, nullptr, dwFlags);

    if (SUCCEEDED(result)) {
      result = HeadResult;
    }
  }

  const HRESULT ImplicitResult = m_implicit_swapchain->Present(
    pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, dwFlags);

  return FAILED(result) ? result : ImplicitResult;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetMaximumFrameLatency(UINT maxLatency) -> HRESULT {
  constexpr UINT kHighestValue = 30U;

  const auto     Lock          = lockDevice();

  if (maxLatency > kHighestValue) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  m_frame_latency =
    maxLatency != 0U ? dakt::min(maxLatency, kMaxFrameLatency) : kDefaultFrameLatency;

  m_implicit_swapchain->syncFrameLatency();
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetMaximumFrameLatency(UINT* pMaxLatency) -> HRESULT {
  const auto Lock = lockDevice();

  if (pMaxLatency == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pMaxLatency = m_frame_latency;
  return D3D_OK;
}

// Cursor

auto STDMETHODCALLTYPE D3D9DeviceEx::SetCursorProperties(UINT               xHotSpot,
                                                         UINT               yHotSpot,
                                                         IDirect3DSurface9* pCursorBitmap)
  -> HRESULT {
  const auto         Lock     = lockDevice();

  const D3D9Surface* pSurface = getSurface(pCursorBitmap);

  if (pSurface == nullptr || pSurface->getCommonTexture()->desc().format != D3D9Format::kA8R8G8B8)
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Of the level that was passed. Upstream always takes the first one of the texture.
  const VkExtent2D Extent = pSurface->getSurfaceExtent();

  // It makes no sense to have a hotspot outside of the bitmap
  if (!isPowerOfTwo(Extent.width)
      || !isPowerOfTwo(Extent.height)
      || xHotSpot
      >= Extent.width
      || yHotSpot
      >= Extent.height) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // For some reason the cursor bitmap size validation is done against the display mode dimensions
  // (which makes for an interesting situation on windowed swapchains...)
  D3DDISPLAYMODEEX mode = {};
  mode.Size             = sizeof(mode);

  if (FAILED(m_adapter->getAdapterDisplayModeEx(&mode, nullptr))
      || Extent.width
      > mode.Width
      || Extent.height
      > mode.Height) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3D9CommonTexture& texture = *pSurface->getCommonTexture();
  D3DLOCKED_BOX      box     = {};
  const HRESULT      Locked  = lockImage(
    texture, pSurface->getFace(), pSurface->getMipLevel(), box, nullptr, D3DLOCK_READONLY);

  if (FAILED(Locked)) [[unlikely]] {
    return Locked;
  }

  // Use a hardware cursor if w/h == 32 px or when windowed. We need to consider applications that
  // might misbehave in windowed mode, setting a cursor smaller or larger than 32 x 32 px.
  const bool bHardware =
    (Extent.width == kHardwareCursorWidth && Extent.height == kHardwareCursorHeight)
    || m_implicit_swapchain->getPresentParameters().Windowed
    != FALSE;

  const usize                        Pitch    = usize{Extent.width} * kHardwareCursorFormatSize;
  const dakt::span<const dakt::byte> Source   = getLockedBytes(box, Extent.height);
  const auto                         SrcPitch = static_cast<usize>(box.RowPitch);

  CursorBitmap                       hardware = {};
  dakt::vector<dakt::byte>           software;

  if (bHardware) {
    copyRows(dakt::as_writable_bytes(dakt::span(hardware)), kHardwareCursorPitch, Source, SrcPitch);
  } else {
    software.resize(Pitch * Extent.height);
    copyRows(software, Pitch, Source, SrcPitch);
  }

  const HRESULT Unlocked = unlockImage(texture, pSurface->getFace(), pSurface->getMipLevel());

  if (FAILED(Unlocked)) [[unlikely]] {
    return Unlocked;
  }

  if (bHardware) {
    m_cursor.setHardwareCursor(xHotSpot, yHotSpot, hardware);
  } else {
    m_implicit_swapchain->setCursorTexture(Extent, software);
    m_cursor.setSoftwareCursor(xHotSpot, yHotSpot, Extent.width, Extent.height);
  }

  return D3D_OK;
}

DAKTLIB_END_NAMESPACE_SWVK
