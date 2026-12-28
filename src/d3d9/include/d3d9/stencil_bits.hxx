/// @file stencil_bits.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds out which stencil bits a draw can set
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_D3D9_STENCIL_BITS_HXX
#define SWVK_D3D9_STENCIL_BITS_HXX

#include <core/config>

#include <algorithm>

#include <d3d9/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Any stencil value
inline constexpr uint32t kAllStencilBits = 0xFFU;

/// @brief Render states of the stencil test of one face
struct D3D9StencilFace {
    D3DSTENCILOP fail  = D3DSTENCILOP_KEEP;
    D3DSTENCILOP zFail = D3DSTENCILOP_KEEP;
    D3DSTENCILOP pass  = D3DSTENCILOP_KEEP;
    D3DCMPFUNC   func  = D3DCMP_ALWAYS;
};

/// @brief The render states that both faces share
struct D3D9StencilMasks {
    uint32t reference = 0U;
    uint32t read      = kAllStencilBits;
    uint32t write     = kAllStencilBits;
};

/// @returns Every bit that the result of an operation can have
/// @param op The operation
/// @param reference The reference value, eight bits
/// @param isReference Whether the operation is only applied to values equal to the reference
[[nodiscard]] constexpr auto
getStencilOpBits(D3DSTENCILOP op, uint32t reference, bool isReference) noexcept -> uint32t {
  switch (op) {
    // Keeping a value does not add bits to those that are there
    case D3DSTENCILOP_KEEP:
    case D3DSTENCILOP_ZERO   : return 0U;
    case D3DSTENCILOP_REPLACE: return reference;
    default                  : break;
  }

  if (!isReference) {
    return kAllStencilBits;
  }

  switch (op) {
    case D3DSTENCILOP_INCRSAT: return dakt::min(reference + 1U, kAllStencilBits);
    case D3DSTENCILOP_DECRSAT: return reference != 0U ? reference - 1U : 0U;
    case D3DSTENCILOP_INVERT : return ~reference & kAllStencilBits;
    case D3DSTENCILOP_INCR   : return (reference + 1U) & kAllStencilBits;
    case D3DSTENCILOP_DECR   : return (reference - 1U) & kAllStencilBits;
    default                  : return kAllStencilBits;
  }
}

/// @returns Every bit that a draw can set in the stencil values of a surface. Those that are not in
///          here are clear afterwards wherever they were clear before.
[[nodiscard]] constexpr auto getStencilBits(const D3D9StencilFace&  face,
                                            const D3D9StencilMasks& masks) noexcept -> uint32t {
  // If the test only passes for one value, the operations after that know what they start with. The
  // game counts up from 0 this way.
  const bool bOneValue = face.func == D3DCMP_EQUAL && masks.read == kAllStencilBits;

  return (getStencilOpBits(face.fail, masks.reference, false)
          | getStencilOpBits(face.zFail, masks.reference, bOneValue)
          | getStencilOpBits(face.pass, masks.reference, bOneValue))
         & masks.write;
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_STENCIL_BITS_HXX
