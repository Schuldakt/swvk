/// @file timed_device.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The Direct3D 9 device that measures every call, for the frame diagnostics
/// @version 0.1
/// @date 2026-12-29

#ifndef SWVK_D3D9_TIMED_DEVICE_HXX
#define SWVK_D3D9_TIMED_DEVICE_HXX

#include <core/config>

#include <com/include.hxx>
#include <d3d9/device.hxx>
#include <d3d9/include.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <swtor-vk/frame_diagnostics.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Stands in front of the device and measures each call
///
/// Only there if @ref SwvkDevice::diagnostics is. The application then gets this object wherever it
/// would get the device, which owns it and counts its references. Otherwise nothing is in front of
/// the device, and its methods do not even ask whether they are measured.
class D3D9TimedDevice : public IDirect3DDevice9Ex {

  public:
    /// @param device The device, which outlives this object
    /// @param diagnostics Where the times go
    D3D9TimedDevice(D3D9DeviceEx& device, SwvkFrameDiagnostics& diagnostics) noexcept
        : m_device(&device)
        , m_diagnostics(&diagnostics) {}

    virtual ~D3D9TimedDevice()                                                   = default;

    D3D9TimedDevice(const D3D9TimedDevice&)                                      = delete;
    D3D9TimedDevice(D3D9TimedDevice&&)                                           = delete;
    auto                   operator=(const D3D9TimedDevice&) -> D3D9TimedDevice& = delete;
    auto                   operator=(D3D9TimedDevice&&) -> D3D9TimedDevice&      = delete;

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override {
      return m_device->QueryInterface(riid, ppvObject);
    }

    auto STDMETHODCALLTYPE AddRef() -> ULONG override { return m_device->AddRef(); }

    /// @brief Releases the device, which may destroy this object
    auto STDMETHODCALLTYPE Release() -> ULONG override { return m_device->Release(); }

