/// @file wsi_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the window system interface
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string_view>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <wsi/monitor.hxx>
#include <wsi/platform.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

auto run() -> int {
  test::Checker                   checker;

  const dakt::vector<const char*> Extensions = wsi::getInstanceExtensions();
  checker.check(
    Extensions.size() == 1U && dakt::string_view(Extensions.front()) == "VK_KHR_win32_surface",
    "presenting needs the Win32 surface extension");

  // A Windows session has a primary monitor with a current mode
  const HMONITOR     Monitor = wsi::getDefaultMonitor();
  const auto         Mode    = wsi::getCurrentDisplayMode(Monitor);
  const wsi::WsiSize Size    = wsi::getMonitorClientSize(Monitor);

  checker.check(Monitor != nullptr && wsi::enumMonitors(0U) != nullptr, "there is a monitor");
  checker.check(Mode.has_value() && Mode->width != 0U && Mode->height != 0U, "current mode");
  checker.check(Size.width != 0U && Size.height != 0U, "monitor size");
  checker.check(wsi::getDisplayName(Monitor).has_value(), "display name");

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
