/// @file float16.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief 16-bit float storage type and conversions
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_UTIL_FLOAT16_HXX
#define SWVK_DXBC_SPIRV_UTIL_FLOAT16_HXX

#include <core/config>

#include <bit>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::util {

namespace detail {

// Layout of the two float types
inline constexpr uint32t kF32MantissaBits = 23U;
inline constexpr uint32t kF32MantissaMask = 0x007FFFFFU;
inline constexpr uint32t kF32ExpMask      = 0xFFU;
inline constexpr uint32t kF32QuietNan     = 0x00400000U;

inline constexpr uint32t kF16MantissaBits = 10U;
inline constexpr uint32t kF16MantissaMask = 0x03FFU;
inline constexpr uint32t kF16ExpMask      = 0x1FU;
inline constexpr uint32t kF16QuietNan     = 0x0200U;
inline constexpr uint32t kF16SignBit      = 0x8000U;

/// Distance between the sign bits, and between the top mantissa bits
inline constexpr uint32t kSignShift       = 16U;
inline constexpr uint32t kMantissaShift   = kF32MantissaBits - kF16MantissaBits;

/// Difference of the exponent biases, 127 - 15
inline constexpr uint32t kExpBiasDelta    = 112U;

} // namespace detail

/// @brief Converts a 32-bit float to the bits of a 16-bit float
///
/// Rounds towards zero. Finite numbers that are out of range become the largest finite number.
[[nodiscard]] constexpr auto f32ToF16(float f32) noexcept -> uint16t {
  // Smallest 32-bit exponent that still gives a denormal 16-bit float
  constexpr uint32t kMinDenormExp = detail::kExpBiasDelta + 1U - detail::kF16MantissaBits;

  const auto        Bits          = dakt::bit_cast<uint32t>(f32);
  const uint32t     Exp32         = (Bits >> detail::kF32MantissaBits) & detail::kF32ExpMask;
  const uint32t     Frc32         = Bits & detail::kF32MantissaMask;
  const uint32t     Sign          = (Bits >> detail::kSignShift) & detail::kF16SignBit;

  uint32t           exp16         = 0U;
  uint32t           frc16         = 0U;

  if (Exp32 == detail::kF32ExpMask) {
    // Infinity or NaN, preserve
    exp16 = detail::kF16ExpMask;
    frc16 = Frc32 >> detail::kMantissaShift;

    if (Frc32 != 0U) {
      frc16 |= detail::kF16QuietNan;
    }
  } else if (Exp32 >= detail::kExpBiasDelta + detail::kF16ExpMask) {
    // Too large, use the largest number there is
    exp16 = detail::kF16ExpMask - 1U;
    frc16 = detail::kF16MantissaMask;
  } else if (Exp32 > detail::kExpBiasDelta) {
    // Regular number
    exp16 = Exp32 - detail::kExpBiasDelta;
    frc16 = Frc32 >> detail::kMantissaShift;
  } else if (Exp32 >= kMinDenormExp) {
    // Denormal, with the implied leading one made explicit
    frc16 = ((1U << detail::kF16MantissaBits) | (Frc32 >> detail::kMantissaShift))
            >> (detail::kExpBiasDelta + 1U - Exp32);
  }

  return static_cast<uint16t>(Sign | (exp16 << detail::kF16MantissaBits) | frc16);
}

/// @brief Converts the bits of a 16-bit float to a 32-bit float
[[nodiscard]] constexpr auto f16ToF32(uint16t f16) noexcept -> float {
  const uint32t Exp16 = (uint32t{f16} >> detail::kF16MantissaBits) & detail::kF16ExpMask;
  const uint32t Frc16 = f16 & detail::kF16MantissaMask;
  const uint32t Sign  = (f16 & detail::kF16SignBit) << detail::kSignShift;

  uint32t       exp32 = 0U;
  uint32t       frc32 = 0U;

  if (Exp16 == detail::kF16ExpMask) {
    // Infinity or NaN, preserve the meaning
    exp32 = detail::kF32ExpMask;
    frc32 = Frc16 << detail::kMantissaShift;

    if (Frc16 != 0U) {
      frc32 |= detail::kF32QuietNan;
    }
  } else if (Exp16 != 0U) {
    exp32 = Exp16 + detail::kExpBiasDelta;
    frc32 = Frc16 << detail::kMantissaShift;
  } else if (Frc16 != 0U) {
    // Denormal, which a 32-bit float can represent as a regular number
    const auto Width = static_cast<uint32t>(dakt::bit_width(Frc16));
    exp32            = detail::kExpBiasDelta - detail::kF16MantissaBits + Width;
    frc32 = (Frc16 << (detail::kF32MantissaBits + 1U - Width)) & detail::kF32MantissaMask;
  }

  return dakt::bit_cast<float>(Sign | (exp32 << detail::kF32MantissaBits) | frc32);
}

/// @brief 16-bit float
///
/// Only provides storage and conversions to and from larger floats. Comparison is bitwise.
struct Float16 {
    constexpr Float16() = default;

    constexpr explicit Float16(float f) noexcept
        : data(f32ToF16(f)) {}

    [[nodiscard]] constexpr auto operator==(const Float16& other) const noexcept -> bool = default;

    [[nodiscard]] constexpr explicit operator float() const noexcept { return f16ToF32(data); }

    [[nodiscard]] constexpr explicit operator double() const noexcept {
      return static_cast<double>(f16ToF32(data));
    }

    /// @brief Creates a 16-bit float from its bits
    [[nodiscard]] static constexpr auto fromRaw(uint16t bits) noexcept -> Float16 {
      Float16 result;
      result.data = bits;
      return result;
    }

    /// @returns Lowest finite number
    [[nodiscard]] static constexpr auto minValue() noexcept -> Float16 {
      constexpr uint16t kLowest = 0xFBFFU;
      return fromRaw(kLowest);
    }

    /// @returns Largest finite number
    [[nodiscard]] static constexpr auto maxValue() noexcept -> Float16 {
      constexpr uint16t kLargest = 0x7BFFU;
      return fromRaw(kLargest);
    }

    /// Bits of the number
    uint16t data = 0U;
};

} // namespace dxbc_spv::util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_UTIL_FLOAT16_HXX
