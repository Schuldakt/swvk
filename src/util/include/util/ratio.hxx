/// @file ratio.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Reduced ratio of two integers, such as an aspect ratio
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_UTIL_RATIO_HXX
#define SWVK_UTIL_RATIO_HXX

#include <core/config>

#include <charconv>
#include <compare>
#include <concepts>
#include <memory>
#include <numeric>
#include <string_view>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Simplest ratio helper
///
/// Stores the ratio in lowest terms. A ratio with a zero numerator and denominator is undefined.
/// @tparam T Integer type of the numerator and denominator
template <dakt::integral T> class Ratio {

  public:
    constexpr Ratio(T num, T denom) noexcept { set(num, denom); }

    /// @brief Parses a ratio written as "num:denom"
    ///
    /// Gives an undefined ratio if there is no colon. A part that is not a number counts as 0.
    constexpr explicit Ratio(dakt::string_view view) {
      const usize Colon = view.find(':');

      if (Colon == dakt::string_view::npos) {
        return;
      }

      set(parse(view.substr(0, Colon)), parse(view.substr(Colon + 1)));
    }

    [[nodiscard]] constexpr auto num() const noexcept -> T { return m_num; }
    [[nodiscard]] constexpr auto denom() const noexcept -> T { return m_denom; }

    [[nodiscard]] constexpr auto undefined() const noexcept -> bool { return m_denom == 0; }

    /// @brief Stores @p num / @p denom in lowest terms
    constexpr void set(T num, T denom) noexcept {
      const T Gcd = dakt::gcd(num, denom);

      if (Gcd == 0) {
        m_num   = 0;
        m_denom = 0;
        return;
      }

      m_num   = num / Gcd;
      m_denom = denom / Gcd;
    }

    /// @brief Compares numerator and denominator. An undefined ratio only equals itself.
    [[nodiscard]] constexpr auto operator==(const Ratio&) const noexcept -> bool = default;

    /// @brief Orders by value, using cross-multiplication. Provides @c <, @c <=, @c > and @c >=.
    [[nodiscard]] constexpr auto operator<=>(const Ratio& other) const noexcept
      -> dakt::strong_ordering {
      return (num() * other.denom()) <=> (other.num() * denom());
    }

  private:
    T                                   m_num   = 0;
    T                                   m_denom = 0;

    [[nodiscard]] static constexpr auto parse(dakt::string_view text) -> T {
      T value = 0;
      dakt::from_chars(dakt::to_address(text.begin()), dakt::to_address(text.end()), value);
      return value;
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_RATIO_HXX
