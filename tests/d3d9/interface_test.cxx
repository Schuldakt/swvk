/// @file interface_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the Direct3D 9 interface object on the fake driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <string_view>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/format.hxx>
#include <d3d9/format_table.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <log/log.hxx>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <util/error.hxx>
#include <util/library.hxx>
#include <util/singleton.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake            = test::fake::cmd;

constexpr UINT kNoAdapter = 1'000U;
constexpr auto kDevice    = D3DDEVTYPE_HAL;
constexpr auto kDisplay   = D3DFMT_X8R8G8B8;
constexpr UINT kWidth     = 640U;
constexpr UINT kHeight    = 480U;

/// @brief Every format can be sampled, and other things depend on its number
VKAPI_ATTR void VKAPI_CALL getFormatProperties(VkPhysicalDevice /*handle*/,
                                               VkFormat             format,
                                               VkFormatProperties2* out) {
  for (auto* pItem = static_cast<VkBaseOutStructure*>(out->pNext); pItem != nullptr;
       pItem       = pItem->pNext) {
    if (pItem->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
      const auto Number     = static_cast<uint32t>(format);
      auto&      properties = *static_cast<VkFormatProperties3*>(static_cast<void*>(pItem));

      properties.optimalTilingFeatures =
        VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT;
      properties.linearTilingFeatures = 0U;
      properties.bufferFeatures       = 0U;

      if (Number % 3U != 0U || format == VK_FORMAT_B8G8R8A8_UNORM) {
        properties.optimalTilingFeatures |= VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;
      }

      if (Number % 4U != 0U) {
        properties.optimalTilingFeatures |= VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT;
      }
    }
  }
}

VKAPI_ATTR auto VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name)
  -> PFN_vkVoidFunction {
  return dakt::string_view(name) == "vkGetPhysicalDeviceFormatProperties2"
           ? util::functionCast<PFN_vkVoidFunction>(&getFormatProperties)
           : fake::getInstanceProcAddr(instance, name);
}

auto createInterface(bool extended, const char* config = "") -> Com<D3D9InterfaceEx> {
  // Describes the physical device, which the second instance finds as well
  const Rc<SwvkDevice> First = fake::createDevice({});
  ::SetEnvironmentVariableA("SWVK_CONFIG", config);

  return makeCom<D3D9InterfaceEx>(
    extended, makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &getInstanceProcAddr));
}

/// @returns Parameters that every interface accepts, close to the ones of the game
auto createParameters() -> D3DPRESENT_PARAMETERS {
  return {
   .BackBufferWidth            = kWidth,
   .BackBufferHeight           = kHeight,
   .BackBufferFormat           = D3DFMT_A8R8G8B8,
   .BackBufferCount            = 1U,
   .MultiSampleType            = D3DMULTISAMPLE_NONE,
   .MultiSampleQuality         = 0U,
   .SwapEffect                 = D3DSWAPEFFECT_DISCARD,
   .hDeviceWindow              = ::GetDesktopWindow(),
   .Windowed                   = TRUE,
   .EnableAutoDepthStencil     = TRUE,
   .AutoDepthStencilFormat     = D3DFMT_D24S8,
   .Flags                      = 0U,
   .FullScreen_RefreshRateInHz = 0U,
   .PresentationInterval       = D3DPRESENT_INTERVAL_IMMEDIATE,
  };
}

