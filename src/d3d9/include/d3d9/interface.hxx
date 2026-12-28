/// @file interface.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The Direct3D 9 interface object
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_D3D9_INTERFACE_HXX
#define SWVK_D3D9_INTERFACE_HXX

#include <core/config>

#include <span>
#include <string>
#include <vector>

#include <com/include.hxx>
#include <com/object.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/instance.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief The backend's instance that all interfaces of the process share
///
/// The first user creates it, and the last one destroys it.
class D3D9SharedInstance {

  public:
    D3D9SharedInstance();

    /// @brief Uses an instance that is not shared
    explicit D3D9SharedInstance(Rc<SwvkInstance> instance) noexcept;

    ~D3D9SharedInstance();

    D3D9SharedInstance(const D3D9SharedInstance&)                                  = delete;
    D3D9SharedInstance(D3D9SharedInstance&&)                                       = delete;
    auto               operator=(const D3D9SharedInstance&) -> D3D9SharedInstance& = delete;
    auto               operator=(D3D9SharedInstance&&) -> D3D9SharedInstance&      = delete;

    [[nodiscard]] auto operator*() const noexcept -> SwvkInstance& { return *m_instance; }
    [[nodiscard]] auto operator->() const noexcept -> SwvkInstance* { return m_instance.ptr(); }

  private:
    bool             m_shared;
    Rc<SwvkInstance> m_instance;
};

/// @brief D3D9 interface implementation
///
/// Implements the IDirect3D9Ex interface, which provides the way to get adapters and to create
/// devices. Any thread may use it.
class D3D9InterfaceEx final : public ComObjectClamp<IDirect3D9Ex> {

  public:
    /// @param isExtended Whether the application asked for a D3D9Ex interface
    explicit D3D9InterfaceEx(bool isExtended);

    /// @brief Creates an interface on an instance of its own
    D3D9InterfaceEx(bool isExtended, Rc<SwvkInstance> instance);

    auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) -> HRESULT override;
    auto STDMETHODCALLTYPE RegisterSoftwareDevice(void* pInitializeFunction) -> HRESULT override;
    auto STDMETHODCALLTYPE GetAdapterCount() -> UINT override;
    auto STDMETHODCALLTYPE GetAdapterIdentifier(UINT                    adapter,
                                                DWORD                   flags,
                                                D3DADAPTER_IDENTIFIER9* pIdentifier)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetAdapterModeCount(UINT adapter, D3DFORMAT format) -> UINT override;
    auto STDMETHODCALLTYPE EnumAdapterModes(UINT            adapter,
                                            D3DFORMAT       format,
                                            UINT            mode,
                                            D3DDISPLAYMODE* pMode) -> HRESULT override;
    auto STDMETHODCALLTYPE GetAdapterDisplayMode(UINT adapter, D3DDISPLAYMODE* pMode)
      -> HRESULT override;
    auto STDMETHODCALLTYPE CheckDeviceType(UINT       adapter,
                                           D3DDEVTYPE devType,
                                           D3DFORMAT  adapterFormat,
                                           D3DFORMAT  backBufferFormat,
                                           BOOL       bWindowed) -> HRESULT override;
    auto STDMETHODCALLTYPE CheckDeviceFormat(UINT            adapter,
                                             D3DDEVTYPE      deviceType,
                                             D3DFORMAT       adapterFormat,
                                             DWORD           usage,
                                             D3DRESOURCETYPE rType,
                                             D3DFORMAT       checkFormat) -> HRESULT override;
    auto STDMETHODCALLTYPE CheckDeviceMultiSampleType(UINT                adapter,
                                                      D3DDEVTYPE          deviceType,
                                                      D3DFORMAT           surfaceFormat,
                                                      BOOL                windowed,
                                                      D3DMULTISAMPLE_TYPE multiSampleType,
                                                      DWORD* pQualityLevels) -> HRESULT override;
    auto STDMETHODCALLTYPE CheckDepthStencilMatch(UINT       adapter,
                                                  D3DDEVTYPE deviceType,
                                                  D3DFORMAT  adapterFormat,
                                                  D3DFORMAT  renderTargetFormat,
                                                  D3DFORMAT depthStencilFormat) -> HRESULT override;
    auto STDMETHODCALLTYPE CheckDeviceFormatConversion(UINT       adapter,
                                                       D3DDEVTYPE deviceType,
                                                       D3DFORMAT  sourceFormat,
                                                       D3DFORMAT  targetFormat) -> HRESULT override;
    auto STDMETHODCALLTYPE GetDeviceCaps(UINT adapter, D3DDEVTYPE deviceType, D3DCAPS9* pCaps)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetAdapterMonitor(UINT adapter) -> HMONITOR override;
    auto STDMETHODCALLTYPE CreateDevice(UINT                   adapter,
                                        D3DDEVTYPE             deviceType,
                                        HWND                   hFocusWindow,
                                        DWORD                  behaviorFlags,
                                        D3DPRESENT_PARAMETERS* pPresentationParameters,
                                        IDirect3DDevice9**     ppReturnedDeviceInterface)
      -> HRESULT override;

    // Ex methods

    auto STDMETHODCALLTYPE GetAdapterModeCountEx(UINT adapter, const D3DDISPLAYMODEFILTER* pFilter)
      -> UINT override;
    auto STDMETHODCALLTYPE EnumAdapterModesEx(UINT                        adapter,
                                              const D3DDISPLAYMODEFILTER* pFilter,
                                              UINT                        mode,
                                              D3DDISPLAYMODEEX* pMode) -> HRESULT override;
    auto STDMETHODCALLTYPE GetAdapterDisplayModeEx(UINT                adapter,
                                                   D3DDISPLAYMODEEX*   pMode,
                                                   D3DDISPLAYROTATION* pRotation)
      -> HRESULT override;
    auto STDMETHODCALLTYPE CreateDeviceEx(UINT                   adapter,
                                          D3DDEVTYPE             deviceType,
                                          HWND                   hFocusWindow,
                                          DWORD                  behaviorFlags,
                                          D3DPRESENT_PARAMETERS* pPresentationParameters,
                                          D3DDISPLAYMODEEX*      pFullscreenDisplayMode,
                                          IDirect3DDevice9Ex**   ppReturnedDeviceInterface)
      -> HRESULT override;
    auto STDMETHODCALLTYPE GetAdapterLUID(UINT adapter, LUID* pLUID) -> HRESULT override;

    // For the device, which has to check the same things in Reset and ResetEx

    /// @brief Checks presentation parameters together with the display mode of @c ResetEx
    /// @param parameters The parameters, may be null
    /// @param fullscreenMode The display mode, which must be there for full screen only
    /// @param isExtended Whether the device belongs to a D3D9Ex interface
    /// @returns @c D3D_OK or @c D3DERR_INVALIDCALL
    [[nodiscard]] static auto
    validatePresentationParametersEx(const D3DPRESENT_PARAMETERS* parameters,
                                     const D3DDISPLAYMODEEX*      fullscreenMode,
                                     bool                         isExtended) noexcept -> HRESULT;

    /// @param parameters The parameters, may be null
    /// @param isExtended Whether the device belongs to a D3D9Ex interface
    /// @returns @c D3D_OK or @c D3DERR_INVALIDCALL
    [[nodiscard]] static auto
    validatePresentationParameters(const D3DPRESENT_PARAMETERS* parameters,
                                   bool                         isExtended) noexcept -> HRESULT;

    /// @brief Checks the parameters of a device that uses all displays of a graphics card
    /// @param focusWindow Focus window, which stands in for the device window of the first head
    /// @param heads The parameters of each head
    /// @param isExtended Whether the device belongs to a D3D9Ex interface
    /// @returns @c D3D_OK or @c D3DERR_INVALIDCALL
    [[nodiscard]] static auto
                       validateAdapterGroupParameters(HWND                                    focusWindow,
                                                      dakt::span<const D3DPRESENT_PARAMETERS> heads,
                                                      bool isExtended) noexcept -> HRESULT;

    [[nodiscard]] auto getOptions() const noexcept -> const D3D9Options& { return m_options; }

    /// @returns The adapter, or @c nullptr if there is no such one
    [[nodiscard]] auto getAdapter(UINT ordinal) const noexcept -> D3D9Adapter* {
      return ordinal < m_adapters.size() ? m_adapters[ordinal].ptr() : nullptr;
    }

    [[nodiscard]] auto isExtended() const noexcept -> bool { return m_is_extended; }

  private:
    D3D9SharedInstance m_instance;
    bool               m_is_extended;

    /// The adapters refer to it
    D3D9Options                   m_options;

    dakt::vector<Rc<D3D9Adapter>> m_adapters;

    /// An adapter lists its display modes when it is asked for them
    Mutex m_mode_mutex;

    void  createAdapters();

    void  addAdapter(const Rc<SwvkAdapter>& adapter, dakt::string displayName);

    /// @brief Tells each adapter which others are on the same graphics card
    void               groupAdapters();

    [[nodiscard]] auto validateAdapterGroup(const D3D9Adapter&           adapter,
                                            D3DDEVTYPE                   deviceType,
                                            HWND                         focusWindow,
                                            const D3DPRESENT_PARAMETERS* parameters) const
      -> HRESULT;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_INTERFACE_HXX
