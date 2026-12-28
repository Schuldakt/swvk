/// @file flags.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Iteration and printing for flag sets
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_UTIL_FLAGS_HXX
#define SWVK_DXBC_SPIRV_UTIL_FLAGS_HXX

#include <core/config>
#include <core/flags>

#include <iterator>
#include <ostream>
#include <type_traits>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::util {

/// @returns The lowest flag that is set. The set must not be empty.
template <typename Enum>
[[nodiscard]] constexpr auto firstFlag(dakt::Flags<Enum> flags) noexcept -> Enum {
  using Raw = dakt::underlying_type_t<Enum>;
  return static_cast<Enum>(static_cast<Raw>(flags.raw() & (Raw{0} - flags.raw())));
}

/// @brief Range over the flags of a set, lowest first
/// @tparam Enum Flag type
template <typename Enum> class FlagRange {
  public:
    class Iterator {
      public:
        constexpr Iterator() = default;

        constexpr explicit Iterator(dakt::Flags<Enum> flags) noexcept
            : m_flags(flags) {}

        constexpr auto operator++() noexcept -> Iterator& {
          m_flags.clr(firstFlag(m_flags));
          return *this;
        }

        constexpr auto operator++(int) noexcept -> Iterator {
          const Iterator Previous = *this;
          ++(*this);
          return Previous;
        }

        [[nodiscard]] constexpr auto operator*() const noexcept -> Enum {
          return firstFlag(m_flags);
        }

        [[nodiscard]] constexpr auto operator==(const Iterator& other) const noexcept -> bool {
          return m_flags == other.m_flags;
        }

      private:
        dakt::Flags<Enum> m_flags;
    };

    constexpr explicit FlagRange(dakt::Flags<Enum> flags) noexcept
        : m_flags(flags) {}

    [[nodiscard]] constexpr auto begin() const noexcept -> Iterator { return Iterator(m_flags); }
    [[nodiscard]] constexpr auto end() const noexcept -> Iterator { return Iterator(); }

  private:
    dakt::Flags<Enum> m_flags;
};

/// @returns Range over the flags of a set, for use in a range-based loop
template <typename Enum>
[[nodiscard]] constexpr auto eachFlag(dakt::Flags<Enum> flags) noexcept -> FlagRange<Enum> {
  return FlagRange<Enum>(flags);
}

/// @brief Prints the names of all flags in a set, separated by '|', or "None"
template <typename Enum>
auto printFlags(dakt::ostream& os, dakt::Flags<Enum> flags) -> dakt::ostream& {
  if (flags.isClear()) {
    return os << "None";
  }

  const char* szSeparator = "";

  for (const Enum Flag : eachFlag(flags)) {
    os << szSeparator << Flag;
    szSeparator = "|";
  }

  return os;
}

} // namespace dxbc_spv::util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_UTIL_FLAGS_HXX