void checkObject(test::Checker& checker) {
  for (const bool bExtended : {false, true}) {
    const Com<D3D9InterfaceEx> Interface = createInterface(bExtended);

    for (const IID& id : {__uuidof(IUnknown), __uuidof(IDirect3D9)}) {
      void* pObject = nullptr;
      checker.check(Interface->QueryInterface(id, &pObject)
                      == S_OK
                      && pObject
                      == static_cast<IDirect3D9Ex*>(Interface.ptr()),
                    "supported interface");
      checker.check(Interface->Release() == 1U, "the query took a reference");
    }

    void* pObject = &checker;
    checker.check(Interface->QueryInterface(__uuidof(IDirect3D9Ex), &pObject)
                    == (bExtended ? S_OK : E_NOINTERFACE)
                    && (pObject != nullptr)
                    == bExtended,
                  "the Ex interface");

    if (pObject != nullptr) {
      Interface->Release();
    }

    pObject = &checker;
    checker.check(Interface->QueryInterface(__uuidof(IDirect3DDevice9), &pObject)
                    == E_NOINTERFACE
                    && pObject
                    == nullptr,
                  "unknown interface");
    checker.check(Interface->QueryInterface(__uuidof(IUnknown), nullptr) == E_POINTER, "no output");

    checker.check(Interface->RegisterSoftwareDevice(nullptr) == D3D_OK, "software device");
    // One adapter for each display of the desktop, all of the one device, and one without any
    const auto Displays = static_cast<UINT>(dakt::max<usize>(wsi::enumDisplays(true).size(), 1U));
    checker.check(Interface->GetAdapterCount() == Displays, "one adapter for each display");
    checker.check(
      Interface->isExtended() == bExtended && Interface->getAdapter(0U)->isExtended() == bExtended,
      "the adapter knows the kind of interface");
  }

  checker.check(fake::isClean(), "nothing is left");
}

/// @brief Every method that takes the number of an adapter rejects one that does not exist
void checkAdapterNumbers(test::Checker& checker) {
  const Com<D3D9InterfaceEx> Interface  = createInterface(false);

  D3DADAPTER_IDENTIFIER9     identifier = {};
  D3DDISPLAYMODE             mode       = {};
  D3DPRESENT_PARAMETERS      parameters = createParameters();
  LUID                       luid       = {};
  IDirect3DDevice9*          pDevice    = nullptr;

  const auto                 Results    = dakt::to_array<HRESULT>({
   Interface->GetAdapterIdentifier(kNoAdapter, 0U, &identifier),
   Interface->EnumAdapterModes(kNoAdapter, kDisplay, 0U, &mode),
   Interface->GetAdapterDisplayMode(kNoAdapter, &mode),
   Interface->CheckDeviceType(kNoAdapter, kDevice, kDisplay, kDisplay, TRUE),
   Interface->CheckDeviceFormat(
     kNoAdapter, kDevice, kDisplay, 0U, D3DRTYPE_TEXTURE, D3DFMT_A8R8G8B8),
   Interface->CheckDeviceMultiSampleType(
     kNoAdapter, kDevice, D3DFMT_A8R8G8B8, TRUE, D3DMULTISAMPLE_NONE, nullptr),
   Interface->CheckDepthStencilMatch(kNoAdapter, kDevice, kDisplay, D3DFMT_A8R8G8B8, D3DFMT_D24S8),
   Interface->CheckDeviceFormatConversion(kNoAdapter, kDevice, kDisplay, kDisplay),
   Interface->GetDeviceCaps(kNoAdapter, kDevice, nullptr),
   Interface->GetAdapterDisplayModeEx(kNoAdapter, nullptr, nullptr),
   Interface->GetAdapterLUID(kNoAdapter, &luid),
   Interface->CreateDevice(
     kNoAdapter, kDevice, nullptr, D3DCREATE_HARDWARE_VERTEXPROCESSING, &parameters, &pDevice),
  });

  for (const HRESULT Result : Results) {
    checker.check(Result == D3DERR_INVALIDCALL, "adapter that does not exist");
  }

  checker.check(Interface->GetAdapterModeCount(kNoAdapter, kDisplay)
                  == 0U
                  && Interface->GetAdapterMonitor(kNoAdapter)
                  == nullptr
                  && Interface->getAdapter(kNoAdapter)
                  == nullptr,
                "adapter that does not exist");
}

