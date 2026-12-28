/// @file hash.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Hashing helpers for types that provide their own hash and equality
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_HASH_HXX
#define SWVK_SWTOR_VK_HASH_HXX

#include <core/config>

#include <util/env.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Equality function object for types with an @c eq method
struct SwvkEq {
    template <typename T> [[nodiscard]] auto operator()(const T& a, const T& b) const -> bool {
      return a.eq(b);
    }
};

/// @brief Hash function object for types with a @c hash method
struct SwvkHash {
    template <typename T> [[nodiscard]] auto operator()(const T& object) const -> usize {
      return object.hash();
    }
};

/// @brief Combines hash values with FNV-1a
///
/// Feed it the hash of each member of an object, then read the result.
class SwvkHashState {

  public:
    /// @brief Mixes a hash value into the state
    constexpr void add(usize hash) noexcept {
      m_value ^= hash;
      m_value *= kPrime;
    }

    /// @returns The combined hash
    [[nodiscard]] constexpr auto value() const noexcept -> usize { return m_value; }

    constexpr explicit           operator usize() const noexcept { return m_value; }

  private:
    // FNV offset basis and prime for the width of usize
    static constexpr usize kOffset = env::is32BitHostPlatform()
                                       ? static_cast<usize>(0x811C9DC5U)
                                       : static_cast<usize>(0xCBF29CE484222325ULL);
    static constexpr usize kPrime  = env::is32BitHostPlatform()
                                       ? static_cast<usize>(0x01000193U)
                                       : static_cast<usize>(0x00000100000001B3ULL);

    usize                  m_value = kOffset;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_HASH_HXX
