/// @file shaders.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The shaders of the demo, compiled when it starts
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TOOLS_DEMO_D3D9_WINDOW_SHADERS_HXX
#define SWVK_TOOLS_DEMO_D3D9_WINDOW_SHADERS_HXX

#include <core/config>

#include <array>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9_window/report.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

/// First constant registers of the vertex shader. A matrix takes four, one for each column.
inline constexpr UINT kViewProjectionRegister = 0U;
inline constexpr UINT kWorldRegister          = 4U;

/// @brief Constants of the pixel shaders, from register 0 on
struct PixelConstants {
    dakt::array<float, 4U> light = {}; ///< Direction to the light
    dakt::array<float, 4U> tint  = {}; ///< Factor for the color of the texture
    dakt::array<float, 4U> eye   = {}; ///< Position of the camera
};

struct Shaders {
    /// Layout of @ref MeshVertex
    Com<IDirect3DVertexDeclaration9> layout;
    Com<IDirect3DVertexShader9>      vertex;
    Com<IDirect3DPixelShader9>       lit;    ///< Texture with diffuse and specular light
    Com<IDirect3DPixelShader9>       cutOut; ///< Drops pixels with little alpha
    Com<IDirect3DPixelShader9>       flat;   ///< Texture without light
};

/// @brief Compiles the shaders for shader model 3 with the compiler of Windows, and creates the
///        vertex declaration that goes with them
/// @returns Whether all of them were created
[[nodiscard]] auto createShaders(Report& report, IDirect3DDevice9& device, Shaders& shaders)
  -> bool;

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TOOLS_DEMO_D3D9_WINDOW_SHADERS_HXX
