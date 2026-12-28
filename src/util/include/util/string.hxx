/// @file string.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Unicode transcoding and small string helpers
/// @version 0.1
/// @date 2026-12-23

#ifndef SWVK_UTIL_STRING_HXX
#define SWVK_UTIL_STRING_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <filesystem>
#include <iterator>
#include <ostream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace str {

/// @brief Character type of a Unicode encoding: 1 byte is UTF-8, 2 bytes UTF-16, 4 bytes UTF-32
template <typename T>
concept CodeUnit = dakt::integral<T>
                   && !dakt::same_as<T, bool>
                   && (sizeof(T) == 1U || sizeof(T) == 2U || sizeof(T) == 4U);

/// @brief Code point that stands in for input that cannot be decoded
inline constexpr uint32t kReplacementChar = U'?';

/// @brief Result of decoding one character
struct DecodedChar {
    /// The code point, or @ref kReplacementChar for malformed input
    uint32t codePoint = 0U;
    /// Number of code units the character took up in the input
    usize length      = 0U;
};

namespace detail {

inline constexpr uint32t kUtf8PayloadBits      = 6U;
inline constexpr uint32t kUtf8PayloadMask      = 0x3FU;
inline constexpr uint32t kUtf8ContinuationTag  = 0x80U;
inline constexpr uint32t kUtf8ContinuationMask = 0xC0U;

// Smallest lead byte of a sequence of 2, 3 and 4 bytes, and the first byte that leads nothing
inline constexpr uint32t kUtf8Lead2            = 0xC0U;
inline constexpr uint32t kUtf8Lead3            = 0xE0U;
inline constexpr uint32t kUtf8Lead4            = 0xF0U;
inline constexpr uint32t kUtf8LeadInvalid      = 0xF8U;

// First code point that needs 2, 3 and 4 bytes, and the first that UTF-8 cannot hold
inline constexpr uint32t kUtf8Limit1           = 0x80U;
inline constexpr uint32t kUtf8Limit2           = 0x800U;
inline constexpr uint32t kUtf8Limit3           = 0x10000U;
inline constexpr uint32t kUtf8Limit4           = 0x200000U;

inline constexpr uint32t kUtf16HighSurrogate   = 0xD800U;
inline constexpr uint32t kUtf16LowSurrogate    = 0xDC00U;
inline constexpr uint32t kUtf16SurrogateEnd    = 0xE000U;
inline constexpr uint32t kUtf16PayloadBits     = 10U;
inline constexpr uint32t kUtf16PayloadMask     = 0x3FFU;
inline constexpr uint32t kUtf16Supplementary   = 0x10000U;
inline constexpr uint32t kUnicodeEnd           = 0x110000U;

/// @returns The value of a code unit as an unsigned number, whatever the signedness of @c T
template <CodeUnit T> [[nodiscard]] constexpr auto unit(T value) noexcept -> uint32t {
  return static_cast<uint32t>(static_cast<dakt::make_unsigned_t<T>>(value));
}

template <CodeUnit T>
[[nodiscard]] constexpr auto decodeUtf8(dakt::span<const T> input) noexcept -> DecodedChar {
  constexpr uint32t kBitsAboveByte = 24U;

  const uint32t     First          = unit(input[0]);

  if (First < kUtf8Limit1) [[likely]] {
    // Basic ASCII character
    return {.codePoint = First, .length = 1U};
  }

  if (First < kUtf8Lead2) [[unlikely]] {
    // Character starts with a continuation byte, just skip until we find the next valid prefix
    usize length = 0U;

    while (length
           < input.size()
           && (unit(input[length]) & kUtf8ContinuationMask)
           == kUtf8ContinuationTag) {
      length += 1U;
    }

    return {.codePoint = kReplacementChar, .length = length};
  }

  // The number of leading 1 bits in the first byte determines the length of this character
  const auto Length = static_cast<usize>(dakt::countl_zero(~First << kBitsAboveByte));

  if (Length > input.size()) [[unlikely]] {
    return {.codePoint = kReplacementChar, .length = input.size()};
  }

  const auto Payload = [input](usize index) -> uint32t {
    return unit(input[index]) & kUtf8PayloadMask;
  };

  // Stays the replacement character for an invalid prefix
  uint32t codePoint = kReplacementChar;

  if (First < kUtf8Lead3) {
    codePoint = ((First & (kUtf8Lead3 - kUtf8Lead2 - 1U)) << kUtf8PayloadBits) | Payload(1U);
  } else if (First < kUtf8Lead4) {
    codePoint = ((First & (kUtf8Lead4 - kUtf8Lead3 - 1U)) << (2U * kUtf8PayloadBits))
                | (Payload(1U) << kUtf8PayloadBits)
                | Payload(2U);
  } else if (First < kUtf8LeadInvalid) {
    codePoint = ((First & (kUtf8LeadInvalid - kUtf8Lead4 - 1U)) << (3U * kUtf8PayloadBits))
                | (Payload(1U) << (2U * kUtf8PayloadBits))
                | (Payload(2U) << kUtf8PayloadBits)
                | Payload(3U);
  }

  return {.codePoint = codePoint, .length = Length};
}

template <CodeUnit T>
[[nodiscard]] constexpr auto decodeUtf16(dakt::span<const T> input) noexcept -> DecodedChar {
  const uint32t First = unit(input[0]);

  if (First < kUtf16HighSurrogate) [[likely]] {
    return {.codePoint = First, .length = 1U};
  }

  if (First < kUtf16LowSurrogate) {
    if (input.size() < 2U) [[unlikely]] {
      return {.codePoint = kReplacementChar, .length = input.size()};
    }

    return {
     .codePoint = kUtf16Supplementary
                  + ((First & kUtf16PayloadMask) << kUtf16PayloadBits)
                  + (unit(input[1]) & kUtf16PayloadMask),
     .length    = 2U,
    };
  }

  if (First < kUtf16SurrogateEnd) [[unlikely]] {
    // Stray low surrogate
    return {.codePoint = kReplacementChar, .length = 1U};
  }

  return {.codePoint = First, .length = 1U};
}

} // namespace detail

