/// @file constant_layout.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Sizes and offsets of the shader constants of one stage
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_CONSTANT_LAYOUT_HXX
#define SWVK_D3D9_CONSTANT_LAYOUT_HXX

#include <core/config>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Layout of a buffer with all constants of a stage
///
/// Integer constants come first, then the float constants, then the bit mask with the boolean
/// constants. All sizes and offsets are in bytes.
struct D3D9ConstantLayout {
    uint32t floatCount                        = 0U;
    uint32t intCount                          = 0U;
    uint32t boolCount                         = 0U;
    /// Number of dwords that hold the boolean constants
    uint32t                      bitmaskCount = 0U;

    [[nodiscard]] constexpr auto floatSize() const noexcept -> uint32t {
      return floatCount * 4U * uint32t{sizeof(float)};
    }

    [[nodiscard]] constexpr auto intSize() const noexcept -> uint32t {
      return intCount * 4U * uint32t{sizeof(int)};
    }

    [[nodiscard]] constexpr auto bitmaskSize() const noexcept -> uint32t {
      // Only software vertex processing has more than one dword. Everything else passes the
      // booleans in a specialization constant.
      return bitmaskCount != 1U ? static_cast<uint32t>(bitmaskCount * sizeof(uint32t)) : 0U;
    }

    [[nodiscard]] static constexpr auto intOffset() noexcept -> uint32t { return 0U; }

    [[nodiscard]] constexpr auto        floatOffset() const noexcept -> uint32t {
      return intOffset() + intSize();
    }

    [[nodiscard]] constexpr auto bitmaskOffset() const noexcept -> uint32t {
      return floatOffset() + floatSize();
    }

    [[nodiscard]] constexpr auto totalSize() const noexcept -> uint32t {
      return floatSize() + intSize() + bitmaskSize();
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_CONSTANT_LAYOUT_HXX