    auto STDMETHODCALLTYPE TestCooperativeLevel() -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kTestCooperativeLevel);
      return m_device->TestCooperativeLevel();
    }

    auto STDMETHODCALLTYPE GetAvailableTextureMem() -> UINT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetAvailableTextureMem);
      return m_device->GetAvailableTextureMem();
    }

    auto STDMETHODCALLTYPE EvictManagedResources() -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kEvictManagedResources);
      return m_device->EvictManagedResources();
    }

    auto STDMETHODCALLTYPE GetDirect3D(IDirect3D9** ppD3D9) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetDirect3D);
      return m_device->GetDirect3D(ppD3D9);
    }

    auto STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9* pCaps) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetDeviceCaps);
      return m_device->GetDeviceCaps(pCaps);
    }

    auto STDMETHODCALLTYPE GetDisplayMode(UINT iSwapChain, D3DDISPLAYMODE* pMode)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetDisplayMode);
      return m_device->GetDisplayMode(iSwapChain, pMode);
    }

    auto STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* pParameters)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetCreationParameters);
      return m_device->GetCreationParameters(pParameters);
    }

    auto STDMETHODCALLTYPE SetCursorProperties(UINT               xHotSpot,
                                               UINT               yHotSpot,
                                               IDirect3DSurface9* pCursorBitmap)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetCursorProperties);
      return m_device->SetCursorProperties(xHotSpot, yHotSpot, pCursorBitmap);
    }

    void STDMETHODCALLTYPE SetCursorPosition(int x, int y, DWORD flags) override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetCursorPosition);
      m_device->SetCursorPosition(x, y, flags);
    }

    auto STDMETHODCALLTYPE ShowCursor(BOOL bShow) -> BOOL override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kShowCursor);
      return m_device->ShowCursor(bShow);
    }

    auto STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pPresentationParameters,
                                                     IDirect3DSwapChain9**  pSwapChain)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateAdditionalSwapChain);
      return m_device->CreateAdditionalSwapChain(pPresentationParameters, pSwapChain);
    }

    auto STDMETHODCALLTYPE GetSwapChain(UINT iSwapChain, IDirect3DSwapChain9** pSwapChain)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetSwapChain);
      return m_device->GetSwapChain(iSwapChain, pSwapChain);
    }

    auto STDMETHODCALLTYPE GetNumberOfSwapChains() -> UINT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetNumberOfSwapChains);
      return m_device->GetNumberOfSwapChains();
    }

    auto STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* pPresentationParameters)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kReset);
      return m_device->Reset(pPresentationParameters);
    }

    auto STDMETHODCALLTYPE Present(const RECT*    pSourceRect,
                                   const RECT*    pDestRect,
                                   HWND           hDestWindowOverride,
                                   const RGNDATA* pDirtyRegion) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kPresent);
      return m_device->Present(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
    }

    auto STDMETHODCALLTYPE GetBackBuffer(UINT                iSwapChain,
                                         UINT                iBackBuffer,
                                         D3DBACKBUFFER_TYPE  type,
                                         IDirect3DSurface9** ppBackBuffer) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetBackBuffer);
      return m_device->GetBackBuffer(iSwapChain, iBackBuffer, type, ppBackBuffer);
    }

    auto STDMETHODCALLTYPE GetRasterStatus(UINT iSwapChain, D3DRASTER_STATUS* pRasterStatus)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetRasterStatus);
      return m_device->GetRasterStatus(iSwapChain, pRasterStatus);
    }

    auto STDMETHODCALLTYPE SetDialogBoxMode(BOOL bEnableDialogs) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetDialogBoxMode);
      return m_device->SetDialogBoxMode(bEnableDialogs);
    }

    void STDMETHODCALLTYPE SetGammaRamp(UINT                iSwapChain,
                                        DWORD               flags,
                                        const D3DGAMMARAMP* pRamp) override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetGammaRamp);
      m_device->SetGammaRamp(iSwapChain, flags, pRamp);
    }

    void STDMETHODCALLTYPE GetGammaRamp(UINT iSwapChain, D3DGAMMARAMP* pRamp) override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetGammaRamp);
      m_device->GetGammaRamp(iSwapChain, pRamp);
    }

    auto STDMETHODCALLTYPE CreateTexture(UINT                width,
                                         UINT                height,
                                         UINT                levels,
                                         DWORD               usage,
                                         D3DFORMAT           format,
                                         D3DPOOL             pool,
                                         IDirect3DTexture9** ppTexture,
                                         HANDLE*             pSharedHandle) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateTexture);
      return m_device->CreateTexture(
        width, height, levels, usage, format, pool, ppTexture, pSharedHandle);
    }

    auto STDMETHODCALLTYPE CreateVolumeTexture(UINT                      width,
                                               UINT                      height,
                                               UINT                      depth,
                                               UINT                      levels,
                                               DWORD                     usage,
                                               D3DFORMAT                 format,
                                               D3DPOOL                   pool,
                                               IDirect3DVolumeTexture9** ppVolumeTexture,
                                               HANDLE* pSharedHandle) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateVolumeTexture);
      return m_device->CreateVolumeTexture(
        width, height, depth, levels, usage, format, pool, ppVolumeTexture, pSharedHandle);
    }

    auto STDMETHODCALLTYPE CreateCubeTexture(UINT                    edgeLength,
                                             UINT                    levels,
                                             DWORD                   usage,
                                             D3DFORMAT               format,
                                             D3DPOOL                 pool,
                                             IDirect3DCubeTexture9** ppCubeTexture,
                                             HANDLE* pSharedHandle) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateCubeTexture);
      return m_device->CreateCubeTexture(
        edgeLength, levels, usage, format, pool, ppCubeTexture, pSharedHandle);
    }

    auto STDMETHODCALLTYPE CreateVertexBuffer(UINT                     length,
                                              DWORD                    usage,
                                              DWORD                    fvf,
                                              D3DPOOL                  pool,
                                              IDirect3DVertexBuffer9** ppVertexBuffer,
                                              HANDLE* pSharedHandle) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateVertexBuffer);
      return m_device->CreateVertexBuffer(length, usage, fvf, pool, ppVertexBuffer, pSharedHandle);
    }

    auto STDMETHODCALLTYPE CreateIndexBuffer(UINT                    length,
                                             DWORD                   usage,
                                             D3DFORMAT               format,
                                             D3DPOOL                 pool,
                                             IDirect3DIndexBuffer9** ppIndexBuffer,
                                             HANDLE* pSharedHandle) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateIndexBuffer);
      return m_device->CreateIndexBuffer(length, usage, format, pool, ppIndexBuffer, pSharedHandle);
    }

    auto STDMETHODCALLTYPE CreateRenderTarget(UINT                width,
                                              UINT                height,
                                              D3DFORMAT           format,
                                              D3DMULTISAMPLE_TYPE multiSample,
                                              DWORD               multisampleQuality,
                                              BOOL                lockable,
                                              IDirect3DSurface9** ppSurface,
                                              HANDLE* pSharedHandle) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateRenderTarget);
      return m_device->CreateRenderTarget(
        width, height, format, multiSample, multisampleQuality, lockable, ppSurface, pSharedHandle);
    }

    auto STDMETHODCALLTYPE CreateDepthStencilSurface(UINT                width,
                                                     UINT                height,
                                                     D3DFORMAT           format,
                                                     D3DMULTISAMPLE_TYPE multiSample,
                                                     DWORD               multisampleQuality,
                                                     BOOL                discard,
                                                     IDirect3DSurface9** ppSurface,
                                                     HANDLE* pSharedHandle) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateDepthStencilSurface);
      return m_device->CreateDepthStencilSurface(
        width, height, format, multiSample, multisampleQuality, discard, ppSurface, pSharedHandle);
    }

    auto STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* pSourceSurface,
                                         const RECT*        pSourceRect,
                                         IDirect3DSurface9* pDestinationSurface,
                                         const POINT*       pDestPoint) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kUpdateSurface);
      return m_device->UpdateSurface(pSourceSurface, pSourceRect, pDestinationSurface, pDestPoint);
    }

    auto STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9* pSourceTexture,
                                         IDirect3DBaseTexture9* pDestinationTexture)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kUpdateTexture);
      return m_device->UpdateTexture(pSourceTexture, pDestinationTexture);
    }

    auto STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9* pRenderTarget,
                                               IDirect3DSurface9* pDestSurface)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetRenderTargetData);
      return m_device->GetRenderTargetData(pRenderTarget, pDestSurface);
    }

    auto STDMETHODCALLTYPE GetFrontBufferData(UINT iSwapChain, IDirect3DSurface9* pDestSurface)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetFrontBufferData);
      return m_device->GetFrontBufferData(iSwapChain, pDestSurface);
    }

    auto STDMETHODCALLTYPE StretchRect(IDirect3DSurface9*   pSourceSurface,
                                       const RECT*          pSourceRect,
                                       IDirect3DSurface9*   pDestSurface,
                                       const RECT*          pDestRect,
                                       D3DTEXTUREFILTERTYPE filter) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kStretchRect);
      return m_device->StretchRect(pSourceSurface, pSourceRect, pDestSurface, pDestRect, filter);
    }

    auto STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* pSurface, const RECT* pRect, D3DCOLOR color)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kColorFill);
      return m_device->ColorFill(pSurface, pRect, color);
    }

    auto STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT                width,
                                                       UINT                height,
                                                       D3DFORMAT           format,
                                                       D3DPOOL             pool,
                                                       IDirect3DSurface9** ppSurface,
                                                       HANDLE* pSharedHandle) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateOffscreenPlainSurface);
      return m_device->CreateOffscreenPlainSurface(
        width, height, format, pool, ppSurface, pSharedHandle);
    }

    auto STDMETHODCALLTYPE SetRenderTarget(DWORD              renderTargetIndex,
                                           IDirect3DSurface9* pRenderTarget) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetRenderTarget);
      return m_device->SetRenderTarget(renderTargetIndex, pRenderTarget);
    }

    auto STDMETHODCALLTYPE GetRenderTarget(DWORD               renderTargetIndex,
                                           IDirect3DSurface9** ppRenderTarget) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetRenderTarget);
      return m_device->GetRenderTarget(renderTargetIndex, ppRenderTarget);
    }

    auto STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9* pNewZStencil)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetDepthStencilSurface);
      return m_device->SetDepthStencilSurface(pNewZStencil);
    }

    auto STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9** ppZStencilSurface)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetDepthStencilSurface);
      return m_device->GetDepthStencilSurface(ppZStencilSurface);
    }

    auto STDMETHODCALLTYPE BeginScene() -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kBeginScene);
      return m_device->BeginScene();
    }

    auto STDMETHODCALLTYPE EndScene() -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kEndScene);
      return m_device->EndScene();
    }

    auto STDMETHODCALLTYPE
    Clear(DWORD count, const D3DRECT* pRects, DWORD flags, D3DCOLOR color, float z, DWORD stencil)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kClear);
      return m_device->Clear(count, pRects, flags, color, z, stencil);
    }

    auto STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE state, const D3DMATRIX* pMatrix)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetTransform);
      return m_device->SetTransform(state, pMatrix);
    }

    auto STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE state, D3DMATRIX* pMatrix)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetTransform);
      return m_device->GetTransform(state, pMatrix);
    }

    auto STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE type, const D3DMATRIX* value)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kMultiplyTransform);
      return m_device->MultiplyTransform(type, value);
    }

    auto STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9* pViewport) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetViewport);
      return m_device->SetViewport(pViewport);
    }

    auto STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* pViewport) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetViewport);
      return m_device->GetViewport(pViewport);
    }

    auto STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL9* pMaterial) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetMaterial);
      return m_device->SetMaterial(pMaterial);
    }

    auto STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9* pMaterial) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetMaterial);
      return m_device->GetMaterial(pMaterial);
    }

    auto STDMETHODCALLTYPE SetLight(DWORD index, const D3DLIGHT9* value) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetLight);
      return m_device->SetLight(index, value);
    }

    auto STDMETHODCALLTYPE GetLight(DWORD index, D3DLIGHT9* value) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetLight);
      return m_device->GetLight(index, value);
    }

    auto STDMETHODCALLTYPE LightEnable(DWORD index, BOOL enable) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kLightEnable);
      return m_device->LightEnable(index, enable);
    }

    auto STDMETHODCALLTYPE GetLightEnable(DWORD index, BOOL* pEnable) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetLightEnable);
      return m_device->GetLightEnable(index, pEnable);
    }

    auto STDMETHODCALLTYPE SetClipPlane(DWORD index, const float* pPlane) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetClipPlane);
      return m_device->SetClipPlane(index, pPlane);
    }

    auto STDMETHODCALLTYPE GetClipPlane(DWORD index, float* pPlane) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetClipPlane);
      return m_device->GetClipPlane(index, pPlane);
    }

    auto STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE state, DWORD value)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetRenderState);
      return m_device->SetRenderState(state, value);
    }

    auto STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE state, DWORD* pValue)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetRenderState);
      return m_device->GetRenderState(state, pValue);
    }

    auto STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE type, IDirect3DStateBlock9** ppSB)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateStateBlock);
      return m_device->CreateStateBlock(type, ppSB);
    }

    auto STDMETHODCALLTYPE BeginStateBlock() -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kBeginStateBlock);
      return m_device->BeginStateBlock();
    }

    auto STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9** ppSB) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kEndStateBlock);
      return m_device->EndStateBlock(ppSB);
    }

    auto STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9* pClipStatus) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetClipStatus);
      return m_device->SetClipStatus(pClipStatus);
    }

    auto STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9* pClipStatus) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetClipStatus);
      return m_device->GetClipStatus(pClipStatus);
    }

    auto STDMETHODCALLTYPE GetTexture(DWORD stage, IDirect3DBaseTexture9** ppTexture)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetTexture);
      return m_device->GetTexture(stage, ppTexture);
    }

    auto STDMETHODCALLTYPE SetTexture(DWORD stage, IDirect3DBaseTexture9* pTexture)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetTexture);
      return m_device->SetTexture(stage, pTexture);
    }

    auto STDMETHODCALLTYPE GetTextureStageState(DWORD                    stage,
                                                D3DTEXTURESTAGESTATETYPE type,
                                                DWORD* pValue) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetTextureStageState);
      return m_device->GetTextureStageState(stage, type, pValue);
    }

    auto STDMETHODCALLTYPE SetTextureStageState(DWORD                    stage,
                                                D3DTEXTURESTAGESTATETYPE type,
                                                DWORD value) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetTextureStageState);
      return m_device->SetTextureStageState(stage, type, value);
    }

    auto STDMETHODCALLTYPE GetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD* pValue)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetSamplerState);
      return m_device->GetSamplerState(sampler, type, pValue);
    }

    auto STDMETHODCALLTYPE SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD value)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetSamplerState);
      return m_device->SetSamplerState(sampler, type, value);
    }

    auto STDMETHODCALLTYPE ValidateDevice(DWORD* pNumPasses) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kValidateDevice);
      return m_device->ValidateDevice(pNumPasses);
    }

    auto STDMETHODCALLTYPE SetPaletteEntries(UINT paletteNumber, const PALETTEENTRY* pEntries)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetPaletteEntries);
      return m_device->SetPaletteEntries(paletteNumber, pEntries);
    }

    auto STDMETHODCALLTYPE GetPaletteEntries(UINT paletteNumber, PALETTEENTRY* pEntries)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetPaletteEntries);
      return m_device->GetPaletteEntries(paletteNumber, pEntries);
    }

    auto STDMETHODCALLTYPE SetCurrentTexturePalette(UINT paletteNumber) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetCurrentTexturePalette);
      return m_device->SetCurrentTexturePalette(paletteNumber);
    }

    auto STDMETHODCALLTYPE GetCurrentTexturePalette(UINT* paletteNumber) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetCurrentTexturePalette);
      return m_device->GetCurrentTexturePalette(paletteNumber);
    }

    auto STDMETHODCALLTYPE SetScissorRect(const RECT* pRect) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetScissorRect);
      return m_device->SetScissorRect(pRect);
    }

    auto STDMETHODCALLTYPE GetScissorRect(RECT* pRect) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetScissorRect);
      return m_device->GetScissorRect(pRect);
    }

    auto STDMETHODCALLTYPE SetSoftwareVertexProcessing(BOOL bSoftware) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetSoftwareVertexProcessing);
      return m_device->SetSoftwareVertexProcessing(bSoftware);
    }

    auto STDMETHODCALLTYPE GetSoftwareVertexProcessing() -> BOOL override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetSoftwareVertexProcessing);
      return m_device->GetSoftwareVertexProcessing();
    }

    auto STDMETHODCALLTYPE SetNPatchMode(float nSegments) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetNPatchMode);
      return m_device->SetNPatchMode(nSegments);
    }

    auto STDMETHODCALLTYPE GetNPatchMode() -> float override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetNPatchMode);
      return m_device->GetNPatchMode();
    }

    auto STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE primitiveType,
                                         UINT             startVertex,
                                         UINT             primitiveCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kDrawPrimitive);
      return m_device->DrawPrimitive(primitiveType, startVertex, primitiveCount);
    }

    auto STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE type,
                                                INT              baseVertexIndex,
                                                UINT             minVertexIndex,
                                                UINT             numVertices,
                                                UINT             startIndex,
                                                UINT             primCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kDrawIndexedPrimitive);
      return m_device->DrawIndexedPrimitive(
        type, baseVertexIndex, minVertexIndex, numVertices, startIndex, primCount);
    }

    auto STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE primitiveType,
                                           UINT             primitiveCount,
                                           const void*      pVertexStreamZeroData,
                                           UINT vertexStreamZeroStride) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kDrawPrimitiveUP);
      return m_device->DrawPrimitiveUP(
        primitiveType, primitiveCount, pVertexStreamZeroData, vertexStreamZeroStride);
    }

    auto STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE primitiveType,
                                                  UINT             minVertexIndex,
                                                  UINT             numVertices,
                                                  UINT             primitiveCount,
                                                  const void*      pIndexData,
                                                  D3DFORMAT        indexDataFormat,
                                                  const void*      pVertexStreamZeroData,
                                                  UINT vertexStreamZeroStride) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kDrawIndexedPrimitiveUP);
      return m_device->DrawIndexedPrimitiveUP(primitiveType,
                                              minVertexIndex,
                                              numVertices,
                                              primitiveCount,
                                              pIndexData,
                                              indexDataFormat,
                                              pVertexStreamZeroData,
                                              vertexStreamZeroStride);
    }

    auto STDMETHODCALLTYPE ProcessVertices(UINT                         srcStartIndex,
                                           UINT                         destIndex,
                                           UINT                         vertexCount,
                                           IDirect3DVertexBuffer9*      pDestBuffer,
                                           IDirect3DVertexDeclaration9* pVertexDecl,
                                           DWORD                        flags) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kProcessVertices);
      return m_device->ProcessVertices(
        srcStartIndex, destIndex, vertexCount, pDestBuffer, pVertexDecl, flags);
    }

    auto STDMETHODCALLTYPE CreateVertexDeclaration(const D3DVERTEXELEMENT9*      pVertexElements,
                                                   IDirect3DVertexDeclaration9** ppDecl)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateVertexDeclaration);
      return m_device->CreateVertexDeclaration(pVertexElements, ppDecl);
    }

    auto STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9* pDecl)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetVertexDeclaration);
      return m_device->SetVertexDeclaration(pDecl);
    }

    auto STDMETHODCALLTYPE GetVertexDeclaration(IDirect3DVertexDeclaration9** ppDecl)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetVertexDeclaration);
      return m_device->GetVertexDeclaration(ppDecl);
    }

    auto STDMETHODCALLTYPE SetFVF(DWORD fvf) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetFVF);
      return m_device->SetFVF(fvf);
    }

    auto STDMETHODCALLTYPE GetFVF(DWORD* pFVF) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetFVF);
      return m_device->GetFVF(pFVF);
    }

    auto STDMETHODCALLTYPE CreateVertexShader(const DWORD*             pFunction,
                                              IDirect3DVertexShader9** ppShader)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateVertexShader);
      return m_device->CreateVertexShader(pFunction, ppShader);
    }

    auto STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9* pShader) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetVertexShader);
      return m_device->SetVertexShader(pShader);
    }

    auto STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9** ppShader) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetVertexShader);
      return m_device->GetVertexShader(ppShader);
    }

    auto STDMETHODCALLTYPE SetVertexShaderConstantF(UINT         startRegister,
                                                    const float* pConstantData,
                                                    UINT vector4fCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetVertexShaderConstantF);
      return m_device->SetVertexShaderConstantF(startRegister, pConstantData, vector4fCount);
    }

    auto STDMETHODCALLTYPE GetVertexShaderConstantF(UINT   startRegister,
                                                    float* pConstantData,
                                                    UINT   vector4fCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetVertexShaderConstantF);
      return m_device->GetVertexShaderConstantF(startRegister, pConstantData, vector4fCount);
    }

    auto STDMETHODCALLTYPE SetVertexShaderConstantI(UINT       startRegister,
                                                    const int* pConstantData,
                                                    UINT       vector4iCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetVertexShaderConstantI);
      return m_device->SetVertexShaderConstantI(startRegister, pConstantData, vector4iCount);
    }

    auto STDMETHODCALLTYPE GetVertexShaderConstantI(UINT startRegister,
                                                    int* pConstantData,
                                                    UINT vector4iCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetVertexShaderConstantI);
      return m_device->GetVertexShaderConstantI(startRegister, pConstantData, vector4iCount);
    }

    auto STDMETHODCALLTYPE SetVertexShaderConstantB(UINT        startRegister,
                                                    const BOOL* pConstantData,
                                                    UINT        boolCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetVertexShaderConstantB);
      return m_device->SetVertexShaderConstantB(startRegister, pConstantData, boolCount);
    }

    auto STDMETHODCALLTYPE GetVertexShaderConstantB(UINT  startRegister,
                                                    BOOL* pConstantData,
                                                    UINT  boolCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetVertexShaderConstantB);
      return m_device->GetVertexShaderConstantB(startRegister, pConstantData, boolCount);
    }

    auto STDMETHODCALLTYPE SetStreamSource(UINT                    streamNumber,
                                           IDirect3DVertexBuffer9* pStreamData,
                                           UINT                    offsetInBytes,
                                           UINT                    stride) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetStreamSource);
      return m_device->SetStreamSource(streamNumber, pStreamData, offsetInBytes, stride);
    }

    auto STDMETHODCALLTYPE GetStreamSource(UINT                     streamNumber,
                                           IDirect3DVertexBuffer9** ppStreamData,
                                           UINT*                    pOffsetInBytes,
                                           UINT*                    pStride) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetStreamSource);
      return m_device->GetStreamSource(streamNumber, ppStreamData, pOffsetInBytes, pStride);
    }

    auto STDMETHODCALLTYPE SetStreamSourceFreq(UINT streamNumber, UINT setting)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetStreamSourceFreq);
      return m_device->SetStreamSourceFreq(streamNumber, setting);
    }

    auto STDMETHODCALLTYPE GetStreamSourceFreq(UINT streamNumber, UINT* pSetting)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetStreamSourceFreq);
      return m_device->GetStreamSourceFreq(streamNumber, pSetting);
    }

    auto STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9* pIndexData) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetIndices);
      return m_device->SetIndices(pIndexData);
    }

    auto STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9** ppIndexData) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetIndices);
      return m_device->GetIndices(ppIndexData);
    }

    auto STDMETHODCALLTYPE CreatePixelShader(const DWORD*            pFunction,
                                             IDirect3DPixelShader9** ppShader) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreatePixelShader);
      return m_device->CreatePixelShader(pFunction, ppShader);
    }

    auto STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9* pShader) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetPixelShader);
      return m_device->SetPixelShader(pShader);
    }

    auto STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9** ppShader) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetPixelShader);
      return m_device->GetPixelShader(ppShader);
    }

    auto STDMETHODCALLTYPE SetPixelShaderConstantF(UINT         startRegister,
                                                   const float* pConstantData,
                                                   UINT         vector4fCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetPixelShaderConstantF);
      return m_device->SetPixelShaderConstantF(startRegister, pConstantData, vector4fCount);
    }

    auto STDMETHODCALLTYPE GetPixelShaderConstantF(UINT   startRegister,
                                                   float* pConstantData,
                                                   UINT   vector4fCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetPixelShaderConstantF);
      return m_device->GetPixelShaderConstantF(startRegister, pConstantData, vector4fCount);
    }

    auto STDMETHODCALLTYPE SetPixelShaderConstantI(UINT       startRegister,
                                                   const int* pConstantData,
                                                   UINT       vector4iCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetPixelShaderConstantI);
      return m_device->SetPixelShaderConstantI(startRegister, pConstantData, vector4iCount);
    }

    auto STDMETHODCALLTYPE GetPixelShaderConstantI(UINT startRegister,
                                                   int* pConstantData,
                                                   UINT vector4iCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetPixelShaderConstantI);
      return m_device->GetPixelShaderConstantI(startRegister, pConstantData, vector4iCount);
    }

    auto STDMETHODCALLTYPE SetPixelShaderConstantB(UINT        startRegister,
                                                   const BOOL* pConstantData,
                                                   UINT        boolCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetPixelShaderConstantB);
      return m_device->SetPixelShaderConstantB(startRegister, pConstantData, boolCount);
    }

    auto STDMETHODCALLTYPE GetPixelShaderConstantB(UINT  startRegister,
                                                   BOOL* pConstantData,
                                                   UINT  boolCount) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetPixelShaderConstantB);
      return m_device->GetPixelShaderConstantB(startRegister, pConstantData, boolCount);
    }

    auto STDMETHODCALLTYPE DrawRectPatch(UINT                     handle,
                                         const float*             pNumSegs,
                                         const D3DRECTPATCH_INFO* pRectPatchInfo)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kDrawRectPatch);
      return m_device->DrawRectPatch(handle, pNumSegs, pRectPatchInfo);
    }

    auto STDMETHODCALLTYPE DrawTriPatch(UINT                    handle,
                                        const float*            pNumSegs,
                                        const D3DTRIPATCH_INFO* pTriPatchInfo) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kDrawTriPatch);
      return m_device->DrawTriPatch(handle, pNumSegs, pTriPatchInfo);
    }

    auto STDMETHODCALLTYPE DeletePatch(UINT handle) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kDeletePatch);
      return m_device->DeletePatch(handle);
    }

    auto STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE type, IDirect3DQuery9** ppQuery)
      -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateQuery);
      return m_device->CreateQuery(type, ppQuery);
    }

    auto STDMETHODCALLTYPE SetConvolutionMonoKernel(UINT   width,
                                                    UINT   height,
                                                    float* rows,
                                                    float* columns) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetConvolutionMonoKernel);
      return m_device->SetConvolutionMonoKernel(width, height, rows, columns);
    }

    auto STDMETHODCALLTYPE ComposeRects(IDirect3DSurface9*      pSrc,
                                        IDirect3DSurface9*      pDst,
                                        IDirect3DVertexBuffer9* pSrcRectDescs,
                                        UINT                    numRects,
                                        IDirect3DVertexBuffer9* pDstRectDescs,
                                        D3DCOMPOSERECTSOP       operation,
                                        int                     xoffset,
                                        int                     yoffset) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kComposeRects);
      return m_device->ComposeRects(
        pSrc, pDst, pSrcRectDescs, numRects, pDstRectDescs, operation, xoffset, yoffset);
    }

    auto STDMETHODCALLTYPE PresentEx(const RECT*    pSourceRect,
                                     const RECT*    pDestRect,
                                     HWND           hDestWindowOverride,
                                     const RGNDATA* pDirtyRegion,
                                     DWORD          dwFlags) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kPresentEx);
      return m_device->PresentEx(
        pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, dwFlags);
    }

    auto STDMETHODCALLTYPE GetGPUThreadPriority(INT* pPriority) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetGPUThreadPriority);
      return m_device->GetGPUThreadPriority(pPriority);
    }

    auto STDMETHODCALLTYPE SetGPUThreadPriority(INT priority) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetGPUThreadPriority);
      return m_device->SetGPUThreadPriority(priority);
    }

    auto STDMETHODCALLTYPE WaitForVBlank(UINT iSwapChain) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kWaitForVBlank);
      return m_device->WaitForVBlank(iSwapChain);
    }

    auto STDMETHODCALLTYPE CheckResourceResidency(IDirect3DResource9** pResourceArray,
                                                  UINT32 numResources) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCheckResourceResidency);
      return m_device->CheckResourceResidency(pResourceArray, numResources);
    }

    auto STDMETHODCALLTYPE SetMaximumFrameLatency(UINT maxLatency) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kSetMaximumFrameLatency);
      return m_device->SetMaximumFrameLatency(maxLatency);
    }

    auto STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* pMaxLatency) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetMaximumFrameLatency);
      return m_device->GetMaximumFrameLatency(pMaxLatency);
    }

    auto STDMETHODCALLTYPE CheckDeviceState(HWND hDestinationWindow) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCheckDeviceState);
      return m_device->CheckDeviceState(hDestinationWindow);
    }

    auto STDMETHODCALLTYPE CreateRenderTargetEx(UINT                width,
                                                UINT                height,
                                                D3DFORMAT           format,
                                                D3DMULTISAMPLE_TYPE multiSample,
                                                DWORD               multisampleQuality,
                                                BOOL                lockable,
                                                IDirect3DSurface9** ppSurface,
                                                HANDLE*             pSharedHandle,
                                                DWORD               usage) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateRenderTargetEx);
      return m_device->CreateRenderTargetEx(width,
                                            height,
                                            format,
                                            multiSample,
                                            multisampleQuality,
                                            lockable,
                                            ppSurface,
                                            pSharedHandle,
                                            usage);
    }

    auto STDMETHODCALLTYPE CreateOffscreenPlainSurfaceEx(UINT                width,
                                                         UINT                height,
                                                         D3DFORMAT           format,
                                                         D3DPOOL             pool,
                                                         IDirect3DSurface9** ppSurface,
                                                         HANDLE*             pSharedHandle,
                                                         DWORD usage) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateOffscreenPlainSurfaceEx);
      return m_device->CreateOffscreenPlainSurfaceEx(
        width, height, format, pool, ppSurface, pSharedHandle, usage);
    }

    auto STDMETHODCALLTYPE CreateDepthStencilSurfaceEx(UINT                width,
                                                       UINT                height,
                                                       D3DFORMAT           format,
                                                       D3DMULTISAMPLE_TYPE multiSample,
                                                       DWORD               multisampleQuality,
                                                       BOOL                discard,
                                                       IDirect3DSurface9** ppSurface,
                                                       HANDLE*             pSharedHandle,
                                                       DWORD usage) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kCreateDepthStencilSurfaceEx);
      return m_device->CreateDepthStencilSurfaceEx(width,
                                                   height,
                                                   format,
                                                   multiSample,
                                                   multisampleQuality,
                                                   discard,
                                                   ppSurface,
                                                   pSharedHandle,
                                                   usage);
    }

    auto STDMETHODCALLTYPE ResetEx(D3DPRESENT_PARAMETERS* pPresentationParameters,
                                   D3DDISPLAYMODEEX* pFullscreenDisplayMode) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kResetEx);
      return m_device->ResetEx(pPresentationParameters, pFullscreenDisplayMode);
    }

    auto STDMETHODCALLTYPE GetDisplayModeEx(UINT                iSwapChain,
                                            D3DDISPLAYMODEEX*   pMode,
                                            D3DDISPLAYROTATION* pRotation) -> HRESULT override {
      const SwvkFrameCallTimer Timer(m_diagnostics, SwvkFrameCall::kGetDisplayModeEx);
      return m_device->GetDisplayModeEx(iSwapChain, pMode, pRotation);
    }

  private:
    D3D9DeviceEx*         m_device;
    SwvkFrameDiagnostics* m_diagnostics;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_TIMED_DEVICE_HXX
