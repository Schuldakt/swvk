/// @file monitor.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Display formats and display modes
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_MONITOR_HXX
#define SWVK_D3D9_MONITOR_HXX

#include <core/config>
#include <core/result>

#include <com/include.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Queries bits per pixel for a format
///
/// The format must be a valid swap chain format.
/// @param format The D3D9 format to query
/// @returns Bits per pixel for this format, 32 for an unknown one
[[nodiscard]] auto getMonitorFormatBpp(D3D9Format format) -> uint32t;

/// @brief Returns if a format is supported for a backbuffer/swapchain
/// @param format The D3D9 format to query
[[nodiscard]] auto isSupportedAdapterFormat(D3D9Format format) noexcept -> bool;

/// @brief Returns if a format is considered for mode enumeration
/// @param format The D3D9 format to query
[[nodiscard]] auto isSupportedModeFormat(D3D9Format format) noexcept -> bool;

/// @brief Returns if a format is supported for the back buffer of a certain swap chain
/// @param adapterFormat Format of the display mode
/// @param backBufferFormat Format of the back buffer. @c kUnknown stands for the format of the
///                         display mode.
/// @param windowed Whether the swap chain is a windowed one
[[nodiscard]] auto isSupportedBackBufferFormat(D3D9Format adapterFormat,
                                               D3D9Format backBufferFormat,
                                               bool       windowed) noexcept -> bool;

/// @brief Returns if a format is supported for the back buffer of any swap chain
[[nodiscard]] auto isSupportedBackBufferFormat(D3D9Format backBufferFormat) noexcept -> bool;

[[nodiscard]] auto convertDisplayMode(const D3DDISPLAYMODEEX& mode) -> wsi::WsiMode;

/// @brief Converts a display mode. The format is always @c D3DFMT_X8R8G8B8.
///
/// Windows reports a refresh rate of 0 or 1 if it only knows that the display uses its default. In
/// Direct3D 9 that is always 0.
/// @param wsiMode The mode
[[nodiscard]] auto convertDisplayMode(const wsi::WsiMode& wsiMode) noexcept -> D3DDISPLAYMODEEX;

/// @brief Queries the mode that a monitor is in, for an application that has to get an answer
///
/// If the system does not know it, which can happen while displays are switched, it is the mode of
/// the desktop, or else the size of the monitor with an unknown refresh rate.
/// @returns The mode, or @c kNotFound if there is no monitor
[[nodiscard]] auto queryDisplayMode(HMONITOR monitor) -> dakt::Result<wsi::WsiMode>;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_MONITOR_HXX
