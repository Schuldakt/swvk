/// @file device.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The Direct3D 9 device
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_DEVICE_HXX
#define SWVK_D3D9_DEVICE_HXX

#include <core/config>
#include <core/flags>

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/object.hxx>
#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/constant_buffer.hxx>
#include <d3d9/constant_copy.hxx>
#include <d3d9/constant_set.hxx>
#include <d3d9/cursor.hxx>
#include <d3d9/device_child.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_jitter.hxx>
#include <d3d9/fixed_function.hxx>
#include <d3d9/fixed_function_state.hxx>
#include <d3d9/format_helpers.hxx>
#include <d3d9/include.hxx>
#include <d3d9/initializer.hxx>
#include <d3d9/input_layout.hxx>
#include <d3d9/options.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/shader_converter.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/spec_data.hxx>
#include <d3d9/state.hxx>
#include <d3d9/stateblock.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/swapchain.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/frame_calls.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/staging.hxx>
#include <sync/scoped.hxx>
#include <sync/signal.hxx>
#include <util/flush.hxx>
#include <vulkan/loader.hxx>

// This header grows with the port: it includes the header of everything the device creates, so
// those headers must not include this one. They forward-declare D3D9DeviceEx, and their source
// files include this header. The rules for adding to it are in docs/D3D9_HANDOFF.md, "The device".

DAKTLIB_BEGIN_NAMESPACE_SWVK

class D3D9Query;
class D3D9TimedDevice;
class D3D9UserDefinedAnnotation;

/// @brief Whether the application can use the device
enum class D3D9DeviceLostState : uint8t {
  kOk       = 0U,
  kLost     = 1U,
  kNotReset = 2U,
};

/// @brief Part of a buffer that the CPU writes to
struct D3D9BufferSlice {
    SwvkBufferSlice slice;
    void*           mapPtr = nullptr;
};

/// @brief Kind of the last command in the current CS chunk, if it has data that can grow
enum class D3D9CmdType : uint8t {
  kNone,
  kDraw,
  kDrawIndexed,
};

/// @brief The parts of a buffer for @c DrawPrimitiveUP that a draw reads instead of its streams
struct D3D9PerDrawUpload {
    /// Whether the streams were replaced
    bool vertices = false;
    /// Whether the index buffer was replaced
    bool indices  = false;
};

/// @brief What the parameters of an indexed or a plain draw have in common
///
/// Changes if the draw reads a copy of its vertices or indices.
struct D3D9DrawRange {
    uint32t firstVertex = 0U;
    uint32t vertexCount = 0U;
    uint32t firstIndex  = 0U;
    /// 0 for a draw without indices
    uint32t indexCount  = 0U;
    int32t  baseVertex  = 0;
};

/// @brief What has changed since the last draw
///
/// docs/D3D9_HANDOFF.md, "Dirty flags", says what a draw has to do for each.
enum class D3D9DeviceDirtyFlag : uint32t {
  kFramebuffer           = 1U << 0U,
  kClipPlanes            = 1U << 1U,
  kDepthStencilState     = 1U << 2U,
  kBlendState            = 1U << 3U,
  kRasterizerState       = 1U << 4U,
  kDepthBias             = 1U << 5U,
  kAlphaTestState        = 1U << 6U,
  kInputLayout           = 1U << 7U,
  kViewportScissor       = 1U << 8U,
  kMultiSampleState      = 1U << 9U,
  kVertexBuffers         = 1U << 10U,
  kIndexBuffer           = 1U << 11U,
  kFog                   = 1U << 12U,
  kFfVertexData          = 1U << 13U,
  kFfVertexBlend         = 1U << 14U,
  kFfVertexShader        = 1U << 15U,
  kFfPixelShader         = 1U << 16U,
  kFfViewport            = 1U << 17U,
  kFfPixelData           = 1U << 18U,
  kSharedPixelShaderData = 1U << 19U,
  kDepthBounds           = 1U << 20U,
  kPointScale            = 1U << 21U,

  kPushDataShared        = 1U << 22U,
  kPushDataVs            = 1U << 23U,
  kPushDataFfvs          = 1U << 24U,
  kPushDataFfps          = 1U << 25U,

  kSpecializationEntries = 1U << 26U,

  /// Not state of the backend: draws may set other stencil bits than before
  kStencilBits           = 1U << 27U,
};

using D3D9DeviceDirtyFlags = dakt::Flags<D3D9DeviceDirtyFlag>;

/// @brief What the device has to know about the textures at every draw
///
/// Pixel shaders can access 16 textures/samplers. Then there's 1 dmap texture/sampler. Vertex
/// shaders can use 4 textures/samplers. So unless otherwise noted most bitmasks use 21 bits and
/// each bit is one texture/sampler slot. See @ref remapSamplerState, @ref isPsSampler and
/// @ref isVsSampler.
struct D3D9TextureSlotTracking {
    /// Whether the format of the texture currently bound to each slot is a format that gets fetched
    /// in comparison mode
    uint32t depth                = 0U;

    /// If a depth texture format isn't supported, we fall back to D32F. We'll need to clamp the
    /// reference value if the original format was an unorm format. This tracks the texture/sampler
    /// slots for which this kind of adjusting needs to be done.
    uint32t drefClamp            = 0U;

    /// Used to store the type of each bound pixel shader texture. This is used to generate fixed
    /// function shader code and for PS 1.1 shaders which do not provide this information in the
    /// shader bytecode. There's 3 texture types, so every slot uses 2 bits.
    uint32t textureType          = 0U;

    /// Whether projected texture lookup is enabled for each texture/sampler slot. This is only used
    /// for generating fixed function shaders.
    uint32t projected            = 0U;

    /// Whether sampler slots whose state has been changed and bindings in the backend need to be
    /// updated
    uint32t samplerStateDirty    = 0U;

    /// Whether Fetch 4 is enabled for a sampler slot. This just means the application enabled it
    /// using the sampler state. It does not mean Fetch 4 is actually active, as that depends on
    /// other factors such as the sampling mode and the texture format.
    uint32t fetch4SamplerState   = 0U;

    /// Whether Fetch 4 is active
    uint32t fetch4               = 0U;

    /// Whether the texture bound to a slot has been changed and bindings in the backend need to be
    /// updated
    uint32t textureDirty         = 0U;

    /// Whether the texture bound to a slot has D3DUSAGE_RENDERTARGET
    uint32t rtUsage              = 0U;

    /// Whether the texture bound to a slot has D3DUSAGE_DEPTHSTENCIL
    uint32t dsUsage              = 0U;

    /// Whether the texture bound to a slot is also bound as a render target and the render target
    /// is actually used for writing
    uint32t unresolvableHazardRt = 0U;

    /// Whether the texture bound to a slot is also bound as the depth stencil surface and depth
    /// stencil surface is actually used for depth testing
    uint32t unresolvableHazardDs = 0U;

    /// Whether the texture bound to a slot is also bound as a render target
    uint32t hazardRt             = 0U;

    /// Whether the texture bound to a slot is also bound as the depth stencil view
    uint32t hazardDs             = 0U;

    /// Whether there's a texture bound to a slot
    uint32t bound                = 0U;

    /// Whether there's a texture bound to a slot that needs to be uploaded at draw time
    uint32t needsUpload          = 0U;

    /// Whether there's a texture bound to a slot that needs to have its mip maps generated
    uint32t needsMipGen          = 0U;

    /// Texture stages used by fixed-function pixel shader
    uint32t ffpsTextures         = 0U;

    /// Whether the last draw that read a slot took the level of detail from the shader. Only up to
    /// date while samplers have a bias for DLAA, which these slots do not get.
    uint32t explicitLod          = 0U;
};

/// @brief What the device has to know about the render targets at every draw
///
/// D3D9 allows rendering to 4 render targets at the same time. So all RT bit masks only use the
/// first 4 bits.
struct D3D9RtSlotTracking {
    /// Whether a render target is a texture rather than just a surface. Textures can be bound for
    /// sampling so there can be a feedback loop if this RT is also bound for sampling.
    uint8t canBeSampled    = 0U;

    /// Whether the alpha channel of the format of this RT needs to be manually handled as part of
    /// the blend state
    uint8t hasAlphaSwizzle = 0U;
};

/// @brief What the device has to know about the streams at every draw
///
/// Direct3D 9 has 16 streams. Each has one bit in every mask.
struct D3D9VbSlotTracking {
    /// Whether there's a vertex buffer bound to the slot
    uint16t bound         = 0U;

    /// Whether the vertex buffer at each slot needs to be uploaded at draw time
    uint16t needsUpload   = 0U;

    /// Whether the vertex buffer for each slot gets copied at draw time to act like DrawUP
    uint16t uploadPerDraw = 0U;

    /// Whether instancing is enabled for each slot
    uint16t instanced     = 0U;

    /// @brief Marks every slot that a buffer is bound to for an upload
    /// @param bindings The buffers of all slots
    /// @param buffer The buffer that was changed
    void markNeedsUpload(dakt::span<const D3D9VertexBufferBinding, caps::kMaxStreams> bindings,
                         const D3D9CommonBuffer& buffer) noexcept;
};

/// @brief Device
///
/// Records what the application does into the command stream, whose thread translates it with the
/// context of the backend.
class D3D9DeviceEx final : public ComObjectClamp<IDirect3DDevice9Ex> {
    friend class D3D9ConstantBuffer;
    friend class D3D9SwapChainEx;
    friend class D3D9UserDefinedAnnotation;

