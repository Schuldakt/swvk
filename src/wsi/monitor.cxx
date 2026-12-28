/// @file monitor.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Monitors and their display modes
/// @version 0.1
/// @date 2026-12-25

#include <core/config>
#include <core/error>
#include <core/result>

#include <bit>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <span>
#include <string>
#include <vector>

#include <com/include.hxx>
#include <log/log.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace wsi {

namespace {

/// @brief State of a monitor enumeration that looks for the monitor at one index
struct MonitorEnumInfo {
    UINT     remaining = 0U;
    HMONITOR monitor   = nullptr;
};

auto CALLBACK monitorEnumProc(HMONITOR monitor, HDC /*dc*/, LPRECT /*rect*/, LPARAM param) -> BOOL {
  auto* pInfo = dakt::bit_cast<MonitorEnumInfo*>(param);

  if (pInfo->remaining != 0U) {
    pInfo->remaining -= 1U;
    return TRUE;
  }

  pInfo->monitor = monitor;
  return FALSE;
}

/// @returns Information about a monitor, device name included
auto queryMonitorInfo(HMONITOR monitor) -> dakt::Result<MONITORINFOEXW> {
  MONITORINFOEXW info = {};
  info.cbSize         = sizeof(info);

  if (::GetMonitorInfoW(monitor, &info) == 0) {
    Logger::error("Win32 WSI: Failed to query monitor info");
    return dakt::err(dakt::CoreError::kNotFound);
  }

  return info;
}

/// @brief Reads a member of DEVMODEW that sits inside one of its unions
template <typename T> auto readField(const DEVMODEW& mode, usize offset) noexcept -> T {
  T value = {};
  dakt::memcpy(&value, dakt::as_bytes(dakt::span(&mode, 1U)).subspan(offset).data(), sizeof(T));
  return value;
}

auto convertMode(const DEVMODEW& mode) noexcept -> WsiMode {
  // Refresh rates are whole numbers here; the fraction leaves room for exact rates elsewhere
  constexpr uint32t kRefreshDenominator = 1'000U;

  const auto        DisplayFlags = readField<DWORD>(mode, offsetof(DEVMODEW, dmDisplayFlags));

  const WsiRational RefreshRate  = {
   .numerator   = mode.dmDisplayFrequency * kRefreshDenominator,
   .denominator = kRefreshDenominator,
  };

  return {
   .width        = mode.dmPelsWidth,
   .height       = mode.dmPelsHeight,
   .refreshRate  = RefreshRate,
   .bitsPerPixel = mode.dmBitsPerPel,
   .interlaced   = (DisplayFlags & DM_INTERLACED) != 0U,
  };
}

auto retrieveDisplayMode(HMONITOR monitor, DWORD modeNumber) -> dakt::Result<WsiMode> {
  const auto Info = queryMonitorInfo(monitor);

  if (!Info) {
    return dakt::err(Info.error());
  }

  DEVMODEW devMode = {};
  devMode.dmSize   = sizeof(devMode);

  if (::EnumDisplaySettingsW(dakt::data(Info->szDevice), modeNumber, &devMode) == 0) {
    return dakt::err(dakt::CoreError::kNotFound);
  }

  return convertMode(devMode);
}

} // namespace

auto getDefaultMonitor() noexcept -> HMONITOR {
  return ::MonitorFromPoint({.x = 0, .y = 0}, MONITOR_DEFAULTTOPRIMARY);
}

auto enumMonitors(uint32t index) noexcept -> HMONITOR {
  MonitorEnumInfo info = {.remaining = index, .monitor = nullptr};

  ::EnumDisplayMonitors(nullptr, nullptr, &monitorEnumProc, dakt::bit_cast<LPARAM>(&info));
  return info.monitor;
}

auto enumDisplays(bool primaryFirst) -> dakt::vector<dakt::string> {
  dakt::vector<dakt::string> names;

  DISPLAY_DEVICEA            device = {};
  device.cb                         = sizeof(device);

  for (DWORD index = 0U; ::EnumDisplayDevicesA(nullptr, index, &device, 0U) != FALSE; index++) {
    // Skip displays that are not attached, and mirrors
    if ((device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)
        == 0U
        || (device.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER)
        != 0U) {
      continue;
    }

    const bool bFirst = primaryFirst && (device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0U;
    names.emplace(bFirst ? names.begin() : names.end(), dakt::data(device.DeviceName));
  }

  return names;
}

auto getDisplayName(HMONITOR monitor) -> dakt::Result<dakt::wstring> {
  const auto Info = queryMonitorInfo(monitor);

  if (!Info) {
    return dakt::err(Info.error());
  }

  return dakt::wstring(dakt::data(Info->szDevice));
}

auto getDesktopCoordinates(HMONITOR monitor) -> dakt::Result<RECT> {
  const auto Info = queryMonitorInfo(monitor);

  if (!Info) {
    return dakt::err(Info.error());
  }

  return Info->rcMonitor;
}

auto getDisplayMode(HMONITOR monitor, uint32t modeNumber) -> dakt::Result<WsiMode> {
  return retrieveDisplayMode(monitor, modeNumber);
}

auto getCurrentDisplayMode(HMONITOR monitor) -> dakt::Result<WsiMode> {
  return retrieveDisplayMode(monitor, ENUM_CURRENT_SETTINGS);
}

auto getDesktopDisplayMode(HMONITOR monitor) -> dakt::Result<WsiMode> {
  return retrieveDisplayMode(monitor, ENUM_REGISTRY_SETTINGS);
}

auto getMonitorClientSize(HMONITOR monitor) -> WsiSize {
  const auto Rect = getDesktopCoordinates(monitor);

  if (!Rect) {
    return {};
  }

  return {
   .width  = static_cast<uint32t>(Rect->right - Rect->left),
   .height = static_cast<uint32t>(Rect->bottom - Rect->top),
  };
}

} // namespace wsi

DAKTLIB_END_NAMESPACE_SWVK
