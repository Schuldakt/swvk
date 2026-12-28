/// @file names.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Text output for Direct3D 9 enumerations
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_NAMES_HXX
#define SWVK_D3D9_NAMES_HXX

#include <core/config>

#include <ostream>

#include <d3d9/include.hxx>

/// @brief Writes the name of a render state, or its value as a number
///
/// Declared in the global namespace, where the enumeration lives, so that it is found from any
/// namespace. The names of formats are declared in <d3d9/format.hxx>.
auto operator<<(dakt::ostream& os, D3DRENDERSTATETYPE e) -> dakt::ostream&;

#endif // SWVK_D3D9_NAMES_HXX
