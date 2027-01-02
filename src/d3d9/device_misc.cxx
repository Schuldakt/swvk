/// @file device_misc.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Methods of the Direct3D 9 device that are not about drawing, resources or presenting
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <atomic>
#include <cfenv>
#include <memory>
#include <utility>

#include <com/include.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/annotation.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <util/flush.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Sets the floating point unit up as Direct3D 9 does
void setupFpu() noexcept {
  // Clears exceptions and disables them
  dakt::fenv_t previous;
  dakt::feholdexcept(&previous);
  dakt::fesetround(FE_TONEAREST);
}

/// @brief Logs a message the first time
void warnOnce(dakt::atomic<bool>& shown, const char* message) {
  if (!shown.exchange(true)) {
    Logger::warn(message);
  }
}

} // namespace

D3D9DeviceEx::D3D9DeviceEx(IDirect3D9Ex&                parent,
                           D3D9Adapter&                 adapter,
                           D3DDEVTYPE                   deviceType,
                           HWND                         focusWindow,
                           DWORD                        behaviorFlags,
                           Rc<SwvkDevice>               device,
                           dakt::unique_ptr<SwvkNgxApi> ngxApi)
    : D3D9DeviceEx(adapter,
                   deviceType,
                   focusWindow,
                   behaviorFlags,
                   dakt::move(device),
                   dakt::move(ngxApi)) {
  m_parent = &parent;

  if ((behaviorFlags & D3DCREATE_FPU_PRESERVE) == 0U) {
    setupFpu();
  }

  if (m_device->debugFlags().test(SwvkDebugFlag::kMarkers)) {
    m_annotation = dakt::make_shared<D3D9UserDefinedAnnotation>(*this);
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::TestCooperativeLevel() -> HRESULT {
  const auto Lock = lockDevice();

  // Equivalent of D3D11/DXGI present tests. We can always present.
  switch (m_device_lost_state) {
    case D3D9DeviceLostState::kOk      : return D3D_OK;
    case D3D9DeviceLostState::kNotReset: return D3DERR_DEVICENOTRESET;
    default                            : return D3DERR_DEVICELOST;
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::EvictManagedResources() -> HRESULT {
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetDirect3D(IDirect3D9** ppD3D9) -> HRESULT {
  if (ppD3D9 == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  *ppD3D9 = m_parent.ref();
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetDeviceCaps(D3DCAPS9* pCaps) -> HRESULT {
  // Only for hardware vertex processing, where nine matrices can be used for indexed blending
  constexpr DWORD kMaxBlendMatrixIndex = 8U;

  if (pCaps == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  // Fails for a device type that no device can have
  const HRESULT Result             = m_adapter->getDeviceCaps(m_device_type, pCaps);
  pCaps->MaxVertexBlendMatrixIndex = kMaxBlendMatrixIndex;
  return Result;
}

void STDMETHODCALLTYPE D3D9DeviceEx::SetCursorPosition(int x, int y, DWORD /*flags*/) {
  const auto Lock = lockDevice();

  // Nobody found a case where the update was not immediate, in full screen or windowed, so the flag
  // D3DCURSOR_IMMEDIATE_UPDATE is ignored
  m_cursor.updateCursor(x, y);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::ShowCursor(BOOL bShow) -> BOOL {
  const auto Lock = lockDevice();
  return m_cursor.showCursor(bShow);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetDialogBoxMode(BOOL /*bEnableDialogs*/) -> HRESULT {
  // The documentation lists many conditions for an error, but Microsoft's implementation does not
  // return one for any of them
  return D3D_OK;
}

// Some games don't even call BeginScene and EndScene

auto STDMETHODCALLTYPE D3D9DeviceEx::BeginScene() -> HRESULT {
  const auto Lock = lockDevice();

  if (m_in_scene) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  m_in_scene = true;
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::EndScene() -> HRESULT {
  const auto Lock = lockDevice();

  if (!m_in_scene) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  considerFlush(GpuFlushType::kImplicitStrongHint, SwvkFrameFlush::kEndScene);

  m_in_scene = false;

  // D3D9 resets the internally bound vertex buffers and index buffer in EndScene if they were
  // unbound in the meantime. We have to ignore unbinding those buffers because of Operation
  // Flashpoint Red River, so we should also clear the bindings here, to avoid leaks.
  if (m_state.indices == nullptr) {
    bindIndices();
  }

  for (uint32t i = 0U; i < caps::kMaxStreams; i++) {
    if (m_state.vertexBuffers[i].vertexBuffer == nullptr) {
      emitCs([cIndex = i](SwvkContext* context) -> void {
        context->bindVertexBuffer(cIndex, SwvkBufferSlice(), 0U);
      });
    }
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::ValidateDevice(DWORD* pNumPasses) -> HRESULT {
  const auto Lock = lockDevice();

  if (pNumPasses != nullptr) {
    *pNumPasses = 1U;
  }

  return isDeviceLost() ? D3DERR_DEVICELOST : D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::DrawRectPatch(UINT /*handle*/,
                                                   const float* /*pNumSegs*/,
                                                   const D3DRECTPATCH_INFO* /*pRectPatchInfo*/)
  -> HRESULT {
  static dakt::atomic<bool> shown = {false};
  warnOnce(shown, "D3D9DeviceEx::DrawRectPatch: Stub");
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::DrawTriPatch(UINT /*handle*/,
                                                  const float* /*pNumSegs*/,
                                                  const D3DTRIPATCH_INFO* /*pTriPatchInfo*/)
  -> HRESULT {
  static dakt::atomic<bool> shown = {false};
  warnOnce(shown, "D3D9DeviceEx::DrawTriPatch: Stub");
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::DeletePatch(UINT /*handle*/) -> HRESULT {
  static dakt::atomic<bool> shown = {false};
  warnOnce(shown, "D3D9DeviceEx::DeletePatch: Stub");
  return D3DERR_INVALIDCALL;
}

// Ex methods

auto STDMETHODCALLTYPE D3D9DeviceEx::SetConvolutionMonoKernel(UINT /*width*/,
                                                              UINT /*height*/,
                                                              float* /*rows*/,
                                                              float* /*columns*/) -> HRESULT {
  // We don't advertise support for this
  return D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::ComposeRects(IDirect3DSurface9* /*pSrc*/,
                                                  IDirect3DSurface9* /*pDst*/,
                                                  IDirect3DVertexBuffer9* /*pSrcRectDescs*/,
                                                  UINT /*numRects*/,
                                                  IDirect3DVertexBuffer9* /*pDstRectDescs*/,
                                                  D3DCOMPOSERECTSOP /*operation*/,
                                                  int /*xoffset*/,
                                                  int /*yoffset*/) -> HRESULT {
  static dakt::atomic<bool> shown = {false};
  warnOnce(shown, "D3D9DeviceEx::ComposeRects: Stub");
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetGPUThreadPriority(INT* pPriority) -> HRESULT {
  static dakt::atomic<bool> shown = {false};
  warnOnce(shown, "D3D9DeviceEx::GetGPUThreadPriority: Stub");

  if (pPriority == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pPriority = 0;
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetGPUThreadPriority(INT /*priority*/) -> HRESULT {
  static dakt::atomic<bool> shown = {false};
  warnOnce(shown, "D3D9DeviceEx::SetGPUThreadPriority: Stub");
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CheckResourceResidency(IDirect3DResource9** /*pResourceArray*/,
                                                            UINT32 /*numResources*/) -> HRESULT {
  static dakt::atomic<bool> shown = {false};
  warnOnce(shown, "D3D9DeviceEx::CheckResourceResidency: Stub");
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CheckDeviceState(HWND /*hDestinationWindow*/) -> HRESULT {
  static dakt::atomic<bool> shown = {false};
  warnOnce(shown, "D3D9DeviceEx::CheckDeviceState: Stub");
  return D3D_OK;
}

// Device loss, for the swap chain

void D3D9DeviceEx::notifyFullscreen(HWND window, bool fullscreen) {
  const auto Lock = lockDevice();

  if (fullscreen) {
    if (m_fullscreen_window != nullptr && m_fullscreen_window != window) [[unlikely]] {
      Logger::warn("Multiple fullscreen windows detected.");
    }

    m_fullscreen_window = window;
  } else if (m_fullscreen_window == window) [[likely]] {
    m_fullscreen_window = nullptr;
  } else {
    Logger::warn("Window was not fullscreen in the first place.");
  }
}

void D3D9DeviceEx::notifyWindowActivated(HWND window, bool activated) {
  const auto Lock = lockDevice();

  if (!m_options.deviceLossOnFocusLoss || isExtended()) [[likely]] {
    return;
  }

  if (activated && m_device_lost_state == D3D9DeviceLostState::kLost) {
    Logger::info("Device not reset");
    m_device_lost_state = D3D9DeviceLostState::kNotReset;
  } else if (!activated
             && m_device_lost_state
             != D3D9DeviceLostState::kLost
             && m_fullscreen_window
             == window) {
    Logger::info("Device lost");
    m_device_lost_state = D3D9DeviceLostState::kLost;
    m_fullscreen_window = nullptr;
  }
}

DAKTLIB_END_NAMESPACE_SWVK