/// @brief Decodes a single character
/// @param input The rest of the input string. Must not be empty.
/// @returns The code point and the number of code units it took up. Malformed input gives
///          @ref kReplacementChar and skips to where decoding can resume.
template <CodeUnit T, usize Extent>
[[nodiscard]] constexpr auto decodeChar(dakt::span<const T, Extent> input) noexcept -> DecodedChar {
  if constexpr (sizeof(T) == 1U) {
    return detail::decodeUtf8(dakt::span<const T>(input));
  } else if constexpr (sizeof(T) == 2U) {
    return detail::decodeUtf16(dakt::span<const T>(input));
  } else {
    return {.codePoint = detail::unit(input[0]), .length = 1U};
  }
}

/// @brief Computes how many code units a character takes up
/// @tparam T Code unit type of the output encoding
/// @param codePoint Character to encode
/// @returns Number of code units, or 0 if the encoding cannot represent the character
template <CodeUnit T>
[[nodiscard]] constexpr auto encodedLength(uint32t codePoint) noexcept -> usize {
  if constexpr (sizeof(T) == 1U) {
    if (codePoint < detail::kUtf8Limit1) [[likely]] {
      return 1U;
    }
    if (codePoint < detail::kUtf8Limit2) {
      return 2U;
    }
    if (codePoint < detail::kUtf8Limit3) {
      return 3U;
    }
    return codePoint < detail::kUtf8Limit4 ? 4U : 0U;
  } else if constexpr (sizeof(T) == 2U) {
    if (codePoint < detail::kUtf16HighSurrogate) [[likely]] {
      return 1U;
    }
    if (codePoint < detail::kUtf16SurrogateEnd) {
      // Surrogate code points cannot be encoded
      return 0U;
    }
    if (codePoint < detail::kUtf16Supplementary) {
      return 1U;
    }
    return codePoint < detail::kUnicodeEnd ? 2U : 0U;
  } else {
    return 1U;
  }
}

