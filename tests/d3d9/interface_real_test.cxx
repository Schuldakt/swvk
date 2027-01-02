/// @file interface_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Asks the interface what the game asks, on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <format>
#include <iostream>
#include <span>
#include <string_view>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9/interface.hxx>
#include <d3d9/interface_queries.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/instance.hxx>
#include <vulkan/util.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

constexpr auto kDevice  = D3DDEVTYPE_HAL;
constexpr auto kDisplay = D3DFMT_X8R8G8B8;

void           checkFormats(test::Checker& checker, IDirect3D9& d3d9) {
  usize differences = 0U;

  for (const test::FormatQuery& query : test::kFormatQueries) {
    checker.check(
      d3d9.CheckDeviceFormat(0U, kDevice, kDisplay, query.usage, query.type, query.format)
        == query.port,
      "CheckDeviceFormat");

    differences += query.port != query.microsoft ? 1U : 0U;
  }

  dakt::cout << dakt::format("{} of {} answers of CheckDeviceFormat are not Microsoft's\n",
                             differences,
                             test::kFormatQueries.size());
}

void checkSamples(test::Checker& checker, IDirect3D9& d3d9) {
  for (const test::SampleQuery& query : test::kSampleQueries) {
    for (const BOOL bWindowed : {FALSE, TRUE}) {
      DWORD dwLevels = 0U;
      checker.check(d3d9.CheckDeviceMultiSampleType(
                      0U, kDevice, query.format, bWindowed, query.samples, &dwLevels)
                      == query.result
                      && dwLevels
                      == 1U,
                    "CheckDeviceMultiSampleType");
    }
  }
}

template <typename T>
void checkFields(test::Checker&                       checker,
                 const D3DCAPS9&                      caps,
                 dakt::span<const test::CapsField<T>> fields) {
  for (const test::CapsField<T>& field : fields) {
    checker.check(caps.*field.member == field.port, field.name);

    if (field.port != field.microsoft) {
      dakt::cout << dakt::format(
        "  {}: {}, Microsoft's is {}\n", field.name, field.port, field.microsoft);
    }
  }
}

/// @returns The number of adapters there should be: one for each display, and one without any
auto displayCount() -> UINT {
  return static_cast<UINT>(dakt::max<usize>(wsi::enumDisplays(true).size(), 1U));
}

void checkCaps(test::Checker& checker, IDirect3D9& d3d9) {
  auto caps = dakt::bit_cast<D3DCAPS9>(dakt::array<uint8t, sizeof(D3DCAPS9)>{});
  checker.check(d3d9.GetDeviceCaps(0U, kDevice, &caps) == D3D_OK, "GetDeviceCaps");

  checkFields<DWORD>(checker, caps, test::kCapsFields);
  checkFields<float>(checker, caps, test::kFloatCapsFields);

  checker.check(caps.DeviceType == kDevice && caps.AdapterOrdinal == 0U, "adapter of the caps");
  // The group has the displays of the same graphics card, which is all of them at most
  checker.check(caps.MasterAdapterOrdinal
                  == 0U
                  && caps.AdapterOrdinalInGroup
                  == 0U
                  && caps.NumberOfAdaptersInGroup
                  >= 1U
                  && caps.NumberOfAdaptersInGroup
                  <= displayCount(),
                "adapter group of the caps");
  checker.check(caps.VS20Caps.Caps
                  == D3DVS20CAPS_PREDICATION
                  && caps.VS20Caps.DynamicFlowControlDepth
                  == D3DVS20_MAX_DYNAMICFLOWCONTROLDEPTH
                  && caps.VS20Caps.NumTemps
                  == D3DVS20_MAX_NUMTEMPS
                  && caps.VS20Caps.StaticFlowControlDepth
                  == D3DVS20_MAX_STATICFLOWCONTROLDEPTH,
                "vertex shader 2.0, as Microsoft's");
  checker.check(caps.PS20Caps.DynamicFlowControlDepth
                  == D3DPS20_MAX_DYNAMICFLOWCONTROLDEPTH
                  && caps.PS20Caps.NumTemps
                  == D3DPS20_MAX_NUMTEMPS
                  && caps.PS20Caps.StaticFlowControlDepth
                  == D3DPS20_MAX_STATICFLOWCONTROLDEPTH
                  && caps.PS20Caps.NumInstructionSlots
                  == D3DPS20_MAX_NUMINSTRUCTIONSLOTS,
                "pixel shader 2.0, as Microsoft's");
}

