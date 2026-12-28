/// @file swizzle.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vector components, write masks and swizzles
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_UTIL_SWIZZLE_HXX
#define SWVK_DXBC_SPIRV_UTIL_SWIZZLE_HXX

#include <core/config>
#include <core/flags>

#include <bit>
#include <cassert>
#include <ostream>
#include <utility>

#include <dxbc-spirv/util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::util {

/// Largest number of components of a vector
inline constexpr uint32t kMaxComponents = 4U;

/// @brief Vector component bit used in write masks
enum class ComponentBit : uint8t {
  kNone = 0U,

  kX    = 1U << 0,
  kY    = 1U << 1,
  kZ    = 1U << 2,
  kW    = 1U << 3,

  kAll  = 0xFU,
};

using WriteMask = dakt::Flags<ComponentBit>;

/// @brief Creates a write mask with the lowest @p n components set
[[nodiscard]] constexpr auto makeWriteMaskForComponents(uint32t n) noexcept -> WriteMask {
  assert(n <= kMaxComponents);
  return WriteMask(lowBits<uint8t>(n));
}

/// @returns Number of components in a write mask
[[nodiscard]] constexpr auto componentCount(WriteMask mask) noexcept -> uint32t {
  return static_cast<uint32t>(dakt::popcount(mask.raw()));
}

/// @brief Vector component index used in swizzles
enum class Component : uint8t {
  kX = 0U,
  kY = 1U,
  kZ = 2U,
  kW = 3U,
};

/// @returns Bit of a component in a write mask
[[nodiscard]] constexpr auto componentBit(Component which) noexcept -> ComponentBit {
  return static_cast<ComponentBit>(1U << dakt::to_underlying(which));
}

/// @returns Component for a single bit of a write mask
[[nodiscard]] constexpr auto componentFromBit(ComponentBit bit) noexcept -> Component {
  return static_cast<Component>(dakt::countr_zero(dakt::to_underlying(bit)));
}

/// @brief Vector swizzle
class Swizzle {
  public:
    constexpr Swizzle() = default;

    /// @brief Creates a swizzle from its encoding: two bits per component, X in the lowest bits
    constexpr explicit Swizzle(uint8t raw) noexcept
        : m_raw(raw) {}

    constexpr Swizzle(Component x, Component y, Component z, Component w) noexcept
        : m_raw(
            static_cast<uint8t>(encode(x, 0U) | encode(y, 1U) | encode(z, 2U) | encode(w, 3U))) {}

    /// @brief Creates a swizzle that replicates one component
    constexpr explicit Swizzle(Component c) noexcept
        : Swizzle(c, c, c, c) {}

    [[nodiscard]] constexpr auto x() const noexcept -> Component { return get(0U); }
    [[nodiscard]] constexpr auto y() const noexcept -> Component { return get(1U); }
    [[nodiscard]] constexpr auto z() const noexcept -> Component { return get(2U); }
    [[nodiscard]] constexpr auto w() const noexcept -> Component { return get(3U); }

    /// @returns The component that is mapped to the component with the given index
    [[nodiscard]] constexpr auto get(uint32t index) const noexcept -> Component {
      return static_cast<Component>(bextract(m_raw, kBitsPerComponent * index, kBitsPerComponent));
    }

    /// @returns The component that is mapped to a component
    [[nodiscard]] constexpr auto map(Component which) const noexcept -> Component {
      return get(dakt::to_underlying(which));
    }

    /// @returns The component that is mapped to a single bit of a write mask
    [[nodiscard]] constexpr auto map(ComponentBit which) const noexcept -> Component {
      return map(componentFromBit(which));
    }

    /// @brief Computes the mask of components that are read
    ///
    /// For example, if only the X component is accessed and is mapped to Z, the resulting mask
    /// only has the Z component set. Useful to determine which parts of an operand to load.
    /// @param accessMask Write mask of the instruction that uses the swizzled operand
    [[nodiscard]] auto getReadMask(WriteMask accessMask) const noexcept -> WriteMask;

    /// @brief Compacts the swizzle according to an access mask
    ///
    /// For example, if Y and W are accessed, their mappings move to X and Y. The components above
    /// the ones that are accessed are undefined.
    [[nodiscard]] auto compact(WriteMask accessMask) const noexcept -> Swizzle;

    /// @returns Whether the swizzle reads a component for the given access mask
    [[nodiscard]] auto contains(Component which, WriteMask accessMask) const noexcept -> bool {
      return getReadMask(accessMask).test(componentBit(which));
    }

    /// @returns The encoding that the constructor takes
    [[nodiscard]] constexpr auto raw() const noexcept -> uint8t { return m_raw; }

    [[nodiscard]] constexpr auto operator==(const Swizzle& other) const noexcept -> bool = default;

    /// @returns The swizzle that maps every component to itself
    [[nodiscard]] static constexpr auto identity() noexcept -> Swizzle {
      return {Component::kX, Component::kY, Component::kZ, Component::kW};
    }

  private:
    static constexpr uint32t            kBitsPerComponent = 2U;

    uint8t                              m_raw             = 0U;

    [[nodiscard]] static constexpr auto encode(Component c, uint32t index) noexcept -> uint32t {
      return static_cast<uint32t>(dakt::to_underlying(c)) << (kBitsPerComponent * index);
    }
};

auto operator<<(dakt::ostream& os, Component component) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, ComponentBit component) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, WriteMask mask) -> dakt::ostream&;
auto operator<<(dakt::ostream& os, Swizzle swizzle) -> dakt::ostream&;

} // namespace dxbc_spv::util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_UTIL_SWIZZLE_HXX