void checkQueries(test::Checker& checker) {
  const Com<D3D9InterfaceEx> Interface = createInterface(false);

  checker.check(Interface->CheckDeviceType(0U, kDevice, kDisplay, D3DFMT_A8R8G8B8, TRUE)
                  == D3D_OK
                  && Interface->CheckDeviceType(0U, kDevice, kDisplay, D3DFMT_A2R10G10B10, TRUE)
                  == D3DERR_NOTAVAILABLE,
                "device type");

  DWORD dwLevels = 0U;
  checker.check(Interface->CheckDeviceMultiSampleType(
                  0U, kDevice, D3DFMT_A8R8G8B8, TRUE, D3DMULTISAMPLE_NONE, &dwLevels)
                  == D3D_OK
                  && dwLevels
                  == 1U
                  && Interface->CheckDeviceMultiSampleType(
                    0U, kDevice, D3DFMT_UNKNOWN, TRUE, D3DMULTISAMPLE_NONE, nullptr)
                  == D3DERR_INVALIDCALL,
                "sample count");

  checker.check(
    Interface->CheckDeviceFormatConversion(0U, kDevice, D3DFMT_A8R8G8B8, D3DFMT_X8R8G8B8)
      == D3D_OK
      && Interface->CheckDeviceFormatConversion(0U, kDevice, D3DFMT_A8R8G8B8, D3DFMT_DXT1)
      == D3DERR_NOTAVAILABLE,
    "format conversion");
  checker.check(
    Interface->CheckDepthStencilMatch(0U, kDevice, kDisplay, D3DFMT_A8R8G8B8, D3DFMT_A8R8G8B8)
      == D3DERR_NOTAVAILABLE,
    "a color format is not a depth format");

  checker.check(Interface->GetDeviceCaps(0U, kDevice, nullptr)
                  == D3DERR_INVALIDCALL
                  && Interface->GetAdapterIdentifier(0U, 0U, nullptr)
                  == D3DERR_INVALIDCALL
                  && Interface->GetAdapterLUID(0U, nullptr)
                  == D3DERR_INVALIDCALL
                  && Interface->GetAdapterDisplayMode(0U, nullptr)
                  == D3DERR_INVALIDCALL
                  && Interface->EnumAdapterModes(0U, kDisplay, 0U, nullptr)
                  == D3DERR_INVALIDCALL,
                "no output");
}

/// @brief The methods without a filter list what those with one do
void checkModes(test::Checker& checker) {
  const Com<D3D9InterfaceEx>     Interface = createInterface(true);

  constexpr D3DDISPLAYMODEFILTER kFilter   = {
   .Size             = sizeof(D3DDISPLAYMODEFILTER),
   .Format           = D3DFMT_X8R8G8B8,
   .ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE,
  };

  const UINT uiCount = Interface->GetAdapterModeCount(0U, kDisplay);
  checker.check(uiCount == Interface->GetAdapterModeCountEx(0U, &kFilter), "number of modes");

  for (UINT i = 0U; i <= uiCount; i++) {
    D3DDISPLAYMODE   mode   = {};
    D3DDISPLAYMODEEX modeEx = {.Size             = sizeof(D3DDISPLAYMODEEX),
                               .Width            = 0U,
                               .Height           = 0U,
                               .RefreshRate      = 0U,
                               .Format           = D3DFMT_UNKNOWN,
                               .ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE};
    const HRESULT    Result = Interface->EnumAdapterModes(0U, kDisplay, i, &mode);

    checker.check(Result
                    == (i < uiCount ? D3D_OK : D3DERR_INVALIDCALL)
                    && Result
                    == Interface->EnumAdapterModesEx(0U, &kFilter, i, &modeEx),
                  "result of the enumeration");
    checker.check(mode.Width
                    == modeEx.Width
                    && mode.Height
                    == modeEx.Height
                    && mode.RefreshRate
                    == modeEx.RefreshRate
                    && mode.Format
                    == modeEx.Format,
                  "mode");
  }

  checker.check(Interface->GetAdapterModeCount(0U, D3DFMT_A8R8G8B8) == 0U,
                "a format that no display has");
}

/// @brief Other formats from several threads must not disturb an enumeration
void checkModesOnThreads(test::Checker& checker) {
  constexpr int              kRounds   = 200;

  const Com<D3D9InterfaceEx> Interface = createInterface(false);
  const UINT                 uiFirst   = Interface->GetAdapterModeCount(0U, kDisplay);
  const UINT                 uiSecond  = Interface->GetAdapterModeCount(0U, D3DFMT_A2R10G10B10);
  dakt::array<bool, 2>       equal     = {true, true};

  const auto Count = [&Interface](D3DFORMAT format, UINT expected, bool& result) -> void {
    for (int i = 0; i < kRounds; i++) {
      D3DDISPLAYMODE mode = {};
      result              = result && Interface->GetAdapterModeCount(0U, format) == expected;
      // May fail or not, but has to come back
      result              = SUCCEEDED(Interface->EnumAdapterModes(0U, format, 0U, &mode)) || result;
    }
  };

  Thread first([&]() -> void { Count(kDisplay, uiFirst, equal.front()); });
  Thread second([&]() -> void { Count(D3DFMT_A2R10G10B10, uiSecond, equal.back()); });
  first.join();
  second.join();

  checker.check(equal.front() && equal.back(), "modes on two threads");
}

