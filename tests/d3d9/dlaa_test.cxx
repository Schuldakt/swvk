/// @file dlaa_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks when the device has the DLAA analysis, and its frames, on the fake driver
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <array>
#include <cstdlib>
#include <memory>
#include <string_view>

#include <com/include.hxx>
#include <config/config.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_access.hxx>
#include <d3d9/dlaa.hxx>
#include <d3d9/dlaa_frame.hxx>
#include <d3d9/dlaa_log.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <d3d9/swapchain_setup.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/cs.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace test::d3d9 {

struct Dlaa {
    using Type = dakt::unique_ptr<D3D9Dlaa> D3D9DeviceEx::*;
    friend auto                             memberOf(Dlaa tag) noexcept -> Type;
};

template struct Expose<Dlaa, &D3D9DeviceEx::m_dlaa>;

} // namespace test::d3d9

namespace {

using test::present9::World;

auto dlaaOf(const World& world) -> D3D9Dlaa* {
  return (world.device()->*memberOf(test::d3d9::Dlaa{})).get();
}

void checkPhases(test::Checker& checker) {
  struct Case {
      const char* value  = nullptr;
      uint32t     result = 0U;
  };

  static constexpr auto kCases = dakt::to_array<Case>({
   {     .value = "",    .result = 16U},
   {    .value = "0",     .result = 0U},
   {   .value = "32",    .result = 32U},
   {   .value = "-1",     .result = 0U},
   {.value = "99999", .result = 1'024U},
  });

  checker.check(D3D9Options(nullptr, Config()).dlaaJitterPhases == kCases.front().result,
                "the usual number of phases");

  for (const Case& entry : kCases) {
    Config config;
    config.setOption("d3d9.dlaaJitterPhases", entry.value);
    checker.check(D3D9Options(nullptr, config).dlaaJitterPhases == entry.result, "phases");
  }
}

void checkOptions(test::Checker& checker) {
  struct Case {
      const char*   value  = nullptr;
      D3D9DlaaDebug result = D3D9DlaaDebug::kNone;
  };

  static constexpr auto kCases = dakt::to_array<Case>({
   {      .value = "",   .result = D3D9DlaaDebug::kNone},
   { .value = "depth",  .result = D3D9DlaaDebug::kDepth},
   {.value = "Camera", .result = D3D9DlaaDebug::kCamera},
   { .value = "state",  .result = D3D9DlaaDebug::kState},
   {.value = "motion", .result = D3D9DlaaDebug::kMotion},
   {  .value = "True",   .result = D3D9DlaaDebug::kNone},
  });

  const D3D9Options     Default(nullptr, Config());
  checker.check(!D3D9Dlaa::isNeeded(Default, false), "off without the DLL");
  checker.check(D3D9Dlaa::isNeeded(Default, true) && D3D9Dlaa::isWanted(Default, true),
                "on with the DLL");

  for (const Case& entry : kCases) {
    Config config;
    config.setOption("d3d9.dlaaDebug", entry.value);

    const D3D9Options Options(nullptr, config);
    checker.check(Options.dlaaDebug == entry.result, "the name of a view");
    checker.check(D3D9Dlaa::isNeeded(Options, false) == (entry.result != D3D9DlaaDebug::kNone),
                  "needed");
    checker.check(!D3D9Dlaa::isWanted(Options, false), "a view alone is no DLAA");
  }

  Config config;
  config.setOption("d3d9.dlaa", "True");
  checker.check(D3D9Dlaa::isNeeded(D3D9Options(nullptr, config), false), "needed for DLAA");

  Config off;
  off.setOption("d3d9.dlaa", "False");
  checker.check(!D3D9Dlaa::isNeeded(D3D9Options(nullptr, off), true), "off in spite of the DLL");
}

/// @brief Without an option there is nothing that a call could reach
void checkInert(test::Checker& checker) {
  World world;
  checker.check(world.create() == D3D_OK && dlaaOf(world) == nullptr, "no analysis");

  D3DPRESENT_PARAMETERS parameters = world.parameters();
  checker.check(world.present() == D3D_OK && world->Reset(&parameters) == D3D_OK, "other calls");
  checker.check(dlaaOf(world) == nullptr, "still none");
  world.destroy();
}

/// @brief The bars of the debug views need a driver that can clear images, so they are off here
void checkFrames(test::Checker& checker) {
  constexpr uint64t kFrames = 3U;

  World             world("d3d9.dlaa = True; d3d9.dlaaEvaluate = False");
  checker.check(world.create() == D3D_OK, "a device");

  D3D9Dlaa* pDlaa = dlaaOf(world);

  if (pDlaa == nullptr) {
    checker.check(false, "the analysis");
    return;
  }

  for (uint64t i = 0U; i < kFrames; i++) {
    checker.check(world.present() == D3D_OK, "a frame");
  }

  // The frame that follows a reset has to know the new back buffer already
  constexpr UINT        kWidth     = 320U;
  constexpr UINT        kHeight    = 200U;
  const DlaaSurface     Before     = pDlaa->tracker.backBuffer();
  D3DPRESENT_PARAMETERS parameters = world.parameters();
  checker.check(Before.width == parameters.BackBufferWidth, "the size of the back buffer");

  parameters.BackBufferWidth  = kWidth;
  parameters.BackBufferHeight = kHeight;
  checker.check(world->Reset(&parameters) == D3D_OK, "nothing is in the way of a reset");

  const DlaaSurface After = pDlaa->tracker.backBuffer();
  checker.check(After.id != nullptr && After.width == kWidth && After.height == kHeight,
                "its new size");
  checker.check(world.present() == D3D_OK, "a frame after it");

  const DlaaTotals& totals = pDlaa->log.totals();
  checker.check(totals.frames == kFrames + 1U, "every frame is counted");
  checker.check(totals.states[static_cast<usize>(DlaaFrameState::kNoScene)] == totals.frames,
                "and none has a scene");

  world->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  world.destroy();
}

auto run() -> int {
  test::Checker checker;

  test::present9::install();

  checkOptions(checker);
  checkPhases(checker);
  test::Checker::phase("inert");
  checkInert(checker);
  test::Checker::phase("frames");
  checkFrames(checker);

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
