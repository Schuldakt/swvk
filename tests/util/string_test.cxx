/// @file string_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the Unicode transcoding and string helpers against the DXVK behavior
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <support/check.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr uint32t kSurrogateBegin = 0xD800U;
constexpr uint32t kSurrogateEnd   = 0xE000U;
constexpr uint32t kUnicodeEnd     = 0x110000U;
constexpr uint32t kUtf8End        = 0x200000U;

/// @brief Decodes a whole buffer the way transcodeString walks it
template <typename T> auto decodeAll(dakt::span<const T> input) -> dakt::vector<uint32t> {
  dakt::vector<uint32t> result;

  while (!input.empty()) {
    const str::DecodedChar Decoded = str::decodeChar(input);
    result.push_back(Decoded.codePoint);
    input = input.subspan(Decoded.length);
  }

  return result;
}

/// @brief Every code point survives a trip through UTF-8 and UTF-16 with the expected length
void checkRoundTrip(test::Checker& checker) {
  constexpr uint32t        kTwoBytes   = 0x80U;
  constexpr uint32t        kThreeBytes = 0x800U;
  constexpr uint32t        kFourBytes  = 0x10000U;

  dakt::array<char, 4>     utf8{};
  dakt::array<char16_t, 2> utf16{};
  dakt::array<char32_t, 1> utf32{};

  bool                     lengths8    = true;
  bool                     lengths16   = true;
  bool                     roundTrip8  = true;
  bool                     roundTrip16 = true;
  bool                     roundTrip32 = true;

  for (uint32t codePoint = 0U; codePoint < kUnicodeEnd; codePoint++) {
    const bool bSurrogate = codePoint >= kSurrogateBegin && codePoint < kSurrogateEnd;

    usize      expected8  = 4U;
    if (codePoint < kTwoBytes) {
      expected8 = 1U;
    } else if (codePoint < kThreeBytes) {
      expected8 = 2U;
    } else if (codePoint < kFourBytes) {
      expected8 = 3U;
    }

    const usize Written8 = str::encodeChar(dakt::span(utf8), codePoint);
    lengths8 =
      lengths8 && Written8 == expected8 && str::encodedLength<char>(codePoint) == expected8;

    const str::DecodedChar Decoded8 = str::decodeChar(dakt::span<const char>(utf8).first(Written8));
    roundTrip8       = roundTrip8 && Decoded8.codePoint == codePoint && Decoded8.length == Written8;

    usize expected16 = codePoint < kFourBytes ? 1U : 2U;
    if (bSurrogate) {
      expected16 = 0U;
    }

    const usize Written16 = str::encodeChar(dakt::span(utf16), codePoint);
    lengths16 =
      lengths16 && Written16 == expected16 && str::encodedLength<char16_t>(codePoint) == expected16;

    if (!bSurrogate) {
      const str::DecodedChar Decoded16 =
        str::decodeChar(dakt::span<const char16_t>(utf16).first(Written16));
      roundTrip16 =
        roundTrip16 && Decoded16.codePoint == codePoint && Decoded16.length == Written16;
    }

    const usize            Written32 = str::encodeChar(dakt::span(utf32), codePoint);
    const str::DecodedChar Decoded32 = str::decodeChar(dakt::span<const char32_t>(utf32));
    roundTrip32 = roundTrip32 && Written32 == 1U && Decoded32.codePoint == codePoint;
  }

  checker.check(lengths8, "UTF-8 encoded lengths");
  checker.check(lengths16, "UTF-16 encoded lengths");
  checker.check(roundTrip8, "UTF-8 round trip");
  checker.check(roundTrip16, "UTF-16 round trip");
  checker.check(roundTrip32, "UTF-32 round trip");

  checker.check(str::encodedLength<char16_t>(kUnicodeEnd) == 0U, "UTF-16 rejects past U+10FFFF");
  checker.check(str::encodedLength<char>(kUtf8End - 1U) == 4U, "UTF-8 takes 21-bit values");
  checker.check(str::encodedLength<char>(kUtf8End) == 0U, "UTF-8 rejects larger values");
  checker.check(str::encodeChar(dakt::span(utf8).first(2U), U'€') == 0U,
                "a character that does not fit is not written");
}

void checkKnownEncodings(test::Checker& checker) {
  // U+00E9, U+20AC and U+1D11E: two, three and four bytes in UTF-8, a surrogate pair in UTF-16
  constexpr dakt::string_view    kUtf8  = dakt::string_view("\xC3\xA9\xE2\x82\xAC\xF0\x9D\x84\x9E");
  constexpr dakt::u16string_view kUtf16 = dakt::u16string_view(u"\u00E9\u20AC\U0001D11E");
  constexpr dakt::u32string_view kUtf32 = dakt::u32string_view(U"\u00E9\u20AC\U0001D11E");

  checker.check(str::transcode<char16_t>(kUtf8) == kUtf16, "UTF-8 to UTF-16");
  checker.check(str::transcode<char32_t>(kUtf8) == kUtf32, "UTF-8 to UTF-32");
  checker.check(str::transcode<char>(kUtf16) == kUtf8, "UTF-16 to UTF-8");
  checker.check(str::transcode<char>(kUtf32) == kUtf8, "UTF-32 to UTF-8");
  checker.check(str::transcode<char16_t>(kUtf32) == kUtf16, "UTF-32 to UTF-16");
  checker.check(str::transcodedLength<char16_t>(kUtf8) == 4U, "transcodedLength");

  checker.check(str::fromWs(L"h\u00E9llo") == "h\xC3\xA9llo", "fromWs");
  checker.check(str::toWs("h\xC3\xA9llo") == L"h\u00E9llo", "toWs");
  checker.check(str::toPath("dir/file.log") == dakt::filesystem::path("dir/file.log"), "toPath");
}