/// @brief All formats, with every combination of the flags that mean something
void checkFormats(test::Checker& checker) {
  constexpr auto             kFlags    = dakt::to_array<DWORD>({
   D3DUSAGE_RENDERTARGET,
   D3DUSAGE_DEPTHSTENCIL,
   D3DUSAGE_DYNAMIC,
   D3DUSAGE_AUTOGENMIPMAP,
   D3DUSAGE_DMAP,
   D3DUSAGE_QUERY_SRGBREAD,
   D3DUSAGE_QUERY_SRGBWRITE,
   D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING,
   // Does not exist
   DWORD{1U} << 31U,
  });
  constexpr uint32t          kTypes    = 9U;

  const Com<D3D9InterfaceEx> Interface = createInterface(false);
  const D3D9Adapter&         adapter   = *Interface->getAdapter(0U);

  for (const D3DFORMAT AdapterFormat :
       {D3DFMT_X8R8G8B8, D3DFMT_R5G6B5, D3DFMT_A8, D3DFMT_UNKNOWN}) {
    for (const test::FormatRow& row : test::kFormatRows) {
      for (uint32t combination = 0U; combination < 1U << kFlags.size(); combination++) {
        DWORD dwUsage = 0U;

        for (usize i = 0U; i < kFlags.size(); i++) {
          dwUsage |= (combination & (1U << i)) != 0U ? kFlags[i] : 0U;
        }

        for (uint32t type = 0U; type < kTypes; type++) {
          const auto    Type     = dakt::bit_cast<D3DRESOURCETYPE>(type);
          const auto    Format   = dakt::bit_cast<D3DFORMAT>(row.format);
          const HRESULT Expected = adapter.checkDeviceFormat(
            enumerateFormat(AdapterFormat), dwUsage, Type, enumerateFormat(Format));

          checker.check(
            Interface->CheckDeviceFormat(0U, kDevice, AdapterFormat, dwUsage, Type, Format)
              == Expected,
            "answer of the adapter");
        }
      }
    }
  }
}

auto isValid(const D3DPRESENT_PARAMETERS& parameters, bool extended = false) -> bool {
  return D3D9InterfaceEx::validatePresentationParameters(&parameters, extended) == D3D_OK;
}

