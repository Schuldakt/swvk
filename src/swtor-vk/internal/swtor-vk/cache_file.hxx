/// @file cache_file.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Writes and reads the values in cache files
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_SWTOR_VK_INTERNAL_CACHE_FILE_HXX
#define SWVK_SWTOR_VK_INTERNAL_CACHE_FILE_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace cache_file {

/// @brief Values that can be stored as their bytes. Padding would make files differ at random.
template <typename T>
concept Storable = dakt::has_unique_object_representations_v<T> && !dakt::is_pointer_v<T>;

/// @brief Writes values one after another into memory
class CacheWriter {

  public:
    template <Storable T> void write(const T& value) {
      writeBytes(dakt::as_bytes(dakt::span(&value, 1U)));
    }

    void writeString(dakt::string_view string) {
      write(static_cast<uint16t>(string.size()));
      writeBytes(dakt::as_bytes(dakt::span(string)));
    }

    void writeBytes(dakt::span<const dakt::byte> bytes) {
      m_data.insert(m_data.end(), bytes.begin(), bytes.end());
    }

    [[nodiscard]] auto data() const noexcept -> dakt::span<const dakt::byte> { return m_data; }

  private:
    dakt::vector<dakt::byte> m_data;
};

/// @brief Reads values one after another from memory
///
/// Once a read fails, all others do, so it is enough to check at the end.
class CacheReader {

  public:
    explicit CacheReader(dakt::span<const dakt::byte> data) noexcept
        : m_data(data) {}

    /// @returns The value, or a default one if there is not enough data
    template <Storable T> [[nodiscard]] auto read() -> T {
      dakt::array<dakt::byte, sizeof(T)> bytes = {};
      dakt::ranges::copy(readBytes(sizeof(T)), bytes.begin());
      return dakt::bit_cast<T>(bytes);
    }

    [[nodiscard]] auto readString() -> dakt::string {
      dakt::string result;

      for (const dakt::byte Byte : readBytes(read<uint16t>())) {
        result.push_back(static_cast<char>(Byte));
      }

      return result;
    }

    [[nodiscard]] auto isValid() const noexcept -> bool { return m_valid; }

    /// @returns The bytes that have not been read yet
    [[nodiscard]] auto remaining() const noexcept -> dakt::span<const dakt::byte> { return m_data; }

    [[nodiscard]] auto isAtEnd() const noexcept -> bool { return m_data.empty(); }

  private:
    dakt::span<const dakt::byte> m_data;
    bool                         m_valid = true;

    auto                         readBytes(usize size) noexcept -> dakt::span<const dakt::byte> {
      if (!m_valid || size > m_data.size()) {
        m_valid = false;
        return {};
      }

      const auto Result = m_data.first(size);
      m_data            = m_data.subspan(size);
      return Result;
    }
};

/// @returns Hash of the bytes, to recognize damaged files
[[nodiscard]] inline auto computeChecksum(dakt::span<const dakt::byte> data) -> uint64t {
  const void* pBytes = data.data();
  return bit::fnv1aHash(static_cast<const unsigned char*>(pBytes), data.size());
}

} // namespace cache_file

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_INTERNAL_CACHE_FILE_HXX
