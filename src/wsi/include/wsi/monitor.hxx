/// @file monitor.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Monitors and their display modes
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_WSI_MONITOR_HXX
#define SWVK_WSI_MONITOR_HXX

#include <core/config>
#include <core/result>

#include <string>
#include <vector>

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace wsi {

/// @brief Fraction, used for refresh rates
struct WsiRational {
    uint32t numerator   = 0U;
    uint32t denominator = 0U;
};

/// @brief Display mode
struct WsiMode {
    uint32t     width        = 0U;
    uint32t     height       = 0U;
    WsiRational refreshRate  = {};
    uint32t     bitsPerPixel = 0U;
    bool        interlaced   = false;
};

/// @brief Size in pixels
struct WsiSize {
    uint32t width  = 0U;
    uint32t height = 0U;
};

/// @returns The primary monitor, or @c nullptr if there is none
[[nodiscard]] auto getDefaultMonitor() noexcept -> HMONITOR;

/// @brief Enumerates monitors
/// @param index Monitor index
/// @returns The monitor, or @c nullptr if there are no more monitors
[[nodiscard]] auto enumMonitors(uint32t index) noexcept -> HMONITOR;

/// @returns The device names of all displays that show the desktop, which can be none
/// @param primaryFirst Whether to start with the primary one, and not to keep the order of Windows
[[nodiscard]] auto enumDisplays(bool primaryFirst) -> dakt::vector<dakt::string>;

/// @returns The device name of a monitor, such as <tt>\\\\.\\DISPLAY1</tt>
[[nodiscard]] auto getDisplayName(HMONITOR monitor) -> dakt::Result<dakt::wstring>;

/// @returns The rectangle a monitor covers on the desktop
[[nodiscard]] auto getDesktopCoordinates(HMONITOR monitor) -> dakt::Result<RECT>;

/// @brief Enumerates the display modes of a monitor
/// @param monitor The monitor
/// @param modeNumber Mode index
/// @returns The mode, or @c kNotFound if there are no more modes
[[nodiscard]] auto getDisplayMode(HMONITOR monitor, uint32t modeNumber) -> dakt::Result<WsiMode>;

/// @returns The mode a monitor is in right now
[[nodiscard]] auto getCurrentDisplayMode(HMONITOR monitor) -> dakt::Result<WsiMode>;

/// @returns The mode a monitor uses for the desktop, which is the one to return to
[[nodiscard]] auto getDesktopDisplayMode(HMONITOR monitor) -> dakt::Result<WsiMode>;

/// @returns The size of the desktop area of a monitor, 0 by 0 if it cannot be queried
[[nodiscard]] auto getMonitorClientSize(HMONITOR monitor) -> WsiSize;

} // namespace wsi

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_WSI_MONITOR_HXX
