/// @file interface.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The Direct3D 9 interface object
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/object.hxx>
#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/device.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <d3d9/window.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/instance.hxx>
#include <util/error.hxx>
#include <util/singleton.hxx>
#include <util/string.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

auto sharedInstance() noexcept -> Singleton<SwvkInstance>& {
  static Singleton<SwvkInstance> singleton;
  return singleton;
}

auto isValidInterval(UINT interval, bool windowed) noexcept -> bool {
  switch (interval) {
    case D3DPRESENT_INTERVAL_DEFAULT:
    case D3DPRESENT_INTERVAL_ONE:
    case D3DPRESENT_INTERVAL_IMMEDIATE: return true;

    // In windowed mode, only a subset of the presentation interval flags can be used
    case D3DPRESENT_INTERVAL_TWO      :
    case D3DPRESENT_INTERVAL_THREE    :
    case D3DPRESENT_INTERVAL_FOUR     : return !windowed;

    default                           : return false;
  }
}

auto toDisplayMode(const D3DDISPLAYMODEEX& mode) noexcept -> D3DDISPLAYMODE {
  return {
   .Width       = mode.Width,
   .Height      = mode.Height,
   .RefreshRate = mode.RefreshRate,
   .Format      = mode.Format,
  };
}

/// @brief The filter that stands for the methods without one
auto progressiveFilter(D3DFORMAT format) noexcept -> D3DDISPLAYMODEFILTER {
  return {
   .Size             = sizeof(D3DDISPLAYMODEFILTER),
   .Format           = format,
   .ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE,
  };
}

/// @brief A structure for a display mode to be written to
auto emptyDisplayMode() noexcept -> D3DDISPLAYMODEEX {
  return {
   .Size             = sizeof(D3DDISPLAYMODEEX),
   .Width            = 0U,
   .Height           = 0U,
   .RefreshRate      = 0U,
   .Format           = D3DFMT_UNKNOWN,
   .ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE,
  };
}

} // namespace

D3D9SharedInstance::D3D9SharedInstance()
    : m_shared(true)
    , m_instance(sharedInstance().acquire(SwvkInstanceFlag::kClientApiIsD3D9)) {
}

D3D9SharedInstance::D3D9SharedInstance(Rc<SwvkInstance> instance) noexcept
    : m_shared(false)
    , m_instance(dakt::move(instance)) {
}

D3D9SharedInstance::~D3D9SharedInstance() {
  if (m_shared) {
    sharedInstance().release();
  }
}

D3D9InterfaceEx::D3D9InterfaceEx(bool isExtended)
    : m_is_extended(isExtended)
    , m_options(nullptr, m_instance->config()) {
  createAdapters();
}

D3D9InterfaceEx::D3D9InterfaceEx(bool isExtended, Rc<SwvkInstance> instance)
    : m_instance(dakt::move(instance))
    , m_is_extended(isExtended)
    , m_options(nullptr, m_instance->config()) {
  createAdapters();
}

void D3D9InterfaceEx::createAdapters() {
  // D3D9 doesn't enumerate adapters like physical adapters, only as connected displays.
  //
  // Create one adapter for each display, and match them with those of the backend in order. If
  // there are not enough, the first one is repeated.
  if (m_options.enumerateByDisplays) {
    // D3DADAPTER_DEFAULT must be the primary display with adapter groups
    for (dakt::string& name : wsi::enumDisplays(m_options.adapterGroups)) {
      const usize Ordinal = m_adapters.size();
      const auto  Index = Ordinal < m_instance->adapterCount() ? static_cast<uint32t>(Ordinal) : 0U;

      if (const Rc<SwvkAdapter> Adapter = m_instance->enumAdapters(Index); Adapter != nullptr) {
        addAdapter(Adapter, m_options.adapterGroups ? dakt::move(name) : dakt::string());
      }
    }

    // Windowed devices need no display, and a game that finds no adapter ends. Without a name, the
    // adapter takes the primary monitor, whichever that is later.
    if (const Rc<SwvkAdapter> Adapter = m_instance->enumAdapters(0U);
        m_adapters.empty() && Adapter != nullptr) {
      Logger::warn("D3D9InterfaceEx: No display is attached to the desktop");
      addAdapter(Adapter, {});
    }

    if (m_options.adapterGroups) {
      groupAdapters();
    }
  } else {
    const auto Count = static_cast<uint32t>(m_instance->adapterCount());

    for (uint32t i = 0U; i < Count; i++) {
      addAdapter(m_instance->enumAdapters(i), {});
    }
  }

  if (m_options.dpiAware) {
    Logger::info("Process set as DPI aware");
    ::SetProcessDPIAware();
  }

  if (m_is_extended) {
    Logger::info("The D3D9 interface is operating in D3D9Ex mode.");
  }

  if (m_options.shaderModel == 0U) [[unlikely]] {
    Logger::warn("WARNING! Fixed-function exclusive mode is enabled.");
  }
}

