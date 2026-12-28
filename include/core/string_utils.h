/// @file string_utils.h
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Core string utilities including std::string_view extensions and hashing.
/// @version 0.1
/// @date 2026-06-30
#ifndef DAKTLIB_CORE_STRING_UTILS_H
#define DAKTLIB_CORE_STRING_UTILS_H

#include <core/config>
#include <string_view>
#include <utility>

#ifndef DAKTLIB_HAS_NO_PRAGMA_SYSTEM_HEADER
  #pragma GCC system_header
#endif

DAKTLIB_BEGIN_NAMESPACE_DAKT

/// @brief Trims leading and trailing whitespace from a string_view.
/// @param s The string_view to trim.
/// @return A smaller std::string_view with whitespace removed.
///
/// Example:
/// @code
///   std::string_view s = "  hello world  ";
///   std::string_view trimmed = dakt::trim(s); // "hello world"
/// @endcode
[[nodiscard]] constexpr auto trim(std::string_view s) noexcept -> std::string_view {
  auto start = s.find_first_not_of(" \t\n\r\f\v");
  if (start == std::string_view::npos) { return std::string_view{}; }
  auto end = s.find_last_not_of(" \t\n\r\f\v");
  return s.substr(start, end - start + 1);
}

/// @brief Splits a string_view by a delimiter and invokes a callback with each piece.
///        Zero-allocation pattern.
/// @tparam F Callback type invocable with std::string_view.
/// @param s The string_view to split.
/// @param delimiter The character to split by.
/// @param callback The function to invoke for each split piece.
///
/// Example:
/// @code
///   dakt::split("a,b,c", ',', [](std::string_view piece) {
///     // piece will be "a", "b", "c"
///   });
/// @endcode
template <typename F>
constexpr void split(std::string_view s, char delimiter, F&& callback) noexcept(
  noexcept(std::forward<F>(callback)(std::string_view{}))
) {
  usize start = 0;
  usize end   = s.find(delimiter);
  while (end != std::string_view::npos) {
    std::forward<F>(callback)(s.substr(start, end - start));
    start = end + 1;
    end   = s.find(delimiter, start);
  }
  std::forward<F>(callback)(s.substr(start));
}

/// @brief Standard 32-bit FNV-1a hash algorithm.
/// @param s The string_view to hash.
/// @return The 32-bit FNV-1a hash value.
///
/// Example:
/// @code
///   constexpr uint32t hash = dakt::fnv1a("test");
/// @endcode
[[nodiscard]] constexpr auto fnv1a(std::string_view s) noexcept -> uint32t {
  constexpr uint32t kOffsetBasis = 0x811c9dc5;
  constexpr uint32t kPrime       = 0x01000193;

  uint32t hash = kOffsetBasis;
  for (char cch : s) {
    hash ^= static_cast<uint32t>(static_cast<unsigned char>(cch));
    hash *= kPrime;
  }
  return hash;
}

DAKTLIB_END_NAMESPACE_DAKT

#endif // DAKTLIB_CORE_STRING_UTILS_H