void checkParameters(test::Checker& checker) {
  constexpr auto        kIntervals           = dakt::to_array<UINT>({
   D3DPRESENT_INTERVAL_DEFAULT,
   D3DPRESENT_INTERVAL_ONE,
   D3DPRESENT_INTERVAL_IMMEDIATE,
   D3DPRESENT_INTERVAL_TWO,
   D3DPRESENT_INTERVAL_THREE,
   D3DPRESENT_INTERVAL_FOUR,
   D3DPRESENT_INTERVAL_ONE | D3DPRESENT_INTERVAL_TWO,
  });
  constexpr usize       kWindowedIntervals   = 3U;
  constexpr usize       kFullscreenIntervals = 6U;

  D3DPRESENT_PARAMETERS parameters           = createParameters();
  checker.check(isValid(parameters) && isValid(parameters, true), "parameters of the game");
  checker.check(D3D9InterfaceEx::validatePresentationParameters(nullptr, false)
                  == D3DERR_INVALIDCALL,
                "no parameters");

  constexpr uint32t kMaxSwapEffect = 6U;

  for (uint32t effect = 0U; effect <= kMaxSwapEffect; effect++) {
    parameters.SwapEffect = dakt::bit_cast<D3DSWAPEFFECT>(effect);
    checker.check(isValid(parameters) == (effect >= 1U && effect <= 3U), "swap effect");
    checker.check(isValid(parameters, true) == (effect >= 1U && effect < kMaxSwapEffect),
                  "swap effect of an Ex interface");
  }

  parameters = createParameters();

  for (UINT count = 0U; count <= D3DPRESENT_BACK_BUFFERS_MAX_EX + 1U; count++) {
    parameters.BackBufferCount = count;
    parameters.SwapEffect      = D3DSWAPEFFECT_FLIP;
    checker.check(isValid(parameters) == (count <= D3DPRESENT_BACK_BUFFERS_MAX), "back buffers");
    checker.check(isValid(parameters, true) == (count <= D3DPRESENT_BACK_BUFFERS_MAX_EX),
                  "back buffers of an Ex interface");

    parameters.SwapEffect = D3DSWAPEFFECT_COPY;
    checker.check(isValid(parameters) == (count <= 1U), "back buffers to copy from");
  }

  parameters = createParameters();

  for (usize i = 0U; i < kIntervals.size(); i++) {
    parameters.PresentationInterval = kIntervals[i];
    parameters.Windowed             = TRUE;
    checker.check(isValid(parameters) == (i < kWindowedIntervals), "windowed interval");
    parameters.Windowed = FALSE;
    checker.check(isValid(parameters) == (i < kFullscreenIntervals), "full screen interval");
  }
}

void checkParametersEx(test::Checker& checker) {
  D3DPRESENT_PARAMETERS parameters = createParameters();
  D3DDISPLAYMODEEX      mode       = {.Size             = sizeof(D3DDISPLAYMODEEX),
                                      .Width            = kWidth,
                                      .Height           = kHeight,
                                      .RefreshRate      = 0U,
                                      .Format           = D3DFMT_X8R8G8B8,
                                      .ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE};

  const auto            Check      = [&](const D3DDISPLAYMODEEX* fullscreenMode) -> bool {
    return D3D9InterfaceEx::validatePresentationParametersEx(&parameters, fullscreenMode, true)
           == D3D_OK;
  };

  checker.check(Check(nullptr) && !Check(&mode), "windowed");
  parameters.Windowed = FALSE;
  checker.check(!Check(nullptr) && Check(&mode), "full screen");
  mode.Width += 1U;
  checker.check(!Check(&mode), "another width");
  mode.Width   = kWidth;
  mode.Height += 1U;
  checker.check(!Check(&mode), "another height");
  checker.check(D3D9InterfaceEx::validatePresentationParametersEx(nullptr, nullptr, true)
                  == D3DERR_INVALIDCALL,
                "no parameters");
}

void checkAdapterGroups(test::Checker& checker) {
  using Heads         = dakt::array<D3DPRESENT_PARAMETERS, 2>;

  const auto Validate = [](const Heads& heads, HWND focusWindow) -> bool {
    return D3D9InterfaceEx::validateAdapterGroupParameters(focusWindow, heads, false) == D3D_OK;
  };

  const HWND Focus = ::GetDesktopWindow();
  const HWND Other = ::GetShellWindow();
  Heads      valid = {createParameters(), createParameters()};

  for (D3DPRESENT_PARAMETERS& head : valid) {
    head.Windowed = FALSE;
  }

  valid.front().hDeviceWindow = nullptr;
  valid.back().hDeviceWindow  = Other;

  // There is no shell window in a service session
  if (Other == nullptr) {
    return;
  }

  checker.check(Validate(valid, Focus), "two heads, the first with the focus window");
  checker.check(!Validate(valid, nullptr), "no window");
  checker.check(!Validate(valid, Other), "the same window twice");

  const auto Changed = [&](auto change) -> bool {
    Heads heads = valid;
    change(heads.back());
    return Validate(heads, Focus);
  };

  checker.check(!Changed([](auto& head) -> void { head.hDeviceWindow = nullptr; }),
                "only the first head can use the focus window");
  checker.check(!Changed([](auto& head) -> void { head.Windowed = TRUE; }), "windowed");
  checker.check(!Changed([](auto& head) -> void { head.EnableAutoDepthStencil = FALSE; }),
                "depth buffer for one head");
  checker.check(!Changed([](auto& head) -> void { head.AutoDepthStencilFormat = D3DFMT_D16; }),
                "another depth format");
  checker.check(!Changed([](auto& head) -> void { head.BackBufferWidth = kHeight; }),
                "another width");
  checker.check(!Changed([](auto& head) -> void { head.BackBufferHeight = kWidth; }),
                "another height");
  checker.check(!Changed([](auto& head) -> void { head.BackBufferFormat = D3DFMT_X8R8G8B8; }),
                "another format");

  for (D3DPRESENT_PARAMETERS& head : valid) {
    head.EnableAutoDepthStencil = FALSE;
  }

  checker.check(Changed([](auto& head) -> void { head.BackBufferWidth = kHeight; }),
                "another width without depth buffers");
}

