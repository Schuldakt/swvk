/// @file bitmap.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Saves pictures of the back buffer and of the window
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TOOLS_DEMO_D3D9_WINDOW_BITMAP_HXX
#define SWVK_TOOLS_DEMO_D3D9_WINDOW_BITMAP_HXX

#include <core/config>

#include <filesystem>

#include <com/include.hxx>
#include <d3d9/include.hxx>
#include <d3d9_window/report.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

/// @brief Saves the back buffer as a BMP file, resolved if it is multisampled
///
/// The contents of the buffer are only defined before it is presented.
void saveBackBuffer(Report& report, IDirect3DDevice9& device, const dakt::filesystem::path& path);

/// @brief Saves what the desktop shows for the client area of a window as a BMP file
///
/// Takes the picture of the window alone, also where other windows cover it.
void saveWindow(Report& report, HWND window, const dakt::filesystem::path& path);

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TOOLS_DEMO_D3D9_WINDOW_BITMAP_HXX
