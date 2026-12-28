/// @file math.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Alignment and clamping helpers
/// @version 0.1
/// @date 2026-12-22

#ifndef SWVK_UTIL_MATH_HXX
#define SWVK_UTIL_MATH_HXX

#include <core/config>

#include <cmath>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Size of a CPU cache line in bytes
inline constexpr usize kCacheLineSize = 64U;

/// @brief Rounds @p what up to a multiple of @p to
/// @param what Value to align
/// @param to Alignment. Must be a power of two.
template <typename T, typename U = T>
[[nodiscard]] constexpr auto align(T what, U to) noexcept -> T {
  return static_cast<T>((what + to - 1) & ~static_cast<T>(to - 1));
}

/// @brief Rounds @p what down to a multiple of @p to
/// @param what Value to align
/// @param to Alignment. Any non-zero value.
template <typename T, typename U = T>
[[nodiscard]] constexpr auto alignDown(T what, U to) noexcept -> T {
  return static_cast<T>((what / to) * static_cast<T>(to));
}

/// @brief Clamps a floating point number
///
/// Unlike @c dakt::clamp this is defined for NaN and infinities: a NaN @p value gives @p min.
[[nodiscard]] inline auto fClamp(float value, float min, float max) noexcept -> float {
  return dakt::fmin(dakt::fmax(value, min), max);
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_MATH_HXX
