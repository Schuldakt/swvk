/// @file window.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Window size, style and fullscreen handling
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_WSI_WINDOW_HXX
#define SWVK_WSI_WINDOW_HXX

#include <core/config>
#include <core/result>

#include <com/include.hxx>
#include <vulkan/loader.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace wsi {

/// @brief What has to be remembered about a window to bring it back out of fullscreen
struct WindowState {
    LONG style   = 0;
    LONG exstyle = 0;
    RECT rect    = {};
};

/// @returns The size of the client area of a window
[[nodiscard]] auto getWindowSize(HWND window) -> WsiSize;

/// @brief Resizes a window so that its client area has the given size
void resizeWindow(HWND window, uint32t width, uint32t height);

/// @brief Saves the position, and optionally the style, of a window
void saveWindowState(HWND window, WindowState& state, bool saveStyle);

/// @brief Restores the frame, and optionally the position and size, of a window
void restoreWindowState(HWND window, const WindowState& state, bool restoreCoordinates);

/// @brief Changes the display mode of a monitor
/// @returns Nothing on success, @c kNotFound for an unknown monitor, @c kUnsupported if the
///          monitor cannot be set to that mode
[[nodiscard]] auto setWindowMode(HMONITOR monitor, const WsiMode& mode) -> dakt::Result<void>;

/// @brief Makes a window cover a monitor without decorations
///
/// Stores the current window rectangle in @p state. Call @ref saveWindowState with @c saveStyle
/// first to keep the style for @ref leaveFullscreenMode.
void enterFullscreenMode(HMONITOR monitor, HWND window, WindowState& state);

/// @brief Gives a window its style from before @ref enterFullscreenMode back
///
/// The style is only restored if the application has not changed it in the meantime.
void leaveFullscreenMode(HWND window, const WindowState& state);

/// @brief Puts every monitor back into its desktop display mode
[[nodiscard]] auto restoreDisplayMode() -> dakt::Result<void>;

/// @returns The monitor that contains the center of a window
[[nodiscard]] auto getWindowMonitor(HWND window) noexcept -> HMONITOR;

/// @returns Whether the handle refers to an existing window
[[nodiscard]] auto isWindow(HWND window) noexcept -> bool;

[[nodiscard]] auto isMinimized(HWND window) noexcept -> bool;

/// @returns Whether a window has not been the foreground window for a moment
[[nodiscard]] auto isOccluded(HWND window) noexcept -> bool;

/// @brief Moves a fullscreen window to cover its monitor again, after a display mode change
/// @param forceTopmost Whether the window is also made topmost, as Direct3D 9 does
void updateFullscreenWindow(HMONITOR monitor, HWND window, bool forceTopmost);

/// @brief Creates a Vulkan surface for a window
/// @returns @c VK_ERROR_FEATURE_NOT_PRESENT if the instance has no surface support
[[nodiscard]] auto createSurface(HWND                      window,
                                 PFN_vkGetInstanceProcAddr getInstanceProcAddr,
                                 VkInstance                instance,
                                 VkSurfaceKHR*             surface) -> VkResult;

} // namespace wsi

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_WSI_WINDOW_HXX
