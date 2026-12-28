/// @file texture.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Generated textures of the demo
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TOOLS_DEMO_D3D9_WINDOW_TEXTURE_HXX
#define SWVK_TOOLS_DEMO_D3D9_WINDOW_TEXTURE_HXX

#include <core/config>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9_window/report.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

/// @returns A checker with a gradient and all mip levels, in @c A8R8G8B8
[[nodiscard]] auto createChecker(Report& report, IDirect3DDevice9& device)
  -> Com<IDirect3DTexture9>;

/// @returns A plate with round holes in its alpha channel and all mip levels, in @c A8R8G8B8
[[nodiscard]] auto createGrid(Report& report, IDirect3DDevice9& device) -> Com<IDirect3DTexture9>;

/// @returns Tiles with an edge, block compressed as @c DXT1
[[nodiscard]] auto createTiles(Report& report, IDirect3DDevice9& device) -> Com<IDirect3DTexture9>;

/// @returns A single white pixel
[[nodiscard]] auto createWhite(Report& report, IDirect3DDevice9& device) -> Com<IDirect3DTexture9>;

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TOOLS_DEMO_D3D9_WINDOW_TEXTURE_HXX
