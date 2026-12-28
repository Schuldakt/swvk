/// @file include.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Direct3D 9 headers and the basic types of the frontend
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_INCLUDE_HXX
#define SWVK_D3D9_INCLUDE_HXX

#include <core/config>

#include <vector>

#include <com/include.hxx>

// This header stands for the Direct3D 9 headers: whoever includes it gets their declarations.
// include-cleaner follows an export one level deep only, so the headers behind d3d9.h are
// exported by name. The Windows types come from <com/include.hxx>, which has to come first.
// IWYU pragma: begin_exports
#include <d3d9.h>
#include <d3d9caps.h>
#include <d3d9types.h>
// IWYU pragma: end_exports

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief The managed pool on D3D9Ex. It exists, it is just not documented.
inline constexpr auto kD3DPoolManagedEx = static_cast<D3DPOOL>(6);

/// @brief The elements of a vertex declaration, without the end marker
using D3D9VertexElements                = dakt::vector<D3DVERTEXELEMENT9>;

/// @brief Shader stage. The values are array indices.
enum class D3D9ShaderType : uint8t {
  kVertexShader = 0,
  kPixelShader  = 1,
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_INCLUDE_HXX
