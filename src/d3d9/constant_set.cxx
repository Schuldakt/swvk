/// @file constant_set.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Storage for the shader constants the application has set
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <span>

#include <com/include.hxx>
#include <d3d9/constant_set.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

void updateBoolConstants(dakt::span<uint32t>    dst,
                         uint32t                startRegister,
                         dakt::span<const BOOL> src) noexcept {
  uint32t index = startRegister;

  for (const BOOL bValue : src) {
    const uint32t Bit    = 1U << (index % bit::kBitsPerDword);
    uint32t&      dword  = dst[index / bit::kBitsPerDword];

    dword                = bValue != FALSE ? dword | Bit : dword & ~Bit;
    index               += 1U;
  }
}

DAKTLIB_END_NAMESPACE_SWVK