/// @brief The other questions, whose answers depend on the machine
void checkAdapter(test::Checker& checker, IDirect3D9& d3d9, const SwvkAdapterInfo& info) {
  checker.check(d3d9.GetAdapterCount() == displayCount(), "one adapter for each display");
  checker.check(d3d9.GetAdapterMonitor(0U) != nullptr, "monitor");

  for (const BOOL bWindowed : {FALSE, TRUE}) {
    checker.check(d3d9.CheckDeviceType(0U, kDevice, kDisplay, D3DFMT_A8R8G8B8, bWindowed) == D3D_OK,
                  "CheckDeviceType");
  }

  checker.check(d3d9.CheckDepthStencilMatch(0U, kDevice, kDisplay, D3DFMT_A8R8G8B8, D3DFMT_D24S8)
                  == D3D_OK,
                "CheckDepthStencilMatch");

  D3DADAPTER_IDENTIFIER9 identifier = {};
  checker.check(d3d9.GetAdapterIdentifier(0U, 0U, &identifier) == D3D_OK, "GetAdapterIdentifier");
  checker.check(identifier.VendorId
                  == info.vendorId
                  && identifier.DeviceId
                  == info.deviceId
                  && vk::fixedString(identifier.Description)
                  == info.deviceName
                  && identifier.WHQLLevel
                  == 0U,
                "vendor, device, name and level are Microsoft's");

  D3DDISPLAYMODE current = {};
  checker.check(d3d9.GetAdapterDisplayMode(0U, &current) == D3D_OK && current.Format == kDisplay,
                "GetAdapterDisplayMode");

  const UINT uiCount = d3d9.GetAdapterModeCount(0U, kDisplay);
  bool       listed  = false;

  for (UINT i = 0U; i < uiCount; i++) {
    D3DDISPLAYMODE mode = {};
    checker.check(
      d3d9.EnumAdapterModes(0U, kDisplay, i, &mode) == D3D_OK && mode.Format == kDisplay,
      "EnumAdapterModes");
    listed = listed
             || (mode.Width
                 == current.Width
                 && mode.Height
                 == current.Height
                 && mode.RefreshRate
                 == current.RefreshRate);
  }

  // The list can be empty and the rate unknown while no monitor is awake
  checker.check(listed || uiCount == 0U || current.RefreshRate == 0U,
                "the current mode is one of the list");
}

/// @brief Measures the calls that D3DX makes for each texture
void measure(IDirect3D9& d3d9) {
  using Clock           = dakt::chrono::steady_clock;

  constexpr int kRounds = 1'000;
  usize         failed  = 0U;
  const auto    Start   = Clock::now();

  for (int i = 0; i < kRounds; i++) {
    for (const test::FormatQuery& query : test::kFormatQueries) {
      const HRESULT Result =
        d3d9.CheckDeviceFormat(0U, kDevice, kDisplay, query.usage, query.type, query.format);
      failed += FAILED(Result) ? 1U : 0U;
    }
  }

  const auto Time  = dakt::chrono::nanoseconds(Clock::now() - Start).count();
  const auto Calls = static_cast<int64t>(kRounds * test::kFormatQueries.size());
  dakt::cout << dakt::format(
    "CheckDeviceFormat takes {} ns, {} of {} calls failed\n", Time / Calls, failed, Calls);
}

void run(test::Checker& checker) {
  constexpr uint32t      kNvidia = 0x10DEU;
  test::real::RealDevice real(checker);

  {
    const Com<D3D9InterfaceEx> Interface = makeCom<D3D9InterfaceEx>(false, real.instance());
    const SwvkAdapterInfo&     info      = real.adapter()->info();

    checkAdapter(checker, *Interface.ptr(), info);
    checkCaps(checker, *Interface.ptr());

    if (info.vendorId == kNvidia) {
      checkFormats(checker, *Interface.ptr());
      checkSamples(checker, *Interface.ptr());
    } else {
      dakt::cout << "The answers about formats are those of a graphics card of NVIDIA\n";
    }
  }

  real.finish();

  // Without the validation layer, which also sees these calls
  ::SetEnvironmentVariableA("SWVK_DEBUG", "");
  const Com<D3D9InterfaceEx> Interface =
    makeCom<D3D9InterfaceEx>(false, makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9));
  measure(*Interface.ptr());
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
