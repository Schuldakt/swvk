/// @file constant_set.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Storage for the shader constants the application has set
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_CONSTANT_SET_HXX
#define SWVK_D3D9_CONSTANT_SET_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/constant_layout.hxx>
#include <d3d9/shader_analysis.hxx>
#include <util/bit.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Vertex shader constants, with room for what software vertex processing allows
///
/// The members are copied to buffers as they are, so they must stay tightly packed.
struct D3D9ShaderConstantsVsSoftware {
    dakt::array<Vector4i, caps::kMaxOtherConstantsSoftware> iConsts                     = {};
    dakt::array<Vector4, caps::kMaxFloatConstantsSoftware>  fConsts                     = {};
    /// One bit per constant
    dakt::array<uint32t, caps::kMaxOtherConstantsSoftware / bit::kBitsPerDword> bConsts = {};
};

/// @brief Pixel shader constants
///
/// The members are copied to buffers as they are, so they must stay tightly packed.
struct D3D9ShaderConstantsPs {
    dakt::array<Vector4i, caps::kMaxOtherConstants>     iConsts = {};
    dakt::array<Vector4, caps::kMaxSm3FloatConstantsPs> fConsts = {};
    /// One bit per constant
    dakt::array<uint32t, 1> bConsts                             = {};
};

static_assert(sizeof(D3D9ShaderConstantsVsSoftware)
              == sizeof(D3D9ShaderConstantsVsSoftware::iConsts)
              + sizeof(D3D9ShaderConstantsVsSoftware::fConsts)
              + sizeof(D3D9ShaderConstantsVsSoftware::bConsts));
static_assert(sizeof(D3D9ShaderConstantsPs)
              == sizeof(D3D9ShaderConstantsPs::iConsts)
              + sizeof(D3D9ShaderConstantsPs::fConsts)
              + sizeof(D3D9ShaderConstantsPs::bConsts));

/// @brief What the device tracks about the constants of one shader stage
struct D3D9ConstantSets {
    /// Room for all constants that the stage can have
    D3D9ConstantLayout layout;
    /// Constants that the current shader reads
    D3D9ShaderConstantsInfo shaderConstantsInfo;
    /// Whether the constants have to be uploaded before the next draw
    bool dirty                = true;
    // Highest index of a constant the application has set so far, plus one
    uint32t changedFloatCount = 0U;
    uint32t changedIntCount   = 0U;
    uint32t changedBoolCount  = 0U;
};

/// @brief Stores float or integer constants
/// @param dst The constants to replace
/// @param src Their new values. Must have the size of @p dst.
/// @returns Whether any bit has changed
template <typename T>
[[nodiscard]] auto updateConstants(dakt::span<Vector4Base<T>>       dst,
                                   dakt::span<const Vector4Base<T>> src) noexcept -> bool {
  const auto Target = dakt::as_writable_bytes(dst);
  const auto Source = dakt::as_bytes(src);

  // Tells the caller when an application sets the same constants again, which is common
  if (dakt::ranges::equal(Target, Source)) {
    return false;
  }

  dakt::ranges::copy(Source, Target.begin());
  return true;
}

/// @brief Stores boolean constants
/// @param dst All constants, one bit each
/// @param startRegister Index of the first constant to replace
/// @param src Their new values
void updateBoolConstants(dakt::span<uint32t>    dst,
                         uint32t                startRegister,
                         dakt::span<const BOOL> src) noexcept;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_CONSTANT_SET_HXX