void checkCreateDevice(test::Checker& checker) {
  constexpr DWORD            kHardware  = D3DCREATE_HARDWARE_VERTEXPROCESSING;

  const Com<D3D9InterfaceEx> Interface  = createInterface(false);
  D3DPRESENT_PARAMETERS      parameters = createParameters();
  IDirect3DDevice9*          pDevice    = nullptr;

  checker.check(Interface->CreateDevice(0U, kDevice, nullptr, kHardware, &parameters, nullptr)
                  == D3DERR_INVALIDCALL,
                "no output");
  checker.check(Interface->CreateDevice(0U, kDevice, nullptr, kHardware, nullptr, &pDevice)
                  == D3DERR_INVALIDCALL,
                "no parameters");
  checker.check(
    Interface->CreateDevice(0U, D3DDEVTYPE_SW, nullptr, kHardware, &parameters, &pDevice)
      == D3DERR_INVALIDCALL,
    "software device");
  checker.check(Interface->CreateDevice(0U,
                                        kDevice,
                                        nullptr,
                                        D3DCREATE_PUREDEVICE | D3DCREATE_SOFTWARE_VERTEXPROCESSING,
                                        &parameters,
                                        &pDevice)
                  == D3DERR_INVALIDCALL,
                "pure device with software vertex processing");

  parameters.SwapEffect = D3DSWAPEFFECT_FLIPEX;
  checker.check(Interface->CreateDevice(0U, kDevice, nullptr, kHardware, &parameters, &pDevice)
                  == D3DERR_INVALIDCALL
                  && pDevice
                  == nullptr,
                "swap effect that only an Ex interface has");
  checker.check(fake::isClean(), "no device was created for any of these");

  // The devices of the backend and of the frontend are created. This fake driver has no surfaces,
  // so there cannot be a swap chain, which must not leave anything behind. swapchain_test.cxx has a
  // driver with surfaces.
  parameters = createParameters();
  checker.check(Interface->CreateDevice(0U, kDevice, nullptr, kHardware, &parameters, &pDevice)
                  == D3DERR_NOTAVAILABLE
                  && pDevice
                  == nullptr,
                "no swap chain");
  checker.check(fake::isClean(), "the device was destroyed");
  checker.check(Interface->AddRef() == 2U, "the device released the interface");

  // Takes over the reference
  Com<D3D9InterfaceEx> second;
  *(&second) = Interface.ptr();
}

/// @brief Throws the first time
struct Unreliable : RcObject {
    Unreliable() {
      static bool failed = false;

      if (!failed) {
        failed = true;
        throw SwvkError("not this time");
      }
    }
};

/// @brief An instance that could not be created must not count as one
void checkFailedInstance(test::Checker& checker) {
  Singleton<Unreliable> singleton;
  bool                  threw = false;

  try {
    checker.check(singleton.acquire() == nullptr, "not reached");
  } catch (const SwvkError&) {
    threw = true;
  }

  checker.check(threw && singleton.acquire() != nullptr, "the second user creates the object");
}

auto run() -> int {
  test::Checker checker;
  fake::install();

  checkObject(checker);
  checkAdapterNumbers(checker);
  checkQueries(checker);
  checkModes(checker);
  checkModesOnThreads(checker);
  checkFormats(checker);
  checkParameters(checker);
  checkParametersEx(checker);
  checkAdapterGroups(checker);
  checkCreateDevice(checker);
  checkFailedInstance(checker);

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
