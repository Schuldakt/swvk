/// @file bit.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Bit field and integer-to-float helpers of the shader translator
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_UTIL_BIT_HXX
#define SWVK_DXBC_SPIRV_UTIL_BIT_HXX

#include <core/config>

#include <bit>
#include <concepts>
#include <limits>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::util {

/// @brief Aligns an integer to the next multiple of a power of two
template <dakt::unsigned_integral T>
[[nodiscard]] constexpr auto align(T value, T alignment) noexcept -> T {
  return static_cast<T>((value + alignment - 1U) & ~(alignment - 1U));
}

/// @returns Value with the lowest @p count bits set. @p count can be the bit width of @c T.
template <dakt::unsigned_integral T>
[[nodiscard]] constexpr auto lowBits(uint32t count) noexcept -> T {
  return count != 0U ? static_cast<T>((T{2} << (count - 1U)) - T{1}) : T{0};
}

/// @brief Extracts @p count bits from a bit field, starting at bit @p first
template <dakt::unsigned_integral T>
[[nodiscard]] constexpr auto bextract(T op, uint32t first, uint32t count) noexcept -> T {
  return count != 0U ? static_cast<T>((op >> first) & lowBits<T>(count)) : T{0};
}

/// @brief Extracts @p count bits from a bit field and sign-extends them
/// @tparam S Signed result type, at least @p count bits wide
template <dakt::signed_integral S, dakt::unsigned_integral T>
[[nodiscard]] constexpr auto bextractSigned(T op, uint32t first, uint32t count) noexcept -> S {
  if (count == 0U) {
    return S{0};
  }

  const uint64t Bits = bextract(op, first, count);
  const uint64t Sign = Bits & (uint64t{1} << (count - 1U));
  return static_cast<S>(Bits - (Sign << 1U));
}

/// @brief Replaces @p count bits of a bit field, starting at bit @p first
template <dakt::unsigned_integral T>
[[nodiscard]] constexpr auto binsert(T op, T value, uint32t first, uint32t count) noexcept -> T {
  if (count == 0U) {
    return op;
  }

  const T Mask = static_cast<T>(lowBits<T>(count) << first);
  return static_cast<T>((op & static_cast<T>(~Mask)) | ((value << first) & Mask));
}

/// @brief Converts an unsigned integer to a float, rounding towards zero
///
/// The value must be in the range of the float type.
/// @tparam T Unsigned integer that receives the bits of the float
/// @tparam ExpBits Number of exponent bits of the float type
/// @tparam MantissaBits Number of mantissa bits of the float type
template <dakt::unsigned_integral T, uint32t ExpBits, uint32t MantissaBits>
[[nodiscard]] constexpr auto convertUintToFloatRtz(uint64t value) noexcept -> T {
  constexpr uint32t kValueBits = dakt::numeric_limits<uint64t>::digits;
  constexpr uint32t kExpBias   = (1U << (ExpBits - 1U)) - 1U;

  if (value == 0U) {
    return T{0};
  }

  const auto Msb         = static_cast<uint32t>(dakt::bit_width(value)) - 1U;

  // Move the leading one out at the top and discard it. A value of one has no other bits.
  const uint64t Fraction = Msb != 0U ? value << (kValueBits - Msb) : 0U;
  const uint64t Mantissa = Fraction >> (kValueBits - MantissaBits);

  return static_cast<T>(Mantissa | (uint64t{kExpBias + Msb} << MantissaBits));
}

/// @brief Converts a signed integer to a float, rounding towards zero
/// @copydetails convertUintToFloatRtz
template <dakt::unsigned_integral T, uint32t ExpBits, uint32t MantissaBits>
[[nodiscard]] constexpr auto convertSintToFloatRtz(int64t value) noexcept -> T {
  const auto Bits   = static_cast<uint64t>(value);
  const T Magnitude = convertUintToFloatRtz<T, ExpBits, MantissaBits>(value < 0 ? 0U - Bits : Bits);

  return value < 0 ? static_cast<T>(Magnitude | (T{1} << (ExpBits + MantissaBits))) : Magnitude;
}

} // namespace dxbc_spv::util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_UTIL_BIT_HXX