/// @brief Encodes a character
/// @param output Where to write the character
/// @param codePoint Character to encode
/// @returns Number of code units written. 0 if the character cannot be encoded or does not fit.
template <CodeUnit T, usize Extent>
constexpr auto encodeChar(dakt::span<T, Extent> output, uint32t codePoint) noexcept -> usize {
  const usize Length = encodedLength<T>(codePoint);

  if (Length == 0U || Length > output.size()) {
    return 0U;
  }

  if constexpr (sizeof(T) == 1U) {
    // Lead byte prefix by sequence length; a single byte has none
    constexpr dakt::array<uint32t, 5> kLeadTags = {
     0U,
     0U,
     detail::kUtf8Lead2,
     detail::kUtf8Lead3,
     detail::kUtf8Lead4,
    };

    const auto Shift = [Length](usize index) -> uint32t {
      return detail::kUtf8PayloadBits * static_cast<uint32t>(Length - 1U - index);
    };

    output[0] = static_cast<T>(dakt::span(kLeadTags)[Length] | (codePoint >> Shift(0U)));

    for (usize i = 1U; i < Length; i++) {
      output[i] = static_cast<T>(detail::kUtf8ContinuationTag
                                 | ((codePoint >> Shift(i)) & detail::kUtf8PayloadMask));
    }
  } else if constexpr (sizeof(T) == 2U) {
    if (Length == 1U) {
      output[0] = static_cast<T>(codePoint);
    } else {
      const uint32t Offset = codePoint - detail::kUtf16Supplementary;
      output[0] =
        static_cast<T>(detail::kUtf16HighSurrogate + (Offset >> detail::kUtf16PayloadBits));
      output[1] = static_cast<T>(detail::kUtf16LowSurrogate + (Offset & detail::kUtf16PayloadMask));
    }
  } else {
    output[0] = static_cast<T>(codePoint);
  }

  return Length;
}

/// @brief Converts a string from one encoding to another, into a fixed buffer
///
/// Stops after a null character, which is written like any other, or at the end of @p src. The
/// output is null-terminated only if the input contains a null character. A character that does
/// not fit is left out; later, shorter characters may still be written.
/// @tparam D Output code unit type
/// @tparam S Input code unit type
/// @param dst Output buffer
/// @param src Input string
/// @returns Number of code units written to @p dst
template <CodeUnit D, usize Extent, CodeUnit S>
constexpr auto transcodeString(dakt::span<D, Extent> dst, dakt::basic_string_view<S> src) noexcept
  -> usize {
  dakt::span<const S> input(src);
  usize               total = 0U;

  while (!input.empty()) {
    const DecodedChar Decoded  = decodeChar(input);
    input                      = input.subspan(Decoded.length);
    total                     += encodeChar(dst.subspan(total), Decoded.codePoint);

    if (Decoded.codePoint == 0U) {
      break;
    }
  }

  return total;
}

/// @brief Computes the length of a string in another encoding
///
/// Counts what @ref transcodeString would write into a buffer that is large enough.
/// @tparam D Output code unit type
/// @param src Input string
/// @returns Number of output code units
template <CodeUnit D, CodeUnit S>
[[nodiscard]] constexpr auto transcodedLength(dakt::basic_string_view<S> src) noexcept -> usize {
  dakt::span<const S> input(src);
  usize               total = 0U;

  while (!input.empty()) {
    const DecodedChar Decoded  = decodeChar(input);
    input                      = input.subspan(Decoded.length);
    total                     += encodedLength<D>(Decoded.codePoint);

    if (Decoded.codePoint == 0U) {
      break;
    }
  }

  return total;
}

