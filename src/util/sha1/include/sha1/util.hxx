/// @file util.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief SHA-1 hash value with comparison and formatting
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SHA1_UTIL_HXX
#define SWVK_SHA1_UTIL_HXX

#include <core/config>

#include <span>
#include <string>

#include <sha1/sha1.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief One piece of a message to hash
struct Sha1Data {
    const void* data = nullptr;
    usize       size = 0U;
};

/// @brief SHA-1 hash
class Sha1Hash {

  public:
    constexpr Sha1Hash() noexcept = default;

    constexpr explicit Sha1Hash(const Sha1Digest& digest) noexcept
        : m_digest(digest) {}

    /// @returns The digest as 40 lower-case hexadecimal digits
    [[nodiscard]] auto toString() const -> dakt::string;

    /// @returns The little-endian 32-bit value at bytes @c 4*id to @c 4*id+3 of the digest
    /// @param id Index of the value, less than 5
    [[nodiscard]] constexpr auto dword(uint32t id) const noexcept -> uint32t {
      uint32t value = 0U;
      uint32t shift = 0U;

      for (const uint8t Byte :
           dakt::span(m_digest).subspan(sizeof(uint32t) * id, sizeof(uint32t))) {
        value |= uint32t{Byte} << shift;
        shift += bit::kBitsPerByte;
      }

      return value;
    }

    [[nodiscard]] constexpr auto operator==(const Sha1Hash&) const noexcept -> bool = default;

    /// @brief Hashes a byte buffer
    [[nodiscard]] static auto compute(const void* data, usize size) noexcept -> Sha1Hash;

    /// @brief Hashes the concatenation of several buffers
    [[nodiscard]] static auto compute(dakt::span<const Sha1Data> chunks) noexcept -> Sha1Hash;

    /// @brief Hashes the object representation of @p data
    template <typename T> [[nodiscard]] static auto compute(const T& data) noexcept -> Sha1Hash {
      return compute(&data, sizeof(T));
    }

    [[nodiscard]] constexpr auto digest() const noexcept -> const Sha1Digest& { return m_digest; }

  private:
    Sha1Digest m_digest = {};
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SHA1_UTIL_HXX