  public:
    /// @param adapter The adapter, which has to outlive the device
    /// @param deviceType Device type, only reported back to the application
    /// @param focusWindow Focus window, may be null
    /// @param behaviorFlags The @c D3DCREATE flags
    /// @param device The device of the backend
    /// @param ngxApi NVIDIA's runtime for DLAA, or what a test has instead. Only used with the
    /// option.
    D3D9DeviceEx(D3D9Adapter&                 adapter,
                 D3DDEVTYPE                   deviceType,
                 HWND                         focusWindow,
                 DWORD                        behaviorFlags,
                 Rc<SwvkDevice>               device,
                 dakt::unique_ptr<SwvkNgxApi> ngxApi = createNgxApi());

    /// @brief Creates the device of an interface, which it keeps alive
    ///
    /// The only constructor that changes the floating point unit, unless @c D3DCREATE_FPU_PRESERVE
    /// is set. Call @ref initialReset next.
    /// @param parent The interface that the adapter belongs to
    D3D9DeviceEx(IDirect3D9Ex&                parent,
                 D3D9Adapter&                 adapter,
                 D3DDEVTYPE                   deviceType,
                 HWND                         focusWindow,
                 DWORD                        behaviorFlags,
                 Rc<SwvkDevice>               device,
                 dakt::unique_ptr<SwvkNgxApi> ngxApi = createNgxApi());

    /// @brief Submits everything that was recorded and waits for the GPU
    ~D3D9DeviceEx() override;

    D3D9DeviceEx(const D3D9DeviceEx&)                    = delete;
    D3D9DeviceEx(D3D9DeviceEx&&)                         = delete;
    auto operator=(const D3D9DeviceEx&) -> D3D9DeviceEx& = delete;
    auto operator=(D3D9DeviceEx&&) -> D3D9DeviceEx&      = delete;