void D3D9InterfaceEx::addAdapter(const Rc<SwvkAdapter>& adapter, dakt::string displayName) {
  const auto Ordinal = static_cast<UINT>(m_adapters.size());

  m_adapters.push_back(makeRc<D3D9Adapter>(
    *m_instance, adapter, m_options, m_is_extended, Ordinal, dakt::move(displayName)));
}

void D3D9InterfaceEx::groupAdapters() {
  for (const Rc<D3D9Adapter>& adapter : m_adapters) {
    dakt::vector<D3D9Adapter*> group;

    for (const Rc<D3D9Adapter>& member : m_adapters) {
      if (member->getSwvkAdapter() == adapter->getSwvkAdapter()) {
        group.push_back(member.ptr());
      }
    }

    adapter->setAdapterGroup(dakt::move(group));
  }
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::QueryInterface(REFIID riid, void** ppvObject) -> HRESULT {
  if (ppvObject == nullptr) {
    return E_POINTER;
  }

  *ppvObject = nullptr;

  if (riid
      == __uuidof(IUnknown)
      || riid
      == __uuidof(IDirect3D9)
      || (m_is_extended && riid == __uuidof(IDirect3D9Ex))) {
    *ppvObject = ref<IDirect3D9Ex>(this);
    return S_OK;
  }

  if (logQueryInterfaceError(__uuidof(IDirect3D9), riid)) {
    Logger::warn("D3D9InterfaceEx::QueryInterface: Unknown interface query");
    Logger::warn(str::format(riid));
  }

  return E_NOINTERFACE;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::RegisterSoftwareDevice(void* /*pInitializeFunction*/)
  -> HRESULT {
  Logger::warn("D3D9InterfaceEx::RegisterSoftwareDevice: Stub");
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::GetAdapterCount() -> UINT {
  return static_cast<UINT>(m_adapters.size());
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::GetAdapterIdentifier(UINT adapter,
                                                             DWORD /*flags*/,
                                                             D3DADAPTER_IDENTIFIER9* pIdentifier)
  -> HRESULT {
  const D3D9Adapter* pAdapter = getAdapter(adapter);
  return pAdapter != nullptr ? pAdapter->getAdapterIdentifier(pIdentifier) : D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::GetAdapterModeCount(UINT adapter, D3DFORMAT format)
  -> UINT {
  const D3DDISPLAYMODEFILTER Filter = progressiveFilter(format);
  return GetAdapterModeCountEx(adapter, &Filter);
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::EnumAdapterModes(UINT            adapter,
                                                         D3DFORMAT       format,
                                                         UINT            mode,
                                                         D3DDISPLAYMODE* pMode) -> HRESULT {
  if (pMode == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  const D3DDISPLAYMODEFILTER Filter = progressiveFilter(format);
  D3DDISPLAYMODEEX           modeEx = emptyDisplayMode();
  const HRESULT              Result = EnumAdapterModesEx(adapter, &Filter, mode, &modeEx);

  if (SUCCEEDED(Result)) {
    *pMode = toDisplayMode(modeEx);
  }

  return Result;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::GetAdapterDisplayMode(UINT adapter, D3DDISPLAYMODE* pMode)
  -> HRESULT {
  if (pMode == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3DDISPLAYMODEEX modeEx = emptyDisplayMode();
  const HRESULT    Result = GetAdapterDisplayModeEx(adapter, &modeEx, nullptr);

  if (SUCCEEDED(Result)) {
    *pMode = toDisplayMode(modeEx);
  }

  return Result;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::CheckDeviceType(UINT adapter,
                                                        D3DDEVTYPE /*devType*/,
                                                        D3DFORMAT adapterFormat,
                                                        D3DFORMAT backBufferFormat,
                                                        BOOL      bWindowed) -> HRESULT {
  if (getAdapter(adapter) == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  return D3D9Adapter::checkDeviceType(
    enumerateFormat(adapterFormat), enumerateFormat(backBufferFormat), bWindowed != FALSE);
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::CheckDeviceFormat(UINT adapter,
                                                          D3DDEVTYPE /*deviceType*/,
                                                          D3DFORMAT       adapterFormat,
                                                          DWORD           usage,
                                                          D3DRESOURCETYPE rType,
                                                          D3DFORMAT       checkFormat) -> HRESULT {
  const D3D9Adapter* pAdapter = getAdapter(adapter);

  // D3DX calls this up to 40 times for each texture that it loads. Even with the question to the
  // driver that takes about 50 ns, so there is no cache.
  return pAdapter != nullptr
           ? pAdapter->checkDeviceFormat(
               enumerateFormat(adapterFormat), usage, rType, enumerateFormat(checkFormat))
           : D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE
D3D9InterfaceEx::CheckDeviceMultiSampleType(UINT adapter,
                                            D3DDEVTYPE /*deviceType*/,
                                            D3DFORMAT surfaceFormat,
                                            BOOL /*windowed*/,
                                            D3DMULTISAMPLE_TYPE multiSampleType,
                                            DWORD*              pQualityLevels) -> HRESULT {
  const D3D9Adapter* pAdapter = getAdapter(adapter);

  return pAdapter != nullptr ? pAdapter->checkDeviceMultiSampleType(
                                 enumerateFormat(surfaceFormat), multiSampleType, pQualityLevels)
                             : D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::CheckDepthStencilMatch(UINT adapter,
                                                               D3DDEVTYPE /*deviceType*/,
                                                               D3DFORMAT /*adapterFormat*/,
                                                               D3DFORMAT renderTargetFormat,
                                                               D3DFORMAT depthStencilFormat)
  -> HRESULT {
  const D3D9Adapter* pAdapter = getAdapter(adapter);

  return pAdapter != nullptr ? pAdapter->checkDepthStencilMatch(enumerateFormat(renderTargetFormat),
                                                                enumerateFormat(depthStencilFormat))
                             : D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::CheckDeviceFormatConversion(UINT adapter,
                                                                    D3DDEVTYPE /*deviceType*/,
                                                                    D3DFORMAT sourceFormat,
                                                                    D3DFORMAT targetFormat)
  -> HRESULT {
  if (getAdapter(adapter) == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  return D3D9Adapter::checkDeviceFormatConversion(enumerateFormat(sourceFormat),
                                                  enumerateFormat(targetFormat));
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::GetDeviceCaps(UINT       adapter,
                                                      D3DDEVTYPE deviceType,
                                                      D3DCAPS9*  pCaps) -> HRESULT {
  const D3D9Adapter* pAdapter = getAdapter(adapter);
  return pAdapter != nullptr ? pAdapter->getDeviceCaps(deviceType, pCaps) : D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::GetAdapterMonitor(UINT adapter) -> HMONITOR {
  const D3D9Adapter* pAdapter = getAdapter(adapter);
  return pAdapter != nullptr ? pAdapter->getMonitor() : nullptr;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::CreateDevice(UINT                   adapter,
                                                     D3DDEVTYPE             deviceType,
                                                     HWND                   hFocusWindow,
                                                     DWORD                  behaviorFlags,
                                                     D3DPRESENT_PARAMETERS* pPresentationParameters,
                                                     IDirect3DDevice9** ppReturnedDeviceInterface)
  -> HRESULT {
  if (ppReturnedDeviceInterface == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  IDirect3DDevice9Ex* pDevice = nullptr;
  const HRESULT       Result  = CreateDeviceEx(
    adapter, deviceType, hFocusWindow, behaviorFlags, pPresentationParameters, nullptr, &pDevice);

  *ppReturnedDeviceInterface = pDevice;
  return Result;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::GetAdapterModeCountEx(UINT                        adapter,
                                                              const D3DDISPLAYMODEFILTER* pFilter)
  -> UINT {
  D3D9Adapter* pAdapter = getAdapter(adapter);

  if (pAdapter == nullptr) {
    return 0U;
  }

  const dakt::scoped_lock Lock(m_mode_mutex);
  return pAdapter->getAdapterModeCountEx(pFilter);
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::EnumAdapterModesEx(UINT                        adapter,
                                                           const D3DDISPLAYMODEFILTER* pFilter,
                                                           UINT                        mode,
                                                           D3DDISPLAYMODEEX* pMode) -> HRESULT {
  D3D9Adapter* pAdapter = getAdapter(adapter);

  if (pAdapter == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  const dakt::scoped_lock Lock(m_mode_mutex);
  return pAdapter->enumAdapterModesEx(pFilter, mode, pMode);
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::GetAdapterDisplayModeEx(UINT                adapter,
                                                                D3DDISPLAYMODEEX*   pMode,
                                                                D3DDISPLAYROTATION* pRotation)
  -> HRESULT {
  const D3D9Adapter* pAdapter = getAdapter(adapter);

  return pAdapter != nullptr ? pAdapter->getAdapterDisplayModeEx(pMode, pRotation)
                             : D3DERR_INVALIDCALL;
}

auto STDMETHODCALLTYPE
D3D9InterfaceEx::CreateDeviceEx(UINT                   adapter,
                                D3DDEVTYPE             deviceType,
                                HWND                   hFocusWindow,
                                DWORD                  behaviorFlags,
                                D3DPRESENT_PARAMETERS* pPresentationParameters,
                                D3DDISPLAYMODEEX*      pFullscreenDisplayMode,
                                IDirect3DDevice9Ex**   ppReturnedDeviceInterface) -> HRESULT {
  constexpr DWORD kVertexProcessing = D3DCREATE_SOFTWARE_VERTEXPROCESSING
                                      | D3DCREATE_MIXED_VERTEXPROCESSING
                                      | D3DCREATE_HARDWARE_VERTEXPROCESSING;

  initReturnPtr(ppReturnedDeviceInterface);

  if (ppReturnedDeviceInterface == nullptr || pPresentationParameters == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (deviceType == D3DDEVTYPE_SW) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Creating a device with D3DCREATE_PUREDEVICE only works in conjunction with
  // D3DCREATE_HARDWARE_VERTEXPROCESSING on native drivers.
  if ((behaviorFlags & D3DCREATE_PUREDEVICE)
      != 0U
      && (behaviorFlags & D3DCREATE_HARDWARE_VERTEXPROCESSING)
      == 0U) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Neither D3DDEVTYPE_REF nor D3DDEVTYPE_NULLREF support HWVP, although they will accept these
  // flags as any regular D3DDEVTYPE_HAL device would.
  if (deviceType == D3DDEVTYPE_REF || deviceType == D3DDEVTYPE_NULLREF) [[unlikely]] {
    behaviorFlags &= ~(kVertexProcessing | D3DCREATE_PUREDEVICE);
    behaviorFlags |= D3DCREATE_SOFTWARE_VERTEXPROCESSING;
  }

  // Black Desert creates a D3DDEVTYPE_NULLREF device and expects it be created despite passing
  // invalid parameters.
  if (deviceType != D3DDEVTYPE_NULLREF) [[likely]] {
    const HRESULT Valid = validatePresentationParameters(pPresentationParameters, m_is_extended);

    if (FAILED(Valid)) [[unlikely]] {
      return Valid;
    }
  }

  D3D9Adapter* pAdapter = getAdapter(adapter);

  if (pAdapter == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  if ((behaviorFlags & D3DCREATE_ADAPTERGROUP_DEVICE) != 0U) {
    const HRESULT Valid =
      validateAdapterGroup(*pAdapter, deviceType, hFocusWindow, pPresentationParameters);

    if (FAILED(Valid)) [[unlikely]] {
      return Valid;
    }
  }

  if ((behaviorFlags & kVertexProcessing) != D3DCREATE_HARDWARE_VERTEXPROCESSING) {
    Logger::warn("D3D9InterfaceEx::CreateDeviceEx: Software vertex processing is not supported");
  }

  try {
    const Com<D3D9DeviceEx> Device =
      makeCom<D3D9DeviceEx>(*this,
                            *pAdapter,
                            deviceType,
                            hFocusWindow,
                            behaviorFlags,
                            pAdapter->getSwvkAdapter()->createDevice());

    if (pPresentationParameters->Windowed == FALSE) {
      activateFocusWindow(hFocusWindow != nullptr ? hFocusWindow
                                                  : pPresentationParameters->hDeviceWindow);
    }

    const HRESULT Result = Device->initialReset(pPresentationParameters, pFullscreenDisplayMode);

    if (FAILED(Result)) [[unlikely]] {
      return Result;
    }

    *ppReturnedDeviceInterface = ref(Device->getInterface());
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return D3DERR_NOTAVAILABLE;
  }

  return D3D_OK;
}

auto D3D9InterfaceEx::validateAdapterGroup(const D3D9Adapter&           adapter,
                                           D3DDEVTYPE                   deviceType,
                                           HWND                         focusWindow,
                                           const D3DPRESENT_PARAMETERS* parameters) const
  -> HRESULT {
  const dakt::vector<D3D9Adapter*>& group = adapter.getAdapterGroup();

  // Adapter group devices can only be created on the master adapter
  if (!group.empty() && group.front() != &adapter) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (group.size() <= 1U) {
    return D3D_OK;
  }

  if (deviceType != D3DDEVTYPE_NULLREF) [[likely]] {
    const HRESULT Valid =
      validateAdapterGroupParameters(focusWindow, {parameters, group.size()}, m_is_extended);

    if (FAILED(Valid)) [[unlikely]] {
      return Valid;
    }
  }

  Logger::info(str::format("D3D9InterfaceEx::CreateDeviceEx: Creating adapter group device with ",
                           group.size(),
                           " heads"));
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9InterfaceEx::GetAdapterLUID(UINT adapter, LUID* pLUID) -> HRESULT {
  const D3D9Adapter* pAdapter = getAdapter(adapter);
  return pAdapter != nullptr ? pAdapter->getAdapterLuid(pLUID) : D3DERR_INVALIDCALL;
}

auto D3D9InterfaceEx::validatePresentationParametersEx(const D3DPRESENT_PARAMETERS* parameters,
                                                       const D3DDISPLAYMODEEX*      fullscreenMode,
                                                       bool isExtended) noexcept -> HRESULT {
  if (parameters == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // The display mode must be there in full screen mode, and must not be there in windowed mode
  if ((parameters->Windowed == FALSE) != (fullscreenMode != nullptr)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // On extended devices, the back buffer dimensions must match the display mode when in full screen
  // mode.
  if (fullscreenMode
      != nullptr
      && (parameters->BackBufferWidth
          != fullscreenMode->Width
          || parameters->BackBufferHeight
          != fullscreenMode->Height)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return validatePresentationParameters(parameters, isExtended);
}

auto D3D9InterfaceEx::validatePresentationParameters(const D3DPRESENT_PARAMETERS* parameters,
                                                     bool isExtended) noexcept -> HRESULT {
  if (parameters == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const auto SwapEffect = static_cast<uint32t>(parameters->SwapEffect);
  const auto MaxSwapEffect =
    static_cast<uint32t>(isExtended ? D3DSWAPEFFECT_FLIPEX : D3DSWAPEFFECT_COPY);
  const UINT uiMaxBackBuffers =
    isExtended ? D3DPRESENT_BACK_BUFFERS_MAX_EX : D3DPRESENT_BACK_BUFFERS_MAX;

  if (SwapEffect == 0U || SwapEffect > MaxSwapEffect) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (parameters->BackBufferCount > uiMaxBackBuffers) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // D3DSWAPEFFECT_COPY can not be used with more than one back buffer
  if (parameters->SwapEffect == D3DSWAPEFFECT_COPY && parameters->BackBufferCount > 1U)
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  return isValidInterval(parameters->PresentationInterval, parameters->Windowed != FALSE)
           ? D3D_OK
           : D3DERR_INVALIDCALL;
}

auto D3D9InterfaceEx::validateAdapterGroupParameters(HWND focusWindow,
                                                     dakt::span<const D3DPRESENT_PARAMETERS> heads,
                                                     bool isExtended) noexcept -> HRESULT {
  // Head 0 falls back to the focus window, like the implicit swapchain does
  const auto GetWindow = [&](usize head) -> HWND {
    const HWND Window = heads[head].hDeviceWindow;
    return Window != nullptr || head != 0U ? Window : focusWindow;
  };

  for (usize i = 0U; i < heads.size(); i++) {
    const D3DPRESENT_PARAMETERS& head = heads[i];

    if (const HRESULT Valid = validatePresentationParameters(&head, isExtended); FAILED(Valid))
      [[unlikely]] {
      return Valid;
    }

    // Adapter group devices are fullscreen only
    if (head.Windowed != FALSE) [[unlikely]] {
      return D3DERR_INVALIDCALL;
    }

    // Every head needs its own device window
    const HWND Window = GetWindow(i);

    if (Window == nullptr) [[unlikely]] {
      return D3DERR_INVALIDCALL;
    }

    for (usize j = 0U; j < i; j++) {
      if (GetWindow(j) == Window) [[unlikely]] {
        return D3DERR_INVALIDCALL;
      }
    }

    // Auto depth stencils must match head 0, including the back buffer size and format
    const D3DPRESENT_PARAMETERS& first = heads.front();

    if (head.EnableAutoDepthStencil != first.EnableAutoDepthStencil) [[unlikely]] {
      return D3DERR_INVALIDCALL;
    }

    if (head.EnableAutoDepthStencil
        != FALSE
        && (head.AutoDepthStencilFormat
            != first.AutoDepthStencilFormat
            || head.BackBufferWidth
            != first.BackBufferWidth
            || head.BackBufferHeight
            != first.BackBufferHeight
            || head.BackBufferFormat
            != first.BackBufferFormat)) [[unlikely]] {
      return D3DERR_INVALIDCALL;
    }
  }

  return D3D_OK;
}

DAKTLIB_END_NAMESPACE_SWVK
