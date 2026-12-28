/// @file fake_device.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Stand-in for the Direct3D 9 device in comparisons of the objects it creates
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TOOLS_PORT_D3D9_DIFF_FAKE_DEVICE_HXX
#define SWVK_TOOLS_PORT_D3D9_DIFF_FAKE_DEVICE_HXX

#include <core/config>

#include <com/include.hxx>
#include <com/object.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief A device that can only be referenced
///
/// Takes the place of the real class, so a program that includes this must not link device.cxx.
/// Every other method does nothing and reports a failure.
class D3D9DeviceEx final : public ComObjectClamp<IDirect3DDevice9Ex> {

  public:
    [[nodiscard]] auto     publicRefCount() const noexcept -> uint32t { return this->refCount(); }

    auto STDMETHODCALLTYPE QueryInterface(REFIID /*riid*/, void** ppvObject /*value*/)
      -> HRESULT override {
      initReturnPtr(ppvObject);
      return E_NOINTERFACE;
    }

    auto STDMETHODCALLTYPE TestCooperativeLevel() -> HRESULT override { return E_NOTIMPL; }
    auto STDMETHODCALLTYPE GetAvailableTextureMem() -> UINT override { return 0U; }
    auto STDMETHODCALLTYPE EvictManagedResources() -> HRESULT override { return E_NOTIMPL; }
    auto STDMETHODCALLTYPE GetDirect3D(IDirect3D9** /*ppD3D9*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9* /*pCaps*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetDisplayMode(UINT /*iSwapChain*/, D3DDISPLAYMODE* /*pMode*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* /*pParameters*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetCursorProperties(UINT /*XHotSpot*/,
                                               UINT /*YHotSpot*/,
                                               IDirect3DSurface9* /*pCursorBitmap*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE SetCursorPosition(int /*X*/, int /*Y*/, DWORD /*Flags*/) override {}
    auto STDMETHODCALLTYPE ShowCursor(BOOL /*bShow*/) -> BOOL override { return FALSE; }
    auto STDMETHODCALLTYPE CreateAdditionalSwapChain(
      D3DPRESENT_PARAMETERS* /*pPresentationParameters*/, IDirect3DSwapChain9** /*pSwapChain*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetSwapChain(UINT /*iSwapChain*/, IDirect3DSwapChain9** /*pSwapChain*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetNumberOfSwapChains() -> UINT override { return 0U; }
    auto STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* /*pPresentationParameters*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE Present(const RECT* /*pSourceRect*/,
                                   const RECT* /*pDestRect*/,
                                   HWND /*hDestWindowOverride*/,
                                   const RGNDATA* /*pDirtyRegion*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetBackBuffer(UINT /*iSwapChain*/,
                                         UINT /*iBackBuffer*/,
                                         D3DBACKBUFFER_TYPE /*Type*/,
                                         IDirect3DSurface9** /*ppBackBuffer*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetRasterStatus(UINT /*iSwapChain*/, D3DRASTER_STATUS* /*pRasterStatus*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetDialogBoxMode(BOOL /*bEnableDialogs*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE SetGammaRamp(UINT /*iSwapChain*/,
                                        DWORD /*Flags*/,
                                        const D3DGAMMARAMP* /*pRamp*/) override {}
    void STDMETHODCALLTYPE GetGammaRamp(UINT /*iSwapChain*/, D3DGAMMARAMP* /*pRamp*/) override {}
    auto STDMETHODCALLTYPE CreateTexture(UINT /*Width*/,
                                         UINT /*Height*/,
                                         UINT /*Levels*/,
                                         DWORD /*Usage*/,
                                         D3DFORMAT /*Format*/,
                                         D3DPOOL /*Pool*/,
                                         IDirect3DTexture9** /*ppTexture*/,
                                         HANDLE* /*pSharedHandle*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateVolumeTexture(UINT /*Width*/,
                                               UINT /*Height*/,
                                               UINT /*Depth*/,
                                               UINT /*Levels*/,
                                               DWORD /*Usage*/,
                                               D3DFORMAT /*Format*/,
                                               D3DPOOL /*Pool*/,
                                               IDirect3DVolumeTexture9** /*ppVolumeTexture*/,
                                               HANDLE* /*pSharedHandle*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateCubeTexture(UINT /*EdgeLength*/,
                                             UINT /*Levels*/,
                                             DWORD /*Usage*/,
                                             D3DFORMAT /*Format*/,
                                             D3DPOOL /*Pool*/,
                                             IDirect3DCubeTexture9** /*ppCubeTexture*/,
                                             HANDLE* /*pSharedHandle*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateVertexBuffer(UINT /*Length*/,
                                              DWORD /*Usage*/,
                                              DWORD /*FVF*/,
                                              D3DPOOL /*Pool*/,
                                              IDirect3DVertexBuffer9** /*ppVertexBuffer*/,
                                              HANDLE* /*pSharedHandle*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateIndexBuffer(UINT /*Length*/,
                                             DWORD /*Usage*/,
                                             D3DFORMAT /*Format*/,
                                             D3DPOOL /*Pool*/,
                                             IDirect3DIndexBuffer9** /*ppIndexBuffer*/,
                                             HANDLE* /*pSharedHandle*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateRenderTarget(UINT /*Width*/,
                                              UINT /*Height*/,
                                              D3DFORMAT /*Format*/,
                                              D3DMULTISAMPLE_TYPE /*MultiSample*/,
                                              DWORD /*MultisampleQuality*/,
                                              BOOL /*Lockable*/,
                                              IDirect3DSurface9** /*ppSurface*/,
                                              HANDLE* /*pSharedHandle*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateDepthStencilSurface(UINT /*Width*/,
                                                     UINT /*Height*/,
                                                     D3DFORMAT /*Format*/,
                                                     D3DMULTISAMPLE_TYPE /*MultiSample*/,
                                                     DWORD /*MultisampleQuality*/,
                                                     BOOL /*Discard*/,
                                                     IDirect3DSurface9** /*ppSurface*/,
                                                     HANDLE* /*pSharedHandle*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* /*pSourceSurface*/,
                                         const RECT* /*pSourceRect*/,
                                         IDirect3DSurface9* /*pDestinationSurface*/,
                                         const POINT* /*pDestPoint*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9* /*pSourceTexture*/,
                                         IDirect3DBaseTexture9* /*pDestinationTexture*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9* /*pRenderTarget*/,
                                               IDirect3DSurface9* /*pDestSurface*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetFrontBufferData(UINT /*iSwapChain*/,
                                              IDirect3DSurface9* /*pDestSurface*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE StretchRect(IDirect3DSurface9* /*pSourceSurface*/,
                                       const RECT* /*pSourceRect*/,
                                       IDirect3DSurface9* /*pDestSurface*/,
                                       const RECT* /*pDestRect*/,
                                       D3DTEXTUREFILTERTYPE /*Filter*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* /*pSurface*/,
                                     const RECT* /*pRect*/,
                                     D3DCOLOR /*color*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT /*Width*/,
                                                       UINT /*Height*/,
                                                       D3DFORMAT /*Format*/,
                                                       D3DPOOL /*Pool*/,
                                                       IDirect3DSurface9** /*ppSurface*/,
                                                       HANDLE* /*pSharedHandle*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetRenderTarget(DWORD /*RenderTargetIndex*/,
                                           IDirect3DSurface9* /*pRenderTarget*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetRenderTarget(DWORD /*RenderTargetIndex*/,
                                           IDirect3DSurface9** /*ppRenderTarget*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9* /*pNewZStencil*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9** /*ppZStencilSurface*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE BeginScene() -> HRESULT override { return E_NOTIMPL; }
    auto STDMETHODCALLTYPE EndScene() -> HRESULT override { return E_NOTIMPL; }
    auto STDMETHODCALLTYPE Clear(DWORD /*Count*/,
                                 const D3DRECT* /*pRects*/,
                                 DWORD /*Flags*/,
                                 D3DCOLOR /*Color*/,
                                 float /*Z*/,
                                 DWORD /*Stencil*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE /*State*/,
                                        const D3DMATRIX* /*pMatrix*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE /*State*/, D3DMATRIX* /*pMatrix*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE /*type*/,
                                             const D3DMATRIX* /*value*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9* /*pViewport*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* /*pViewport*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL9* /*pMaterial*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9* /*pMaterial*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetLight(DWORD /*Index*/, const D3DLIGHT9* /*value*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetLight(DWORD /*Index*/, D3DLIGHT9* /*value*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE LightEnable(DWORD /*Index*/, BOOL /*Enable*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetLightEnable(DWORD /*Index*/, BOOL* /*pEnable*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetClipPlane(DWORD /*Index*/, const float* /*pPlane*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetClipPlane(DWORD /*Index*/, float* /*pPlane*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE /*State*/, DWORD /*Value*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE /*State*/, DWORD* /*pValue*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE /*Type*/,
                                            IDirect3DStateBlock9** /*ppSB*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE BeginStateBlock() -> HRESULT override { return E_NOTIMPL; }
    auto STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9** /*ppSB*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9* /*pClipStatus*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9* /*pClipStatus*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetTexture(DWORD /*Stage*/, IDirect3DBaseTexture9** /*ppTexture*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetTexture(DWORD /*Stage*/, IDirect3DBaseTexture9* /*pTexture*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetTextureStageState(DWORD /*Stage*/,
                                                D3DTEXTURESTAGESTATETYPE /*Type*/,
                                                DWORD* /*pValue*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetTextureStageState(DWORD /*Stage*/,
                                                D3DTEXTURESTAGESTATETYPE /*Type*/,
                                                DWORD /*Value*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetSamplerState(DWORD /*Sampler*/,
                                           D3DSAMPLERSTATETYPE /*Type*/,
                                           DWORD* /*pValue*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetSamplerState(DWORD /*Sampler*/,
                                           D3DSAMPLERSTATETYPE /*Type*/,
                                           DWORD /*Value*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE ValidateDevice(DWORD* /*pNumPasses*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetPaletteEntries(UINT /*PaletteNumber*/,
                                             const PALETTEENTRY* /*pEntries*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetPaletteEntries(UINT /*PaletteNumber*/, PALETTEENTRY* /*pEntries*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetCurrentTexturePalette(UINT /*PaletteNumber*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetCurrentTexturePalette(UINT* /*PaletteNumber*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetScissorRect(const RECT* /*pRect*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetScissorRect(RECT* /*pRect*/) -> HRESULT override { return E_NOTIMPL; }
    auto STDMETHODCALLTYPE SetSoftwareVertexProcessing(BOOL /*bSoftware*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetSoftwareVertexProcessing() -> BOOL override { return FALSE; }
    auto STDMETHODCALLTYPE SetNPatchMode(float /*nSegments*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetNPatchMode() -> float override { return 0.0F; }
    auto STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE /*PrimitiveType*/,
                                         UINT /*StartVertex*/,
                                         UINT /*PrimitiveCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE /*type*/,
                                                INT /*BaseVertexIndex*/,
                                                UINT /*MinVertexIndex*/,
                                                UINT /*NumVertices*/,
                                                UINT /*startIndex*/,
                                                UINT /*primCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE /*PrimitiveType*/,
                                           UINT /*PrimitiveCount*/,
                                           const void* /*pVertexStreamZeroData*/,
                                           UINT /*VertexStreamZeroStride*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE /*PrimitiveType*/,
                                                  UINT /*MinVertexIndex*/,
                                                  UINT /*NumVertices*/,
                                                  UINT /*PrimitiveCount*/,
                                                  const void* /*pIndexData*/,
                                                  D3DFORMAT /*IndexDataFormat*/,
                                                  const void* /*pVertexStreamZeroData*/,
                                                  UINT /*VertexStreamZeroStride*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE ProcessVertices(UINT /*SrcStartIndex*/,
                                           UINT /*DestIndex*/,
                                           UINT /*VertexCount*/,
                                           IDirect3DVertexBuffer9* /*pDestBuffer*/,
                                           IDirect3DVertexDeclaration9* /*pVertexDecl*/,
                                           DWORD /*Flags*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateVertexDeclaration(const D3DVERTEXELEMENT9* /*pVertexElements*/,
                                                   IDirect3DVertexDeclaration9** /*ppDecl*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9* /*pDecl*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetVertexDeclaration(IDirect3DVertexDeclaration9** /*ppDecl*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetFVF(DWORD /*FVF*/) -> HRESULT override { return E_NOTIMPL; }
    auto STDMETHODCALLTYPE GetFVF(DWORD* /*pFVF*/) -> HRESULT override { return E_NOTIMPL; }
    auto STDMETHODCALLTYPE CreateVertexShader(const DWORD* /*pFunction*/,
                                              IDirect3DVertexShader9** /*ppShader*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9* /*pShader*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9** /*ppShader*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetVertexShaderConstantF(UINT /*StartRegister*/,
                                                    const float* /*pConstantData*/,
                                                    UINT /*Vector4fCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetVertexShaderConstantF(UINT /*StartRegister*/,
                                                    float* /*pConstantData*/,
                                                    UINT /*Vector4fCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetVertexShaderConstantI(UINT /*StartRegister*/,
                                                    const int* /*pConstantData*/,
                                                    UINT /*Vector4iCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetVertexShaderConstantI(UINT /*StartRegister*/,
                                                    int* /*pConstantData*/,
                                                    UINT /*Vector4iCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetVertexShaderConstantB(UINT /*StartRegister*/,
                                                    const BOOL* /*pConstantData*/,
                                                    UINT /*BoolCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetVertexShaderConstantB(UINT /*StartRegister*/,
                                                    BOOL* /*pConstantData*/,
                                                    UINT /*BoolCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetStreamSource(UINT /*StreamNumber*/,
                                           IDirect3DVertexBuffer9* /*pStreamData*/,
                                           UINT /*OffsetInBytes*/,
                                           UINT /*Stride*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetStreamSource(UINT /*StreamNumber*/,
                                           IDirect3DVertexBuffer9** /*ppStreamData*/,
                                           UINT* /*pOffsetInBytes*/,
                                           UINT* /*pStride*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetStreamSourceFreq(UINT /*StreamNumber*/, UINT /*Setting*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetStreamSourceFreq(UINT /*StreamNumber*/, UINT* /*pSetting*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9* /*pIndexData*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9** /*ppIndexData*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreatePixelShader(const DWORD* /*pFunction*/,
                                             IDirect3DPixelShader9** /*ppShader*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9* /*pShader*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9** /*ppShader*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetPixelShaderConstantF(UINT /*StartRegister*/,
                                                   const float* /*pConstantData*/,
                                                   UINT /*Vector4fCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetPixelShaderConstantF(UINT /*StartRegister*/,
                                                   float* /*pConstantData*/,
                                                   UINT /*Vector4fCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetPixelShaderConstantI(UINT /*StartRegister*/,
                                                   const int* /*pConstantData*/,
                                                   UINT /*Vector4iCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetPixelShaderConstantI(UINT /*StartRegister*/,
                                                   int* /*pConstantData*/,
                                                   UINT /*Vector4iCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetPixelShaderConstantB(UINT /*StartRegister*/,
                                                   const BOOL* /*pConstantData*/,
                                                   UINT /*BoolCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetPixelShaderConstantB(UINT /*StartRegister*/,
                                                   BOOL* /*pConstantData*/,
                                                   UINT /*BoolCount*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE DrawRectPatch(UINT /*Handle*/,
                                         const float* /*pNumSegs*/,
                                         const D3DRECTPATCH_INFO* /*pRectPatchInfo*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE DrawTriPatch(UINT /*Handle*/,
                                        const float* /*pNumSegs*/,
                                        const D3DTRIPATCH_INFO* /*pTriPatchInfo*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE DeletePatch(UINT /*Handle*/) -> HRESULT override { return E_NOTIMPL; }
    auto STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE /*Type*/, IDirect3DQuery9** /*ppQuery*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetConvolutionMonoKernel(UINT /*width*/,
                                                    UINT /*height*/,
                                                    float* /*rows*/,
                                                    float* /*columns*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE ComposeRects(IDirect3DSurface9* /*pSrc*/,
                                        IDirect3DSurface9* /*pDst*/,
                                        IDirect3DVertexBuffer9* /*pSrcRectDescs*/,
                                        UINT /*NumRects*/,
                                        IDirect3DVertexBuffer9* /*pDstRectDescs*/,
                                        D3DCOMPOSERECTSOP /*Operation*/,
                                        int /*Xoffset*/,
                                        int /*Yoffset*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE PresentEx(const RECT* /*pSourceRect*/,
                                     const RECT* /*pDestRect*/,
                                     HWND /*hDestWindowOverride*/,
                                     const RGNDATA* /*pDirtyRegion*/,
                                     DWORD /*dwFlags*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetGPUThreadPriority(INT* /*pPriority*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetGPUThreadPriority(INT /*Priority*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE WaitForVBlank(UINT /*iSwapChain*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CheckResourceResidency(IDirect3DResource9** /*pResourceArray*/,
                                                  UINT32 /*NumResources*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE SetMaximumFrameLatency(UINT /*MaxLatency*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* /*pMaxLatency*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CheckDeviceState(HWND /*hDestinationWindow*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateRenderTargetEx(UINT /*Width*/,
                                                UINT /*Height*/,
                                                D3DFORMAT /*Format*/,
                                                D3DMULTISAMPLE_TYPE /*MultiSample*/,
                                                DWORD /*MultisampleQuality*/,
                                                BOOL /*Lockable*/,
                                                IDirect3DSurface9** /*ppSurface*/,
                                                HANDLE* /*pSharedHandle*/,
                                                DWORD /*Usage*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateOffscreenPlainSurfaceEx(UINT /*Width*/,
                                                         UINT /*Height*/,
                                                         D3DFORMAT /*Format*/,
                                                         D3DPOOL /*Pool*/,
                                                         IDirect3DSurface9** /*ppSurface*/,
                                                         HANDLE* /*pSharedHandle*/,
                                                         DWORD /*Usage*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE CreateDepthStencilSurfaceEx(UINT /*Width*/,
                                                       UINT /*Height*/,
                                                       D3DFORMAT /*Format*/,
                                                       D3DMULTISAMPLE_TYPE /*MultiSample*/,
                                                       DWORD /*MultisampleQuality*/,
                                                       BOOL /*Discard*/,
                                                       IDirect3DSurface9** /*ppSurface*/,
                                                       HANDLE* /*pSharedHandle*/,
                                                       DWORD /*Usage*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE ResetEx(D3DPRESENT_PARAMETERS* /*pPresentationParameters*/,
                                   D3DDISPLAYMODEEX* /*pFullscreenDisplayMode*/)
      -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE GetDisplayModeEx(UINT /*iSwapChain*/,
                                            D3DDISPLAYMODEEX* /*pMode*/,
                                            D3DDISPLAYROTATION* /*pRotation*/) -> HRESULT override {
      return E_NOTIMPL;
    }
};

inline auto getDeviceInterface(D3D9DeviceEx* device) noexcept -> IDirect3DDevice9Ex* {
  return device;
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TOOLS_PORT_D3D9_DIFF_FAKE_DEVICE_HXX