    // The interface. Methods that are not ported yet are in device_unported.cxx and throw.

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;
    auto STDMETHODCALLTYPE TestCooperativeLevel() -> HRESULT override;
    auto STDMETHODCALLTYPE GetAvailableTextureMem() -> UINT override;
    auto STDMETHODCALLTYPE EvictManagedResources() -> HRESULT override;
    auto STDMETHODCALLTYPE GetDirect3D(IDirect3D9** ppD3D9) -> HRESULT override;
    auto STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9* pCaps) -> HRESULT override;
    auto STDMETHODCALLTYPE GetDisplayMode(UINT iSwapChain, D3DDISPLAYMODE* pMode)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* pParameters)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetCursorProperties(UINT               xHotSpot,
                                               UINT               yHotSpot,
                                               IDirect3DSurface9* pCursorBitmap)
      -> HRESULT override;
    void STDMETHODCALLTYPE SetCursorPosition(int x, int y, DWORD flags) override;
    auto STDMETHODCALLTYPE ShowCursor(BOOL bShow) -> BOOL override;
    auto STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pPresentationParameters,
                                                     IDirect3DSwapChain9**  pSwapChain)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetSwapChain(UINT iSwapChain, IDirect3DSwapChain9** pSwapChain)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetNumberOfSwapChains() -> UINT override;
    auto STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* pPresentationParameters)
      -> HRESULT override;
    auto STDMETHODCALLTYPE Present(const RECT*    pSourceRect,
                                   const RECT*    pDestRect,
                                   HWND           hDestWindowOverride,
                                   const RGNDATA* pDirtyRegion) -> HRESULT override;
    auto STDMETHODCALLTYPE GetBackBuffer(UINT                iSwapChain,
                                         UINT                iBackBuffer,
                                         D3DBACKBUFFER_TYPE  type,
                                         IDirect3DSurface9** ppBackBuffer) -> HRESULT override;
    auto STDMETHODCALLTYPE GetRasterStatus(UINT iSwapChain, D3DRASTER_STATUS* pRasterStatus)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetDialogBoxMode(BOOL bEnableDialogs) -> HRESULT override;
    void STDMETHODCALLTYPE SetGammaRamp(UINT                iSwapChain,
                                        DWORD               flags,
                                        const D3DGAMMARAMP* pRamp) override;
    void STDMETHODCALLTYPE GetGammaRamp(UINT iSwapChain, D3DGAMMARAMP* pRamp) override;
    auto STDMETHODCALLTYPE CreateTexture(UINT                width,
                                         UINT                height,
                                         UINT                levels,
                                         DWORD               usage,
                                         D3DFORMAT           format,
                                         D3DPOOL             pool,
                                         IDirect3DTexture9** ppTexture,
                                         HANDLE*             pSharedHandle) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateVolumeTexture(UINT                      width,
                                               UINT                      height,
                                               UINT                      depth,
                                               UINT                      levels,
                                               DWORD                     usage,
                                               D3DFORMAT                 format,
                                               D3DPOOL                   pool,
                                               IDirect3DVolumeTexture9** ppVolumeTexture,
                                               HANDLE* pSharedHandle) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateCubeTexture(UINT                    edgeLength,
                                             UINT                    levels,
                                             DWORD                   usage,
                                             D3DFORMAT               format,
                                             D3DPOOL                 pool,
                                             IDirect3DCubeTexture9** ppCubeTexture,
                                             HANDLE* pSharedHandle) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateVertexBuffer(UINT                     length,
                                              DWORD                    usage,
                                              DWORD                    fvf,
                                              D3DPOOL                  pool,
                                              IDirect3DVertexBuffer9** ppVertexBuffer,
                                              HANDLE* pSharedHandle) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateIndexBuffer(UINT                    length,
                                             DWORD                   usage,
                                             D3DFORMAT               format,
                                             D3DPOOL                 pool,
                                             IDirect3DIndexBuffer9** ppIndexBuffer,
                                             HANDLE* pSharedHandle) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateRenderTarget(UINT                width,
                                              UINT                height,
                                              D3DFORMAT           format,
                                              D3DMULTISAMPLE_TYPE multiSample,
                                              DWORD               multisampleQuality,
                                              BOOL                lockable,
                                              IDirect3DSurface9** ppSurface,
                                              HANDLE* pSharedHandle) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateDepthStencilSurface(UINT                width,
                                                     UINT                height,
                                                     D3DFORMAT           format,
                                                     D3DMULTISAMPLE_TYPE multiSample,
                                                     DWORD               multisampleQuality,
                                                     BOOL                discard,
                                                     IDirect3DSurface9** ppSurface,
                                                     HANDLE* pSharedHandle) -> HRESULT override;
    auto STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* pSourceSurface,
                                         const RECT*        pSourceRect,
                                         IDirect3DSurface9* pDestinationSurface,
                                         const POINT*       pDestPoint) -> HRESULT override;
    auto STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9* pSourceTexture,
                                         IDirect3DBaseTexture9* pDestinationTexture)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9* pRenderTarget,
                                               IDirect3DSurface9* pDestSurface) -> HRESULT override;
    auto STDMETHODCALLTYPE GetFrontBufferData(UINT iSwapChain, IDirect3DSurface9* pDestSurface)
      -> HRESULT override;
    auto STDMETHODCALLTYPE StretchRect(IDirect3DSurface9*   pSourceSurface,
                                       const RECT*          pSourceRect,
                                       IDirect3DSurface9*   pDestSurface,
                                       const RECT*          pDestRect,
                                       D3DTEXTUREFILTERTYPE filter) -> HRESULT override;
    auto STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* pSurface, const RECT* pRect, D3DCOLOR color)
      -> HRESULT override;
    auto STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT                width,
                                                       UINT                height,
                                                       D3DFORMAT           format,
                                                       D3DPOOL             pool,
                                                       IDirect3DSurface9** ppSurface,
                                                       HANDLE* pSharedHandle) -> HRESULT override;
    auto STDMETHODCALLTYPE SetRenderTarget(DWORD              renderTargetIndex,
                                           IDirect3DSurface9* pRenderTarget) -> HRESULT override;
    auto STDMETHODCALLTYPE GetRenderTarget(DWORD               renderTargetIndex,
                                           IDirect3DSurface9** ppRenderTarget) -> HRESULT override;
    auto STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9* pNewZStencil)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9** ppZStencilSurface)
      -> HRESULT override;
    auto STDMETHODCALLTYPE BeginScene() -> HRESULT override;
    auto STDMETHODCALLTYPE EndScene() -> HRESULT override;
    auto STDMETHODCALLTYPE
    Clear(DWORD count, const D3DRECT* pRects, DWORD flags, D3DCOLOR color, float z, DWORD stencil)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE state, const D3DMATRIX* pMatrix)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE state, D3DMATRIX* pMatrix)
      -> HRESULT override;
    auto STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE type, const D3DMATRIX* value)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9* pViewport) -> HRESULT override;
    auto STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* pViewport) -> HRESULT override;
    auto STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL9* pMaterial) -> HRESULT override;
    auto STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9* pMaterial) -> HRESULT override;
    auto STDMETHODCALLTYPE SetLight(DWORD index, const D3DLIGHT9* value) -> HRESULT override;
    auto STDMETHODCALLTYPE GetLight(DWORD index, D3DLIGHT9* value) -> HRESULT override;
    auto STDMETHODCALLTYPE LightEnable(DWORD index, BOOL enable) -> HRESULT override;
    auto STDMETHODCALLTYPE GetLightEnable(DWORD index, BOOL* pEnable) -> HRESULT override;
    auto STDMETHODCALLTYPE SetClipPlane(DWORD index, const float* pPlane) -> HRESULT override;
    auto STDMETHODCALLTYPE GetClipPlane(DWORD index, float* pPlane) -> HRESULT override;
    auto STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE state, DWORD value)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE state, DWORD* pValue)
      -> HRESULT override;
    auto STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE type, IDirect3DStateBlock9** ppSB)
      -> HRESULT override;
    auto STDMETHODCALLTYPE BeginStateBlock() -> HRESULT override;
    auto STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9** ppSB) -> HRESULT override;
    auto STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9* pClipStatus) -> HRESULT override;
    auto STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9* pClipStatus) -> HRESULT override;
    auto STDMETHODCALLTYPE GetTexture(DWORD stage, IDirect3DBaseTexture9** ppTexture)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetTexture(DWORD stage, IDirect3DBaseTexture9* pTexture)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetTextureStageState(DWORD                    stage,
                                                D3DTEXTURESTAGESTATETYPE type,
                                                DWORD* pValue) -> HRESULT override;
    auto STDMETHODCALLTYPE SetTextureStageState(DWORD                    stage,
                                                D3DTEXTURESTAGESTATETYPE type,
                                                DWORD                    value) -> HRESULT override;
    auto STDMETHODCALLTYPE GetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD* pValue)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD value)
      -> HRESULT override;
    auto STDMETHODCALLTYPE ValidateDevice(DWORD* pNumPasses) -> HRESULT override;
    auto STDMETHODCALLTYPE SetPaletteEntries(UINT paletteNumber, const PALETTEENTRY* pEntries)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetPaletteEntries(UINT paletteNumber, PALETTEENTRY* pEntries)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetCurrentTexturePalette(UINT paletteNumber) -> HRESULT override;
    auto STDMETHODCALLTYPE GetCurrentTexturePalette(UINT* paletteNumber) -> HRESULT override;
    auto STDMETHODCALLTYPE SetScissorRect(const RECT* pRect) -> HRESULT override;
    auto STDMETHODCALLTYPE GetScissorRect(RECT* pRect) -> HRESULT override;
    auto STDMETHODCALLTYPE SetSoftwareVertexProcessing(BOOL bSoftware) -> HRESULT override;
    auto STDMETHODCALLTYPE GetSoftwareVertexProcessing() -> BOOL override;
    auto STDMETHODCALLTYPE SetNPatchMode(float nSegments) -> HRESULT override;
    auto STDMETHODCALLTYPE GetNPatchMode() -> float override;
    auto STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE primitiveType,
                                         UINT             startVertex,
                                         UINT             primitiveCount) -> HRESULT override;
    auto STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE type,
                                                INT              baseVertexIndex,
                                                UINT             minVertexIndex,
                                                UINT             numVertices,
                                                UINT             startIndex,
                                                UINT             primCount) -> HRESULT override;
    auto STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE primitiveType,
                                           UINT             primitiveCount,
                                           const void*      pVertexStreamZeroData,
                                           UINT vertexStreamZeroStride) -> HRESULT override;
    auto STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE primitiveType,
                                                  UINT             minVertexIndex,
                                                  UINT             numVertices,
                                                  UINT             primitiveCount,
                                                  const void*      pIndexData,
                                                  D3DFORMAT        indexDataFormat,
                                                  const void*      pVertexStreamZeroData,
                                                  UINT vertexStreamZeroStride) -> HRESULT override;
    auto STDMETHODCALLTYPE ProcessVertices(UINT                         srcStartIndex,
                                           UINT                         destIndex,
                                           UINT                         vertexCount,
                                           IDirect3DVertexBuffer9*      pDestBuffer,
                                           IDirect3DVertexDeclaration9* pVertexDecl,
                                           DWORD                        flags) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateVertexDeclaration(const D3DVERTEXELEMENT9*      pVertexElements,
                                                   IDirect3DVertexDeclaration9** ppDecl)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9* pDecl)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetVertexDeclaration(IDirect3DVertexDeclaration9** ppDecl)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetFVF(DWORD fvf) -> HRESULT override;
    auto STDMETHODCALLTYPE GetFVF(DWORD* pFVF) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateVertexShader(const DWORD*             pFunction,
                                              IDirect3DVertexShader9** ppShader)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9* pShader) -> HRESULT override;
    auto STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9** ppShader) -> HRESULT override;
    auto STDMETHODCALLTYPE SetVertexShaderConstantF(UINT         startRegister,
                                                    const float* pConstantData,
                                                    UINT         vector4fCount) -> HRESULT override;
    auto STDMETHODCALLTYPE GetVertexShaderConstantF(UINT   startRegister,
                                                    float* pConstantData,
                                                    UINT   vector4fCount) -> HRESULT override;
    auto STDMETHODCALLTYPE SetVertexShaderConstantI(UINT       startRegister,
                                                    const int* pConstantData,
                                                    UINT       vector4iCount) -> HRESULT override;
    auto STDMETHODCALLTYPE GetVertexShaderConstantI(UINT startRegister,
                                                    int* pConstantData,
                                                    UINT vector4iCount) -> HRESULT override;
    auto STDMETHODCALLTYPE SetVertexShaderConstantB(UINT        startRegister,
                                                    const BOOL* pConstantData,
                                                    UINT        boolCount) -> HRESULT override;
    auto STDMETHODCALLTYPE GetVertexShaderConstantB(UINT  startRegister,
                                                    BOOL* pConstantData,
                                                    UINT  boolCount) -> HRESULT override;
    auto STDMETHODCALLTYPE SetStreamSource(UINT                    streamNumber,
                                           IDirect3DVertexBuffer9* pStreamData,
                                           UINT                    offsetInBytes,
                                           UINT                    stride) -> HRESULT override;
    auto STDMETHODCALLTYPE GetStreamSource(UINT                     streamNumber,
                                           IDirect3DVertexBuffer9** ppStreamData,
                                           UINT*                    pOffsetInBytes,
                                           UINT*                    pStride) -> HRESULT override;
    auto STDMETHODCALLTYPE SetStreamSourceFreq(UINT streamNumber, UINT setting) -> HRESULT override;
    auto STDMETHODCALLTYPE GetStreamSourceFreq(UINT streamNumber, UINT* pSetting)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9* pIndexData) -> HRESULT override;
    auto STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9** ppIndexData) -> HRESULT override;
    auto STDMETHODCALLTYPE CreatePixelShader(const DWORD*            pFunction,
                                             IDirect3DPixelShader9** ppShader) -> HRESULT override;
    auto STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9* pShader) -> HRESULT override;
    auto STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9** ppShader) -> HRESULT override;
    auto STDMETHODCALLTYPE SetPixelShaderConstantF(UINT         startRegister,
                                                   const float* pConstantData,
                                                   UINT         vector4fCount) -> HRESULT override;
    auto STDMETHODCALLTYPE GetPixelShaderConstantF(UINT   startRegister,
                                                   float* pConstantData,
                                                   UINT   vector4fCount) -> HRESULT override;
    auto STDMETHODCALLTYPE SetPixelShaderConstantI(UINT       startRegister,
                                                   const int* pConstantData,
                                                   UINT       vector4iCount) -> HRESULT override;
    auto STDMETHODCALLTYPE GetPixelShaderConstantI(UINT startRegister,
                                                   int* pConstantData,
                                                   UINT vector4iCount) -> HRESULT override;
    auto STDMETHODCALLTYPE SetPixelShaderConstantB(UINT        startRegister,
                                                   const BOOL* pConstantData,
                                                   UINT        boolCount) -> HRESULT override;
    auto STDMETHODCALLTYPE GetPixelShaderConstantB(UINT  startRegister,
                                                   BOOL* pConstantData,
                                                   UINT  boolCount) -> HRESULT override;
    auto STDMETHODCALLTYPE DrawRectPatch(UINT                     handle,
                                         const float*             pNumSegs,
                                         const D3DRECTPATCH_INFO* pRectPatchInfo)
      -> HRESULT override;
    auto STDMETHODCALLTYPE DrawTriPatch(UINT                    handle,
                                        const float*            pNumSegs,
                                        const D3DTRIPATCH_INFO* pTriPatchInfo) -> HRESULT override;
    auto STDMETHODCALLTYPE DeletePatch(UINT handle) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE type, IDirect3DQuery9** ppQuery)
      -> HRESULT override;
    auto STDMETHODCALLTYPE SetConvolutionMonoKernel(UINT   width,
                                                    UINT   height,
                                                    float* rows,
                                                    float* columns) -> HRESULT override;
    auto STDMETHODCALLTYPE ComposeRects(IDirect3DSurface9*      pSrc,
                                        IDirect3DSurface9*      pDst,
                                        IDirect3DVertexBuffer9* pSrcRectDescs,
                                        UINT                    numRects,
                                        IDirect3DVertexBuffer9* pDstRectDescs,
                                        D3DCOMPOSERECTSOP       operation,
                                        int                     xoffset,
                                        int                     yoffset) -> HRESULT override;
    auto STDMETHODCALLTYPE PresentEx(const RECT*    pSourceRect,
                                     const RECT*    pDestRect,
                                     HWND           hDestWindowOverride,
                                     const RGNDATA* pDirtyRegion,
                                     DWORD          dwFlags) -> HRESULT override;
    auto STDMETHODCALLTYPE GetGPUThreadPriority(INT* pPriority) -> HRESULT override;
    auto STDMETHODCALLTYPE SetGPUThreadPriority(INT priority) -> HRESULT override;
    auto STDMETHODCALLTYPE WaitForVBlank(UINT iSwapChain) -> HRESULT override;
    auto STDMETHODCALLTYPE CheckResourceResidency(IDirect3DResource9** pResourceArray,
                                                  UINT32 numResources) -> HRESULT override;
    auto STDMETHODCALLTYPE SetMaximumFrameLatency(UINT maxLatency) -> HRESULT override;
    auto STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* pMaxLatency) -> HRESULT override;
    auto STDMETHODCALLTYPE CheckDeviceState(HWND hDestinationWindow) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateRenderTargetEx(UINT                width,
                                                UINT                height,
                                                D3DFORMAT           format,
                                                D3DMULTISAMPLE_TYPE multiSample,
                                                DWORD               multisampleQuality,
                                                BOOL                lockable,
                                                IDirect3DSurface9** ppSurface,
                                                HANDLE*             pSharedHandle,
                                                DWORD               usage) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateOffscreenPlainSurfaceEx(UINT                width,
                                                         UINT                height,
                                                         D3DFORMAT           format,
                                                         D3DPOOL             pool,
                                                         IDirect3DSurface9** ppSurface,
                                                         HANDLE*             pSharedHandle,
                                                         DWORD usage) -> HRESULT override;
    auto STDMETHODCALLTYPE CreateDepthStencilSurfaceEx(UINT                width,
                                                       UINT                height,
                                                       D3DFORMAT           format,
                                                       D3DMULTISAMPLE_TYPE multiSample,
                                                       DWORD               multisampleQuality,
                                                       BOOL                discard,
                                                       IDirect3DSurface9** ppSurface,
                                                       HANDLE*             pSharedHandle,
                                                       DWORD usage) -> HRESULT override;
    auto STDMETHODCALLTYPE ResetEx(D3DPRESENT_PARAMETERS* pPresentationParameters,
                                   D3DDISPLAYMODEEX* pFullscreenDisplayMode) -> HRESULT override;
    auto STDMETHODCALLTYPE GetDisplayModeEx(UINT                iSwapChain,
                                            D3DDISPLAYMODEEX*   pMode,
                                            D3DDISPLAYROTATION* pRotation) -> HRESULT override;

    /// @brief Creates the swap chain and sets the initial state
    /// @param parameters Presentation parameters, one structure for each head. Values that the
    ///                   application left open are filled in.
    /// @param fullscreenMode Display mode, null unless the application passed one
    [[nodiscard]] auto initialReset(D3DPRESENT_PARAMETERS* parameters,
                                    D3DDISPLAYMODEEX*      fullscreenMode) -> HRESULT;

    /// @brief Notes which window is in full screen mode
    void notifyFullscreen(HWND window, bool fullscreen);

    /// @brief Loses the device if its full-screen window loses the focus, if the option is set
    void notifyWindowActivated(HWND window, bool activated);

    // For the swap chains: device_swapchain.cxx

    /// @returns The focus window, may be null
    [[nodiscard]] auto getWindow() const noexcept -> HWND { return m_window; }

    /// @param flag One of the @c D3DCREATE flags
    [[nodiscard]] auto hasBehaviorFlag(DWORD flag) const noexcept -> bool {
      return (m_behavior_flags & flag) != 0U;
    }

    /// @returns Number of frames that the application may be ahead of the display
    [[nodiscard]] auto getFrameLatency() const noexcept -> uint32t { return m_frame_latency; }

    /// @returns Number of resets, only counted if surfaces are created late
    [[nodiscard]] auto getResetCounter() const noexcept -> uint32t { return m_reset_counter; }

    /// @brief Makes @c GetFrontBufferData use a swap chain, until another one presents
    void setMostRecentlyUsedSwapChain(D3D9SwapChainEx& swapchain) noexcept {
      m_recent_swapchain = &swapchain;
    }

    /// @brief Notes that a swap chain goes away
    void forgetSwapChain(const D3D9SwapChainEx& swapchain) noexcept;

    // For the objects of the device

    [[nodiscard]] auto getSwvkDevice() const noexcept -> const Rc<SwvkDevice>& { return m_device; }

    [[nodiscard]] auto getAdapter() const noexcept -> D3D9Adapter& { return *m_adapter; }

    [[nodiscard]] auto getOptions() const noexcept -> const D3D9Options& { return m_options; }

    /// @returns Whether multisampled images get one sample, because DLAA replaces the others
    [[nodiscard]] auto hasSingleSamples() const noexcept -> bool {
      return m_dlaa != nullptr && m_dlaa->replacesSamples();
    }

    /// @returns Whether the interface is a D3D9Ex one
    [[nodiscard]] auto isExtended() const noexcept -> bool { return m_adapter->isExtended(); }

    /// @brief Takes the lock of the device
    ///
    /// It only does something if the application asked for a multithreaded device. The same thread
    /// can take it more than once.
    /// @returns Guard that holds the lock
    [[nodiscard]] auto lockDevice() noexcept -> sync::ScopedDeviceGuard {
      return m_multithread.acquire();
    }

    [[nodiscard]] auto isDeviceLost() const noexcept -> bool {
      return m_device_lost_state != D3D9DeviceLostState::kOk;
    }

    /// @brief Increases the amount of @c D3DPOOL_DEFAULT resources that block a device reset
    void incrementLosableCounter() noexcept { ++m_losable_resource_counter; }

    /// @brief Decreases the amount of @c D3DPOOL_DEFAULT resources that block a device reset
    void               decrementLosableCounter() noexcept { --m_losable_resource_counter; }

    [[nodiscard]] auto getLosableCounter() const noexcept -> uint32t {
      return m_losable_resource_counter.load();
    }

    // For state blocks. The interface has the other setters that they need.

    [[nodiscard]] auto getState() const noexcept -> const Direct3DState9& { return m_state; }

    /// @returns Whether the device is currently recording a state block
    [[nodiscard]] auto shouldRecord() const noexcept -> bool { return m_recorder != nullptr; }

    /// @param sampler Sampler index (according to our internal way of storing samplers)
    /// @param type Sampler state type to change
    /// @param value State value
    void setStateSamplerState(uint32t sampler, D3DSAMPLERSTATETYPE type, DWORD value);

    /// @param sampler Sampler index (according to our internal way of storing samplers)
    /// @param texture Texture to use, or @c nullptr
    void setStateTexture(uint32t sampler, IDirect3DBaseTexture9* texture);

    /// @param index Index of the transform, see @ref getTransformIndex
    /// @param matrix The matrix, or @c nullptr for the identity
    void setStateTransform(uint32t index, const D3DMATRIX* matrix);

    /// @param stage Texture stage
    /// @param type Fixed function texture stage type
    /// @param value Value for the state
    void setStateTextureStageState(uint32t stage, D3D9TextureStageStateType type, DWORD value);

    /// @brief Sets boolean constants of the vertex shader
    /// @param index Index of the dword, 32 constants each
    /// @param mask Constants to set
    /// @param bits Their values
    void setVertexBoolBitfield(uint32t index, uint32t mask, uint32t bits) noexcept;

    /// @brief Sets boolean constants of the pixel shader
    /// @copydetails setVertexBoolBitfield
    void setPixelBoolBitfield(uint32t index, uint32t mask, uint32t bits) noexcept;

    // For queries

    /// @returns Whether the application can ask for the size of the vertex cache
    [[nodiscard]] auto supportsVCacheQuery() const noexcept -> bool;

    /// @brief Records the start of a query
    void beginQuery(D3D9Query& query);

    /// @brief Records the end of a query, and submits what was recorded if the application often
    ///        waits for it
    void endQuery(D3D9Query& query);

    /// @brief Locks a buffer
    /// @param buffer The buffer
    /// @param offsetToLock Offset that the returned pointer starts at. Not checked.
    /// @param sizeToLock Number of bytes that may be written, 0 for all
    /// @param data Receives the pointer
    /// @param flags The @c D3DLOCK flags
    /// @returns @c D3DERR_INVALIDCALL if @p data is null, @c D3DERR_WASSTILLDRAWING if the
    ///          application does not want to wait and would have to
    [[nodiscard]] auto lockBuffer(D3D9CommonBuffer& buffer,
                                  UINT              offsetToLock,
                                  UINT              sizeToLock,
                                  void**            data,
                                  DWORD             flags) -> HRESULT;

    /// @brief Uploads the dirty range of a buffer from its local system memory copy
    void flushBuffer(D3D9CommonBuffer& buffer);

    /// @brief Unlocks a buffer, and uploads it if it is in @c D3DPOOL_DEFAULT
    /// @returns @c D3D_OK, also if the buffer is not locked
    [[nodiscard]] auto unlockBuffer(D3D9CommonBuffer& buffer) -> HRESULT;

    // For textures: device_texture.cxx

    /// @brief Changes the amount of memory that is reported to the application
    /// @param delta Bytes that became available, negative if they are in use now
    /// @returns @c false if there is no memory left and the option to fail then is set
    [[nodiscard]] auto changeReportedMemory(int64t delta) noexcept -> bool {
      if (isExtended()) {
        return true;
      }

      const int64t Available = m_available_memory.fetch_add(delta);
      return !m_options.memoryTrackTest || Available >= delta;
    }

    /// @brief Locks a subresource of a texture
    /// @param texture The texture
    /// @param face Face of a cube texture, otherwise 0
    /// @param mipLevel Mip level
    /// @param [out] lockedBox Receives the pointer and the pitches. Only changed on success.
    /// @param box The part to lock, which moves the pointer, or @c nullptr for everything
    /// @param flags The @c D3DLOCK flags
    /// @returns @c D3DERR_INVALIDCALL if the texture cannot be locked like this, or is locked
    [[nodiscard]] auto lockImage(D3D9CommonTexture& texture,
                                 UINT               face,
                                 UINT               mipLevel,
                                 D3DLOCKED_BOX&     lockedBox,
                                 const D3DBOX*      box,
                                 DWORD              flags) -> HRESULT;

    /// @brief Unlocks a subresource, and uploads it if the texture is in @c D3DPOOL_DEFAULT
    /// @returns @c D3DERR_INVALIDCALL if it is not locked. 2D textures do not mind.
    [[nodiscard]] auto unlockImage(D3D9CommonTexture& texture, UINT face, UINT mipLevel) -> HRESULT;

    /// @brief Uploads the dirty box of a subresource from its local system memory copy
    void flushImage(D3D9CommonTexture& texture, UINT subresource);

    /// @brief Copies the given part of a texture from the local system memory copy of the source
    ///        texture to the image of the destination texture
    void updateTextureFromBuffer(D3D9CommonTexture& dstTexture,
                                 D3D9CommonTexture& srcTexture,
                                 UINT               dstSubresource,
                                 UINT               srcSubresource,
                                 VkOffset3D         srcOffset,
                                 VkExtent3D         srcExtent,
                                 VkOffset3D         dstOffset);

    /// @brief Records the generation of all levels but the first
    void emitGenerateMips(D3D9CommonTexture& texture);

    /// @brief Uploads all levels of a managed texture that have changed
    void uploadManagedTexture(D3D9CommonTexture& texture);

    /// @brief Uploads the managed textures of some slots, before a draw
    /// @param mask Slots that have a texture
    void uploadManagedTextures(uint32t mask);

    /// @brief Generates the mip maps for the textures of some slots, before a draw
    /// @param mask Slots that have a texture
    void generateTextureMips(uint32t mask);

    /// @brief Makes the next draw that samples a texture generate its mip maps
    void markTextureMipsDirty(D3D9CommonTexture& texture);

    /// @brief Takes back @ref markTextureMipsDirty, unless the texture is a render target now
    void markTextureMipsUnDirty(D3D9CommonTexture& texture);

    /// @brief Notes that a managed texture does not have to be uploaded before the next draw
    void markTextureUploaded(const D3D9CommonTexture& texture);

    /// @brief Makes the next draw bind the view of a texture again
    void markTextureBindingDirty(IDirect3DBaseTexture9* texture);

    /// @brief Waits until the CPU can access a resource
    /// @param resource The resource
    /// @param sequenceNumber The last CS chunk that uses the resource
    /// @param mapFlags The @c D3DLOCK flags
    /// @returns @c false if the resource is in use and @c D3DLOCK_DONOTWAIT is set
    [[nodiscard]] auto waitForResource(const SwvkPagedResource& resource,
                                       uint64t                  sequenceNumber,
                                       DWORD                    mapFlags) -> bool;

    /// @returns An empty chunk
    [[nodiscard]] auto allocCsChunk() -> SwvkCsChunkRef { return m_cs_chunk_pool.allocChunk(); }

    /// @brief Runs a chunk before everything that the CS thread has not started yet
    void injectCsChunk(SwvkCsChunkRef&& chunk) { m_cs_thread.injectChunk(dakt::move(chunk)); }

    /// @brief Waits for the CS thread
    /// @param sequenceNumber The chunk to wait for, or @c SwvkCsThread::kSynchronizeAll
    void synchronizeCsThread(uint64t sequenceNumber);

    /// @brief Ends the frame in the log
    /// @param frameId Number of the frame
    /// @returns The record, for @ref SwvkDevice::presentImage
    [[nodiscard]] auto endFrameRecord(uint64t frameId) -> SwvkFrameRecord {
      const SwvkFrameRecord Record = m_device->frameLog().endFrame(frameId, m_cs_thread.backlog());

      if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics(); pDiagnostics != nullptr)
        [[unlikely]] {
        pDiagnostics->endFrame(Record);
      }

      return Record;
    }

    /// @brief Measures a call to an object of the device for the frame diagnostics
    ///
    /// The calls to the device itself are measured by @ref D3D9TimedDevice.
    /// @returns A timer that has to live as long as the call
    [[nodiscard]] auto timeCall(SwvkFrameCall call) const noexcept -> SwvkFrameCallTimer {
      return {m_device->diagnostics(), call};
    }

    /// @returns What the application gets as the device: this one, or what measures its calls
    [[nodiscard]] auto getInterface() noexcept -> IDirect3DDevice9Ex*;

    /// @returns Number of the chunk that contains the last command
    [[nodiscard]] auto getCurrentSequenceNumber() const noexcept -> uint64t {
      // We do not flush empty chunks, so if we are tracking a resource immediately after a flush,
      // we need to use the sequence number of the previously submitted chunk to prevent deadlocks.
      return m_cs_chunk->empty() ? m_cs_seq_num : m_cs_seq_num + 1U;
    }

    /// @brief Submits everything that was recorded to the GPU
    /// @param cause What to count the submission as
    void flush(SwvkFrameFlush cause = SwvkFrameFlush::kOther);

    /// @brief Begins a submission that the caller completes
    ///
    /// Record a command that calls @c SwvkContext::flushCommandList with the ID next, without
    /// anything in between that may submit, and then call @ref endSubmission. The device has to be
    /// locked.
    /// @param cause What to count the submission as
    /// @returns ID of the submission
    [[nodiscard]] auto beginSubmission(SwvkFrameFlush cause) -> uint64t;

    /// @brief Hands the commands of a submission to the CS thread
    /// @param submissionId ID from @ref beginSubmission
    void endSubmission(uint64t submissionId);

    /// @brief Submits what was recorded if the heuristic is in favor of it
    /// @param flushType Kind of the place
    /// @param cause What to count the submission as
    void considerFlush(GpuFlushType flushType, SwvkFrameFlush cause = SwvkFrameFlush::kOther);

  private:
    static constexpr VkDeviceSize kStagingBufferSize   = VkDeviceSize{4U} << 20U;

    static constexpr uint32t      kDefaultFrameLatency = 3U;

    // In upstream's order, with gaps for what is not ported yet

    /// First, so that it goes away last: it owns the adapter. Null in tests.
    Com<IDirect3D9Ex> m_parent;

    D3D9Options       m_options;
    D3DDEVTYPE        m_device_type;
    HWND              m_window;
    DWORD             m_behavior_flags;

    D3D9Adapter*      m_adapter;
    Rc<SwvkDevice>    m_device;

    /// Null without the frame diagnostics
    dakt::unique_ptr<D3D9TimedDevice> m_timed_device;

    /// Used by commands
    D3D9FormatHelper m_converter{m_device};

    /// Null unless an option needs it. Used by commands.
    dakt::unique_ptr<D3D9Dlaa> m_dlaa;

    D3D9FfShaderModuleSet      m_ff_modules;

    D3D9ShaderModuleSet        m_shader_modules;

    /// Indexed with @ref D3D9ConstantBufferIndex
    dakt::array<D3D9ConstantBuffer, kD3D9ConstantBufferCount> m_constant_buffers;

    SwvkStagingBuffer                                         m_staging_buffer;
    Rc<sync::Fence>                                           m_staging_buffer_fence;
    VkDeviceSize                                              m_staging_memory_signaled = 0U;

    /// Memory that was allocated to discard buffers. Counts as staging memory.
    VkDeviceSize      m_discard_memory_counter                                          = 0U;
    VkDeviceSize      m_discard_memory_on_flush                                         = 0U;

    D3D9ShaderOptions m_shader_options;
    SwvkShaderOptions m_backend_shader_options;

    /// The vertex declarations that stand for FVF codes
    dakt::unordered_map<DWORD, Com<D3D9VertexDecl, false>> m_fvf_table;

    sync::ScopedDeviceLock                                 m_multithread;

    D3D9DeviceDirtyFlags                                   m_dirty;

    D3D9TextureSlotTracking                                m_texture_slot_tracking;

    D3D9RtSlotTracking                                     m_rt_slot_tracking;

    D3D9VbSlotTracking                                     m_vb_slot_tracking;

    /// Number of buffers whose contents had to come back from the GPU for a lock
    uint32t m_buffer_readbacks                  = 0U;

    // The enablement of below features is tracked independently of render states both due to
    // complexity and to avoid incurring overhead on all render state changes
    bool m_alpha_test_enabled                   = false;
    // Vendor hack state tracking
    bool m_atoc_enabled                         = false;
    bool m_nvdb_enabled                         = false;

    bool m_in_scene                             = false;
    bool m_valid_sample_mask                    = false;

    /// Whether the first render target holds numbers and not a picture, see
    /// @c updateMainRenderTarget
    bool m_is_data_target                       = false;

    /// Bias of samplers for DLAA, 0 while it does not work. See @ref applyDlaaActivity.
    float                       m_dlaa_lod_bias = 0.0F;

    SwvkDepthBiasRepresentation m_depth_bias_representation;
    float                       m_depth_bias_scale = 0.0F;

    /// Indexed with @ref D3D9ShaderType
    dakt::array<D3D9ConstantSets, 2> m_consts;

    // The current chunk returns to the pool, and so do those that the thread still has. The order
    // of these three must not change.
    SwvkCsChunkPool m_cs_chunk_pool;
    SwvkCsThread    m_cs_thread;
    SwvkCsChunkRef  m_cs_chunk;
    uint64t         m_cs_seq_num = 0U;

    /// Has a chunk of the pool as well
    D3D9Initializer m_initializer{*this};

    /// Only with debug markers. A shared pointer can hold a type that is not complete here.
    dakt::shared_ptr<D3D9UserDefinedAnnotation> m_annotation;

    D3D9Cursor                                  m_cursor;

    // The last command of the current chunk, if its data can still grow
    D3D9CmdType      m_cs_data_type = D3D9CmdType::kNone;
    SwvkCsDataBlock* m_cs_data      = nullptr;

    Rc<sync::Fence>  m_submission_fence;
    uint64t          m_submission_id = 0U;

    GpuFlushTracker  m_flush_tracker;

    /// Memory that is reported to the application, which may be less than nothing
    dakt::atomic<int64t>  m_available_memory         = {determineInitialTextureMemory()};

    D3D9DeviceLostState   m_device_lost_state        = D3D9DeviceLostState::kOk;
    dakt::atomic<uint32t> m_losable_resource_counter = {0U};
    HWND                  m_fullscreen_window        = nullptr;

    // The swap chains use nearly everything above when they are destroyed

    uint32t m_frame_latency                          = kDefaultFrameLatency;
    uint32t m_reset_counter                          = 0U;

    /// Never null after @ref initialReset
    Com<D3D9SwapChainEx, false> m_implicit_swapchain;
    /// The other ones of a device for an adapter group
    dakt::vector<Com<D3D9SwapChainEx, false>> m_group_heads;
    /// The one that was presented last
    D3D9SwapChainEx*        m_recent_swapchain = nullptr;

    Com<D3D9Surface, false> m_auto_depth_stencil;

    // The state should be declared last (i.e. freed first), because it references objects that can
    // call back into the device when freed. So does a state block that is still being recorded.
    Com<D3D9StateBlock, false> m_recorder;
    Direct3DState9             m_state;
    D3D9PushData               m_push_data;
    D3D9SpecData               m_spec_data;

    // Draws: device_draw.cxx, device_bind.cxx and device_fixed_function.cxx

    static constexpr VkDeviceSize kUpBufferSize = VkDeviceSize{1U} << 20U;

    /// Memory for the data of the application that comes with a draw
    Rc<SwvkBuffer> m_up_buffer;
    VkDeviceSize   m_up_buffer_offset                                   = 0U;
    void*          m_up_buffer_map_ptr                                  = nullptr;

    /// The common parts of the textures in the state, so that a draw does not have to look for them
    dakt::array<D3D9CommonTexture*, kD3D9SamplerCount> m_bound_textures = {};

    /// The type of the primitives belongs to the application's thread, the rest to the CS thread
    D3D9InputAssemblyState m_ia_state;

    /// Commands refer to the layouts in it, so nothing is ever removed
    D3D9InputLayoutCache m_input_layouts;
    /// The layout in @ref m_input_layouts that the backend has
    const D3D9InputLayout* m_bound_input_layout = nullptr;
    /// The streams with the data of instances that were set along with it
    uint16t          m_bound_instanced          = 0U;

    D3D9ViewportInfo m_viewport_info;
    /// Whether the depth test was on when @ref m_viewport_info was computed
    bool m_ff_z_test                                   = false;

    /// Layout of images that a draw reads and writes
    VkImageLayout m_hazard_layout                      = determineHazardLayout();

    // The sampler pool is limited, so we have to know roughly how many samplers are alive. The CS
    // thread packs the number of samplers and of the last command that bound one into 64 bits.
    static constexpr uint32t kSamplerCountBits         = 12U;
    static constexpr uint64t kSamplerCountMask         = (uint64t{1U} << kSamplerCountBits) - 1U;

    uint64t                  m_sampler_bind_count      = 0U;
    uint64t                  m_last_sampler_live_count = 0U;
    uint64t                  m_last_sampler_bind_count = 0U;
    dakt::atomic<uint64t>    m_last_sampler_stats      = {0U};

    /// @brief Records a command
    /// @tparam AllowFlush Whether the commands before it may be submitted
    /// @param command Function object that takes a @c SwvkContext*
    template <bool AllowFlush = true, typename Cmd> void emitCs(Cmd command) {
      m_cs_data      = nullptr;
      m_cs_data_type = D3D9CmdType::kNone;

      // An empty chunk has room for every command
      while (!m_cs_chunk->push(command)) [[unlikely]] {
        emitCsChunk(dakt::move(m_cs_chunk));
        m_cs_chunk = allocCsChunk();

        if constexpr (AllowFlush) {
          considerFlush(GpuFlushType::kImplicitCapacityHint, SwvkFrameFlush::kCapacity);
        }
      }
    }

    /// @brief Records a command with data that can be changed until the next one
    /// @tparam Data Type of the data
    /// @tparam AllowFlush Whether the commands before it may be submitted
    /// @param type Kind of the command
    /// @param count Number of structures. The caller has to construct them.
    /// @param command Function object that takes a @c SwvkContext* and a span of the structures
    /// @returns The data, valid until the chunk is submitted
    template <typename Data, bool AllowFlush = true, typename Cmd>
    auto emitCsCmd(D3D9CmdType type, usize count, Cmd command) -> SwvkCsDataBlock* {
      m_cs_data = m_cs_chunk->template pushCmd<Data>(command, count);

      // We must record this command after the potential flush since the caller may still access the
      // data
      while (m_cs_data == nullptr) [[unlikely]] {
        emitCsChunk(dakt::move(m_cs_chunk));
        m_cs_chunk = allocCsChunk();

        if constexpr (AllowFlush) {
          considerFlush(GpuFlushType::kImplicitCapacityHint, SwvkFrameFlush::kCapacity);
        }

        m_cs_data = m_cs_chunk->template pushCmd<Data>(command, count);
      }

      m_cs_data_type = type;
      return m_cs_data;
    }

    /// @brief Gives a buffer new memory for the application to write to
    /// @returns @c false if there is no memory. The buffer then keeps what it has.
    [[nodiscard]] auto discardBuffer(D3D9CommonBuffer& buffer) -> bool;

    /// @brief Creates the memory that the application writes to again, with the contents of the
    ///        buffer
    ///
    /// Waits for the GPU if anything was uploaded to the buffer.
    /// @param flags Flags of the lock. Nobody needs the contents with @c D3DLOCK_DISCARD.
    /// @returns @c false if there is no memory
    [[nodiscard]] auto restoreBufferCopy(D3D9CommonBuffer& buffer, DWORD flags) -> bool;

    /// @brief Frees that memory after an upload, unless @ref restoreBufferCopy had to read back too
    ///        often
    void releaseBufferCopy(D3D9CommonBuffer& buffer) const noexcept;

    /// @brief Hands a chunk to the CS thread
    void emitCsChunk(SwvkCsChunkRef&& chunk);

    /// @brief Hands the current chunk to the CS thread if there is something in it
    void flushCsChunk();

    /// @param synchronize Whether to wait until the commands are submitted to the Vulkan queue
    /// @param cause What to count the submission as
    void executeFlush(bool synchronize, SwvkFrameFlush cause = SwvkFrameFlush::kWait);

    /// @brief Allocates buffer memory for resource uploads
    [[nodiscard]] auto allocStagingBuffer(VkDeviceSize size) -> D3D9BufferSlice;

    /// @brief Waits until the amount of used staging memory is below a certain threshold
    void               throttleAllocation();

    [[nodiscard]] auto getStagingMemoryStatistics() const noexcept -> SwvkStagingBufferStats;

    [[nodiscard]] auto getMaxFlushType() const noexcept -> GpuFlushType;

    // Reset: device_swapchain.cxx

    /// @brief Sets most of the state to what a new device has, and releases what is bound
    /// @param autoDepthStencil Whether the device creates a depth buffer, which turns the depth
    /// test
    ///                         on
    void resetState(bool autoDepthStencil);

    /// @brief Releases everything that belongs to the device before a reset
    void releaseForReset(bool autoDepthStencil);

    /// @brief Releases what a D3D9Ex device releases before a reset
    void releaseTargetsForReset();

    /// @brief The part of @c Reset that can fail
    [[nodiscard]] auto tryReset(D3DPRESENT_PARAMETERS* parameters) -> HRESULT;

    /// @brief Creates or resets the swap chains, and binds the first back buffer
    /// @param parameters Presentation parameters, one structure for each head
    /// @param fullscreenMode Display modes, null unless the application passed them
    /// @throws SwvkError if something cannot be created
    [[nodiscard]] auto resetSwapChain(D3DPRESENT_PARAMETERS* parameters,
                                      D3DDISPLAYMODEEX*      fullscreenMode) -> HRESULT;

    [[nodiscard]] auto resetSwapChainNoThrow(D3DPRESENT_PARAMETERS* parameters,
                                             D3DDISPLAYMODEEX*      fullscreenMode) -> HRESULT;

    [[nodiscard]] auto resetOtherHeads(dakt::span<D3DPRESENT_PARAMETERS> parameters,
                                       dakt::span<D3DDISPLAYMODEEX> fullscreenModes) -> HRESULT;

    [[nodiscard]] auto createAutoDepthStencil(const D3DPRESENT_PARAMETERS& parameters) -> HRESULT;

    /// @returns Number of swap chains that belong to the device
    [[nodiscard]] auto getHeadCount() const noexcept -> uint32t;

    /// @returns The swap chain of a head, or @c nullptr if there is no such head
    [[nodiscard]] auto getHeadSwapChain(UINT index) const noexcept -> D3D9SwapChainEx*;

    // Textures: device_texture.cxx

    /// @brief Creates a vertex or index buffer
    template <typename Buffer, typename Interface>
    [[nodiscard]] auto
    createBuffer(const D3D9BufferDesc& desc, Interface** ppBuffer, HANDLE* sharedHandle) -> HRESULT;

    /// @brief Creates a surface that is not part of a texture
    /// @param desc Size, format, pool, samples and usage as the application passed them
    /// @param attachmentUsage @c D3DUSAGE_RENDERTARGET, @c D3DUSAGE_DEPTHSTENCIL, or 0 for an
    ///                        offscreen plain surface
    [[nodiscard]] auto createSurface(D3D9CommonTextureDesc desc,
                                     DWORD                 attachmentUsage,
                                     IDirect3DSurface9**   ppSurface,
                                     HANDLE*               sharedHandle) -> HRESULT;

    /// @brief Tells the frame diagnostics about a new texture or surface
    /// @param start When its creation began
    void noteCreation(int64t start, D3D9CommonTexture& texture) const;

    /// @brief Tells the frame diagnostics about a new buffer
    /// @param start When its creation began
    void noteCreation(int64t start, const D3D9BufferDesc& desc) const;

    /// @brief Tells the frame diagnostics about data that is copied for the GPU
    void noteUpload(SwvkFrameUpload upload, VkDeviceSize size) const noexcept;

    /// @brief Counts a new texture and gives it defined contents
    void               initTexture(D3D9CommonTexture& texture);

    [[nodiscard]] auto determineInitialTextureMemory() const -> int64t;

    /// @brief Makes sure that the memory of a subresource has its current contents
    /// @returns The memory, or @c nullptr if the application does not want to wait
    [[nodiscard]] auto prepareLock(D3D9CommonTexture& texture, UINT subresource, DWORD flags)
      -> void*;

    /// @brief Copies what the GPU wrote to the mapping buffer, and waits for it
    /// @returns @c false if the application does not want to wait
    [[nodiscard]] auto readBackTexture(D3D9CommonTexture& texture, UINT subresource, DWORD flags)
      -> bool;

    /// @brief Waits for a copy from the GPU to the mapping buffer of the source of an upload
    void waitForReadback(D3D9CommonTexture& texture, UINT subresource);

    /// @brief The part of @ref updateTextureFromBuffer for most formats
    void copyTextureData(D3D9CommonTexture& dstTexture,
                         D3D9CommonTexture& srcTexture,
                         UINT               dstSubresource,
                         UINT               srcSubresource,
                         VkOffset3D         srcOffset,
                         VkExtent3D         srcExtent,
                         VkOffset3D         dstOffset);

    /// @brief The part of @ref updateTextureFromBuffer for formats that a shader has to convert
    /// @returns @c false if the sizes of the levels differ, which is not supported
    [[nodiscard]] auto convertTextureData(D3D9CommonTexture& dstTexture,
                                          D3D9CommonTexture& srcTexture,
                                          UINT               dstSubresource,
                                          UINT               srcSubresource,
                                          VkOffset3D         srcOffset,
                                          VkExtent3D         srcExtent,
                                          VkOffset3D         dstOffset) -> bool;

    /// @param texture The texture
    /// @param mask Slots to look at. All of them have a texture.
    /// @returns The slots that the texture is bound to
    [[nodiscard]] auto findTextureSlots(const D3D9CommonTexture& texture, uint32t mask) const
      -> uint32t;

    /// @brief Notes that a command changes the image of a subresource
    void markWrittenByGpu(D3D9CommonTexture& texture, UINT subresource);

    // State: device_state.cxx

    [[nodiscard]] auto getConstantBuffer(D3D9ConstantBufferIndex index) noexcept
      -> D3D9ConstantBuffer& {
      return m_constant_buffers[dakt::to_underlying(index)];
    }

    [[nodiscard]] auto getConstantSet(D3D9ShaderType type) noexcept -> D3D9ConstantSets& {
      return m_consts[dakt::to_underlying(type)];
    }

    /// @brief Sets everything up that has no other initial value
    void initState();

    /// @brief Validates the bytecode of a shader and creates its backend object
    /// @param type Expected type of the shader
    /// @param function The bytecode, which ends with an end token
    /// @param [out] bytecode Receives the bytecode without anything after the end token
    /// @returns The shader, or nothing if it is not valid
    [[nodiscard]] auto createShaderModule(D3D9ShaderType            type,
                                          const DWORD*              function,
                                          dakt::span<const uint8t>& bytecode)
      -> dakt::optional<D3D9CommonShader>;

    template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType, typename T>
    [[nodiscard]] auto setShaderConstants(UINT startRegister, const T* constantData, UINT count)
      -> HRESULT;

    template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType, typename T>
    [[nodiscard]] auto getShaderConstants(UINT startRegister, T* constantData, UINT count) const
      -> HRESULT;

    /// @brief Writes the constants that the bound shader uses to its constant buffers
    ///
    /// Does nothing if they have not changed. There must be a shader.
    void updateShaderConstants(D3D9ShaderType type);

    /// @brief Handles the render states that do more than to make one part of the state dirty
    void applyRenderState(D3DRENDERSTATETYPE state, DWORD oldValue, DWORD value);

    /// @brief Handles the driver hacks of @c D3DRS_POINTSIZE, and the point size
    void applyPointSize(DWORD value);

    /// @brief Handles the driver hacks of @c D3DRS_ADAPTIVETESS_Y
    void applyAdaptiveTessY(DWORD value);

    /// @brief Handles the depth bounds test of Nvidia, which other tessellation states control
    void               applyDepthBoundsState(D3DRENDERSTATETYPE state);

    [[nodiscard]] auto isZTestEnabled() const noexcept -> bool {
      return m_state.renderStates[D3DRS_ZENABLE] != 0U && m_state.depthStencil != nullptr;
    }

    /// @brief Resolves the depth buffer to the first texture, a driver hack of AMD
    void resolveZ();

    void setRenderTargetInternal(uint32t index, D3D9Surface* renderTarget);

    /// @brief Resets viewport and scissor rectangle to the size of the first render target
    void resetViewport(const D3D9Surface* renderTarget);

    /// @brief Updates what depends on the first render target
    void updateMainRenderTarget(const D3D9CommonTexture* texture);

    /// @param index Render target whose color writes were turned on or off
    void updateAnyColorWrites(uint32t index);

    /// @param sampler Sampler index (according to our internal way of storing samplers)
    /// @param combinedUsage Usage of the old and the new texture
    void updateTextureBitmasks(uint32t sampler, DWORD combinedUsage);

    /// @brief Finds the textures that are render targets as well
    /// @param texMask Samplers to check
    void updateActiveHazardsRt(uint32t texMask);

    /// @brief Finds the textures that are the depth-stencil surface as well
    /// @param texMask Samplers to check
    void               updateActiveHazardsDs(uint32t texMask);

    void               updateActiveFetch4(uint32t sampler);

    void               updateAlphaToCoverageAndAlphaTest();

    void               updateClipPlanes();

    void               updatePointMode(bool pointList);

    void               updateFog();

    [[nodiscard]] auto samplerUsesBorderColor(uint32t sampler) const noexcept -> bool;

    [[nodiscard]] auto hasRenderTargetBound(uint32t index) const noexcept -> bool {
      return m_state.renderTargets[index] != nullptr && !m_state.renderTargets[index]->isNull();
    }

    [[nodiscard]] auto isTextureBoundAsAttachment(const D3D9CommonTexture& texture) const noexcept
      -> bool;

    [[nodiscard]] auto vsShaderMasks() const noexcept -> D3D9ShaderMasks;

    [[nodiscard]] auto psShaderMasks() const noexcept -> D3D9ShaderMasks;

    /// @returns Whether draws use the vertex shader that is set. Transformed vertices bypass it.
    [[nodiscard]] auto useProgrammableVs() const noexcept -> bool {
      return m_state.vertexShader
             != nullptr
             && m_state.vertexDecl
             != nullptr
             && !m_state.vertexDecl->testFlag(D3D9VertexDeclFlag::kHasPositionT);
    }

    [[nodiscard]] auto useProgrammablePs() const noexcept -> bool {
      return m_state.pixelShader != nullptr;
    }

    // Setters that go straight to the backend

    void bindShader(D3D9ShaderType stage, const D3D9CommonShader& shader);

    /// @brief Binds the shader that stands in for the fixed-function pipeline
    void bindFfUbershader(D3D9ShaderType stage);

    /// @brief Hands a shader to the context
    void emitShader(D3D9ShaderType stage, const Rc<SwvkShader>& shader);

    /// @param slot The stream, whose binding is the one of the state
    void bindVertexBuffer(uint32t slot);

    /// @brief Binds another part of the vertex buffer that is already bound
    void bindVertexBufferRange(uint32t slot);

    void bindIndices();

    void bindBlendFactor();

    void bindDepthStencilReference();

    // Draws: device_draw.cxx

    /// @brief Hands everything that has changed to the backend
    /// @param primitiveType Type of the primitives to draw
    /// @param uploadVertices Whether the draw reads the streams of the state
    /// @param uploadIndices Whether the draw reads the index buffer of the state
    void prepareDraw(D3DPRIMITIVETYPE primitiveType, bool uploadVertices, bool uploadIndices);

    /// @brief Uploads the buffers and textures that a draw reads
    /// @param usedTextures Slots with a texture that a shader uses
    void prepareResources(uint32t usedTextures, bool uploadVertices, bool uploadIndices);

    /// @brief Hands over the state outside of shaders, as far as it is dirty
    /// @param usedSamplers Slots that a shader uses
    void prepareState(uint32t usedSamplers);

    /// @brief Uploads constants, and updates the specialization constants that depend on shaders
    /// @param usedTextures Slots with a texture that a shader uses
    void prepareShaders(uint32t usedTextures);

    /// @brief Allocates memory for vertices and indices of a single draw
    ///
    /// May replace the memory of the buffer, so a draw can only have one piece.
    [[nodiscard]] auto allocUpBuffer(VkDeviceSize size) -> D3D9BufferSlice;

    /// @brief Copies what a draw needs from dynamic buffers in system memory, as if the application
    ///        had passed it with the draw
    /// @param [in,out] range The parameters of the draw
    /// @returns The buffers that the draw does not need any more
    [[nodiscard]] auto uploadPerDrawData(D3D9DrawRange& range) -> D3D9PerDrawUpload;

    /// @brief Forgets the first stream, which a draw with data of the application unbinds
    void resetFirstStream();

    /// @returns How often an indexed draw is repeated, if a stream has data for each instance
    [[nodiscard]] auto getInstanceCount() const noexcept -> uint32t;

    struct ClearValues {
        VkClearValue color;
        /// Depth and stencil
        VkClearValue depth;
    };

    /// @brief Clears a part of the bound render targets and depth buffer
    /// @param area The part, which may be larger than the targets
    /// @param flags The @c D3DCLEAR flags
    void clearTargets(const RECT& area, DWORD flags, const ClearValues& values);

    /// @brief Clears a part of a view
    /// @param area The part, which may be larger than the view
    void clearView(const Rc<SwvkImageView>& view,
                   const RECT&              area,
                   VkImageAspectFlags       aspects,
                   const VkClearValue&      value);

    // What a draw does for each dirty flag: device_bind.cxx

    [[nodiscard]] auto determineHazardLayout() const noexcept -> VkImageLayout;

    /// @brief Makes the results of earlier draws visible to one that reads a render target or the
    ///        depth buffer that it writes to
    void emitFeedbackLoopBarriers();

    void bindFramebuffer();

    /// @returns The parts of images that the current draw reads and writes
    [[nodiscard]] auto getFeedbackLoopAspects() const noexcept -> VkImageAspectFlags;

    /// @returns Whether a render target is a texture that is bound as well, but not written to
    [[nodiscard]] auto canSkipRenderTarget(uint32t index) const noexcept -> bool;

    /// @returns Whether the only render target is a dummy that lets a larger depth buffer be used
    [[nodiscard]] auto canIgnoreRenderTarget(VkExtent2D extent) const noexcept -> bool;

    void               bindViewportAndScissor();

    void               bindBlendState();

    void               bindDepthStencilState();

    void               bindRasterizerState();

    void               bindDepthBias();

    void               bindMultiSampleState();

    void               bindAlphaTestState();

    void               bindDepthBounds();

    void               bindInputLayout();

    /// @returns The vertex layout for the current declaration, vertex shader and stream frequencies
    [[nodiscard]] auto findInputLayout() -> const D3D9InputLayout&;

    /// @brief Takes note of the stencil bits that draws with the current state can set
    void trackStencilBits() noexcept;

    /// @brief Hands a layout to the backend. Only for the CS thread.
    /// @param instanced Bit mask of the streams with the data of instances
    void applyInputLayout(SwvkContext& context, const D3D9InputLayout& layout, uint32t instanced);

    void bindSpecConstants();

    void bindSharedPixelShaderData();

    void bindPushData();

    void bindPrimitiveType(D3DPRIMITIVETYPE primitiveType);

    /// @returns Least anisotropy that the options ask for, 0 to leave it to the application
    [[nodiscard]] auto getMinAnisotropy() const noexcept -> uint32t {
      return m_options.samplerAnisotropy > 0 ? static_cast<uint32t>(m_options.samplerAnisotropy)
                                             : 0U;
    }

    /// @brief Creates the sampler for the states and the texture of a slot, and binds it
    ///
    /// The least anisotropy of the options is not used for textures with one level, without a mip
    /// filter, with a point filter or with a negative bias of the level of detail, and in draws to
    /// targets that hold no picture. The bias for DLAA is not used with a negative bias either, nor
    /// in such draws, nor for textures whose level of detail comes from the shader.
    void bindSampler(uint32t sampler);

    /// @brief Adapts samplers and known pipelines to whether DLAA works
    ///
    /// Only called when the device is created or reset, so everything in a frame has the same
    /// samplers, even if DLAA fails in between.
    void applyDlaaActivity(bool isActive);

    /// @brief Marks samplers that gain or lose the bias for DLAA with the shaders of a draw
    /// @param explicitLodMask Slots that the shaders read with a level of detail of their own
    /// @param usedTextures Slots that the shaders read and that have a texture
    void trackExplicitLod(uint32t explicitLodMask, uint32t usedTextures) noexcept;

    /// @param mask Samplers to bind again
    void undirtySamplers(uint32t mask);

    /// @param usedMask Slots that a shader uses. Those without a texture are unbound.
    void undirtyTextures(uint32t usedMask);

    /// @brief Waits if there are nearly as many samplers as the pool can have
    void ensureSamplerLimit();

    /// @returns Whether the pool has room for all samplers of a draw, as far as is known
    [[nodiscard]] auto isBelowSamplerLimit() const noexcept -> bool;

    /// @brief Reads what the CS thread knows about samplers
    void updateSamplerStats() noexcept;

    // DLAA: dlaa.cxx. Only for a device that has @ref m_dlaa.

    /// @brief Finds out whether there can be DLAA in this session, and waits for the answer
    void startDlaa();

    /// @brief Decides whether there is DLAA until the next @c Reset, and waits for the answer
    ///
    /// Before the first image is created, because that depends on it.
    /// @param parameters What the back buffer is about to be created with
    void decideDlaa(const D3DPRESENT_PARAMETERS& parameters);

    /// @brief Gets the model ready that belongs to the setting of the game, or releases it
    ///
    /// Sets @ref D3D9Dlaa::preset and waits for the CS thread, but does not change the state.
    /// @returns Whether that worked. The reason of a failure is in the log.
    [[nodiscard]] auto configureDlaa() -> bool;

    /// @brief Writes the model in use and the setting of the game to the log, if one has changed
    void logDlaaSetting();

    /// @brief Follows a setting of the game that has shown in the frame that ends
    ///
    /// Waits for the GPU if that needs another model, and does nothing else if not.
    void changeDlaaSetting();

    /// @brief Ends everything that needs the CS thread
    void stopDlaa();

    /// @brief Looks at a draw before it is recorded
    void observeDlaaDraw();

    /// @brief Compares an opaque object with the frame before, after the draw was prepared
    ///
    /// If it may have moved, it becomes one of @ref D3D9Dlaa::candidates.
    void observeDlaaObject(D3DPRIMITIVETYPE primitiveType, const D3D9DrawRange& range);

    /// @returns The draw without its rows, or nothing if its vertices are of another kind
    [[nodiscard]] auto makeDlaaMotionDraw(const D3D9DrawRange& range, bool isSkinned) const
      -> dakt::optional<SwvkObjectMotionDraw>;

    /// @returns The candidates that really were somewhere else in the frame before, with all rows
    [[nodiscard]] auto takeDlaaMovingObjects() -> dakt::vector<SwvkObjectMotionDraw>;

    /// @brief Copies rows to @ref D3D9Dlaa::objectRows
    [[nodiscard]] auto addDlaaRows(dakt::span<const Vector4> rows) -> dakt::optional<uint32t>;

    /// @brief Looks at a pass over the whole picture for signs of FXAA
    void observeDlaaPass();

    /// @brief Does @ref updateShaderConstants for the pixel shader, and turns off its FXAA if the
    ///        scene is the picture of DLAA
    ///
    /// The application still sees its own constants.
    void updatePixelShaderConstants();

    /// @brief Replaces the picture of the scene, and writes files if somebody wants them
    void drawDlaa();

    /// @brief Moves what the next draws show, without a change of the state of the application
    /// @param offset From where the viewport of the application is
    void moveDlaaViewport(const DlaaOffset& offset);

    void logDlaaDraw(const DlaaDraw& draw, const DlaaDrawInfo& info);

    /// @param flags The @c D3DCLEAR flags
    void observeDlaaClear(DWORD flags);

    /// @brief Looks at a copy that @c StretchRect has recorded
    void observeDlaaCopy(const D3D9Surface& source, const D3D9Surface& destination);

    void observeDlaaReset();

    /// @brief Tells the analysis which surface the back buffer is, after it may have changed
    void updateDlaaBackBuffer();

    void endDlaaFrame();

    /// @brief Replaces the scene with a debug view
    void drawDlaaView();

    /// @brief Draws bars with the state of a frame into the back buffer
    void drawDlaaState(D3D9Surface& backBuffer, const DlaaFrame& frame);

    // Fixed-function pipeline: device_fixed_function.cxx

    void updateFixedFunctionVs();

    void updateFixedFunctionPs();

    /// @brief Updates what moves transformed vertices to clip space
    void updateViewportInfo();

    /// @brief Writes the constant buffer of the fixed-function vertex shader
    void updateFixedFunctionConstants(D3D9FfVertexBlendMode blendMode, bool indexed);

    /// @returns Number of texture stages before the first one that is disabled or not valid
    [[nodiscard]] auto countTextureStages() const noexcept -> uint32t;

    /// @returns Whether the color that a texture stage computes is only needed by the target
    [[nodiscard]] auto canDiscardStageColor(uint32t stage, uint32t stageCount) const noexcept
      -> bool;

    /// @returns Operations of a stage. Arguments that are not used are 0.
    /// @param stage Index of the stage
    /// @param stageCount Number of stages that are in use
    [[nodiscard]] auto getTextureStageOps(uint32t stage, uint32t stageCount) const noexcept
      -> D3D9TextureStageOps;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_DEVICE_HXX