void checkMalformed(test::Checker& checker) {
  constexpr uint32t kBad    = str::kReplacementChar;

  const auto        Decode8 = [](dakt::string_view text) -> dakt::vector<uint32t> {
    return decodeAll(dakt::span<const char>(text));
  };

  const auto Decode16 = [](dakt::u16string_view text) -> dakt::vector<uint32t> {
    return decodeAll(dakt::span<const char16_t>(text));
  };

  checker.check(Decode8(dakt::string_view("\x80\x80"
                                          "a"))
                  == dakt::vector<uint32t>{kBad, U'a'},
                "a run of continuation bytes is one replacement");
  checker.check(Decode8(dakt::string_view("a\xE2\x82")) == dakt::vector<uint32t>{U'a', kBad},
                "a truncated sequence consumes the rest");
  checker.check(Decode8(dakt::string_view("\xF8\x80\x80\x80\x80"
                                          "a"))
                  == dakt::vector<uint32t>{kBad, U'a'},
                "an invalid five-byte prefix skips five bytes");
  checker.check(Decode8(dakt::string_view("\xFF"
                                          "abc"))
                  == dakt::vector<uint32t>{kBad},
                "0xFF consumes the rest of a short string");

  constexpr uint32t kUnpairedHigh = 0x10000U + (0x41U & 0x3FFU);
  checker.check(Decode16(dakt::u16string_view(u"\xD800")) == dakt::vector<uint32t>{kBad},
                "a high surrogate at the end is replaced");
  checker.check(Decode16(dakt::u16string_view(u"\xDC00"
                                              u"a"))
                  == dakt::vector<uint32t>{kBad, U'a'},
                "a stray low surrogate is replaced");
  checker.check(Decode16(dakt::u16string_view(u"\xD800"
                                              u"A"))
                  == dakt::vector<uint32t>{kUnpairedHigh},
                "a high surrogate combines with whatever follows, as upstream does");
}

void checkFixedBuffer(test::Checker& checker) {
  constexpr usize kNameSize            = 8U;
  // Length of "ab\0cd": the zero in the middle is part of the string
  constexpr usize      kWithZeroLength = 5U;

  dakt::array<char, 2> tiny{};
  checker.check(str::transcodeString(dakt::span(tiny), dakt::u16string_view(u"a\u20ACb"))
                  == 2U
                  && dakt::string_view(tiny.data(), tiny.size())
                  == "ab",
                "a character that does not fit is skipped and shorter ones still land");

  dakt::array<wchar_t, kNameSize> wide{};
  wide.fill(L'x');
  checker.check(str::transcodeString(dakt::span(wide), dakt::string_view("ab\0cd", kWithZeroLength))
                  == 3U
                  && dakt::wstring_view(wide.data())
                  == L"ab",
                "transcoding stops after a null character and writes it");

  dakt::array<char, kNameSize> name{};
  name.fill('x');
  str::strlcpy(name, "abc");
  checker.check(name == dakt::array<char, kNameSize>{'a', 'b', 'c'}, "strlcpy pads with nulls");

  str::strlcpy(name, "0123456789");
  checker.check(dakt::string_view(name.data()) == "0123456", "strlcpy truncates and terminates");

  str::strlcpy(dakt::span<char>(), "abc");
}

void checkHelpers(test::Checker& checker) {
  using Tokens = dakt::vector<dakt::string_view>;

  checker.check(str::split("a b  c") == Tokens{"a", "b", "c"}, "split on spaces");
  checker.check(str::split(";a;;b;", ";") == Tokens{"a", "b"}, "split drops empty tokens");
  checker.check(str::split("a,b;c", ",;") == Tokens{"a", "b", "c"}, "split on several delimiters");
  checker.check(str::split("").empty() && str::split("   ").empty(), "split of nothing");

  checker.check(str::toLower("SwToR.EXE 123 [Az]") == "swtor.exe 123 [az]", "toLower");

  constexpr int       kNumber = 42;
  const dakt::wstring Wide    = L"w\u00E9";
  const dakt::string  Text    = str::format("n=", kNumber, " f=", 1.5F, ' ', Wide.c_str(), L"!");
  checker.check(Text == "n=42 f=1.5 w\xC3\xA9!", "format");
  checker.check(str::format().empty(), "format of nothing");
}

auto run() -> int {
  test::Checker checker;

  checkRoundTrip(checker);
  checkKnownEncodings(checker);
  checkMalformed(checker);
  checkFixedBuffer(checker);
  checkHelpers(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
