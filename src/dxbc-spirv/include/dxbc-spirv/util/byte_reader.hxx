/// @file byte_reader.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Bounds-checked reads from a byte array
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_UTIL_BYTE_READER_HXX
#define SWVK_DXBC_SPIRV_UTIL_BYTE_READER_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::util {

/// @brief Four-character code
struct FourCC {
    constexpr FourCC() = default;

    /// @brief Creates a code from up to four characters. Shorter names are padded with spaces.
    constexpr explicit FourCC(dakt::string_view name) noexcept {
      chars.fill(' ');
      dakt::ranges::copy(name.substr(0U, chars.size()), chars.begin());
    }

    [[nodiscard]] constexpr auto operator==(const FourCC& other) const noexcept -> bool = default;

    dakt::array<char, 4U>        chars{};
};

/// @brief Safely reads data from a byte array
///
/// The first read past the end puts the reader in a failed state, which it does not leave.
class ByteReader {
  public:
    /// @brief Creates a reader without data, in the failed state
    constexpr ByteReader() = default;

    /// @param data The bytes to read, which must outlive the reader. A null pointer gives a reader
    ///             in the failed state.
    constexpr explicit ByteReader(dakt::span<const uint8t> data) noexcept
        : m_data(data)
        , m_failed(data.data() == nullptr) {}

    /// @returns All bytes of the array, regardless of the current offset
    [[nodiscard]] constexpr auto getData() const noexcept -> dakt::span<const uint8t> {
      return m_data;
    }

    /// @returns Size of the byte array
    [[nodiscard]] constexpr auto getSize() const noexcept -> usize { return m_data.size(); }

    /// @returns Number of bytes left to read
    [[nodiscard]] constexpr auto getRemaining() const noexcept -> usize {
      // The offset never exceeds the size
      return m_data.size() - m_offset;
    }

    /// @returns Current read offset
    [[nodiscard]] constexpr auto getOffset() const noexcept -> usize { return m_offset; }

    /// @returns Reader for a part of the array, or a failed reader if it is out of bounds
    [[nodiscard]] constexpr auto getRange(usize offset, usize size) const noexcept -> ByteReader {
      if (offset > m_data.size() || size > m_data.size() - offset) {
        return {};
      }

      return ByteReader(m_data.subspan(offset, size));
    }

    /// @returns Reader for a part of the array that starts at @p offset from the current offset
    [[nodiscard]] constexpr auto getRangeRelative(usize offset, usize size) const noexcept
      -> ByteReader {
      return offset <= getRemaining() ? getRange(m_offset + offset, size) : ByteReader();
    }

    /// @brief Moves the read offset, at most to the end
    constexpr void moveTo(usize offset) noexcept { m_offset = dakt::min(offset, m_data.size()); }

    /// @brief Advances the read offset
    /// @returns Whether the resulting offset is in bounds. If not, the offset does not change.
    constexpr auto skip(usize count) noexcept -> bool {
      if (count > getRemaining()) {
        m_failed = true;
        return false;
      }

      m_offset += count;
      return true;
    }

    /// @brief Reads a number or enum value, stored as little endian
    /// @returns Whether there was enough data. If not, @p dst does not change.
    template <typename T>
      requires((dakt::is_arithmetic_v<T> && !dakt::same_as<T, bool>) || dakt::is_enum_v<T>)
    constexpr auto read(T& dst) noexcept -> bool {
      dakt::array<uint8t, sizeof(T)> bytes{};

      if (!read(dakt::span<uint8t>(bytes))) {
        return false;
      }

      dst = dakt::bit_cast<T>(bytes);
      return true;
    }

    /// @brief Reads as many bytes as @p dst has room for
    /// @returns Whether there was enough data. If not, @p dst does not change.
    constexpr auto read(dakt::span<uint8t> dst) noexcept -> bool {
      const usize Offset = m_offset;

      if (!skip(dst.size())) {
        return false;
      }

      dakt::ranges::copy(m_data.subspan(Offset, dst.size()), dst.begin());
      return true;
    }

    /// @brief Reads a four-character code
    constexpr auto read(FourCC& dst) noexcept -> bool {
      dakt::array<uint8t, 4U> bytes{};

      if (!read(dakt::span<uint8t>(bytes))) {
        return false;
      }

      dst.chars = dakt::bit_cast<dakt::array<char, 4U>>(bytes);
      return true;
    }

    /// @brief Appends a null-terminated string to @p str
    /// @returns Whether the null terminator was found. The characters before the end of the data
    ///          are appended in either case.
    constexpr auto readString(dakt::string& str) -> bool {
      char ch = '\0';

      while (read(ch) && ch != '\0') {
        str.push_back(ch);
      }

      return !m_failed;
    }

    /// @returns Whether no read has failed so far
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return !m_failed; }

  private:
    dakt::span<const uint8t> m_data;
    usize                    m_offset = 0U;
    bool                     m_failed = true;
};

} // namespace dxbc_spv::util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_UTIL_BYTE_READER_HXX