/// @brief Converts a string from one encoding to another
/// @tparam D Output code unit type
/// @param src Input string
/// @returns The whole of @p src in the output encoding
template <CodeUnit D, CodeUnit S>
[[nodiscard]] constexpr auto transcode(dakt::basic_string_view<S> src) -> dakt::basic_string<D> {
  dakt::basic_string<D> result(transcodedLength<D>(src), D{});
  transcodeString(dakt::span<D>(result), src);
  return result;
}

/// @brief Creates a UTF-8 string from a wide string
[[nodiscard]] auto fromWs(dakt::wstring_view ws) -> dakt::string;

/// @brief Creates a wide string from a UTF-8 string
[[nodiscard]] auto toWs(dakt::string_view mbs) -> dakt::wstring;

/// @brief Creates a file system path from a UTF-8 string
///
/// The path is wide, so that non-ASCII file names work regardless of the code page.
[[nodiscard]] auto toPath(dakt::string_view mbs) -> dakt::filesystem::path;

namespace detail {

template <typename T> void formatArg(dakt::ostream& stream, const T& arg) {
  if constexpr (dakt::is_array_v<T>) {
    // String literals and character arrays are written as the null-terminated strings they hold
    formatArg(stream, dakt::data(arg));
  } else if constexpr (dakt::convertible_to<const T&, const wchar_t*>) {
    stream << fromWs(arg);
  } else {
    stream << arg;
  }
}

} // namespace detail

/// @brief Concatenates the text form of every argument
///
/// Each argument is written with @c operator<<. Wide strings, including wide character arrays,
/// are converted to UTF-8.
template <typename... Args> [[nodiscard]] auto format(const Args&... args) -> dakt::string {
  dakt::ostringstream stream;
  (detail::formatArg(stream, args), ...);
  return stream.str();
}

/// @brief Copies a string into a fixed buffer
///
/// Truncates @p src if necessary, and fills the rest of @p dst with null characters, so the
/// result is always null-terminated unless @p dst is empty.
/// @param dst Output buffer
/// @param src String to copy, up to its first null character
inline void strlcpy(dakt::span<char> dst, dakt::string_view src) {
  if (dst.empty()) {
    return;
  }

  const dakt::string_view Text   = src.substr(0U, src.find('\0'));
  const usize             Copied = dakt::min(Text.size(), dst.size() - 1U);

  dakt::ranges::copy(Text.substr(0U, Copied), dst.begin());
  dakt::ranges::fill(dst.subspan(Copied), '\0');
}

/// @brief Split string at one or more delimiter characters
/// @param string String to split
/// @param delims Delimiter characters
/// @returns The non-empty substrings between delimiters
[[nodiscard]] inline auto split(dakt::string_view string, dakt::string_view delims = " ")
  -> dakt::vector<dakt::string_view> {
  dakt::vector<dakt::string_view> tokens;

  for (usize start = 0U; start < string.size();) {
    // Find first delimiter
    const usize End = string.find_first_of(delims, start);

    // Add non-empty tokens
    if (start != End) {
      tokens.emplace_back(string.substr(start, End - start));
    }

    // Break at the end of string
    if (End == dakt::string_view::npos) {
      break;
    }

    start = End + 1U;
  }

  return tokens;
}

/// @brief Converts an ASCII letter to lower case and leaves every other character alone
[[nodiscard]] constexpr auto toLower(char unit) noexcept -> char {
  return (unit >= 'A' && unit <= 'Z') ? static_cast<char>(unit + ('a' - 'A')) : unit;
}

/// @brief Compares two strings, ignoring the case of ASCII letters
[[nodiscard]] constexpr auto compareCaseInsensitive(dakt::string_view a,
                                                    dakt::string_view b) noexcept -> bool {
  return dakt::ranges::equal(
    a, b, [](char l, char r) noexcept -> bool { return toLower(l) == toLower(r); });
}

/// @brief Converts the ASCII letters of a string to lower case
[[nodiscard]] inline auto toLower(dakt::string str) -> dakt::string {
  for (char& unit : str) {
    unit = toLower(unit);
  }

  return str;
}

} // namespace str

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_STRING_HXX
