/// @file byte_reader_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks bounds-checked reads
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <cstdlib>
#include <span>
#include <string>

#include <dxbc-spirv/util/byte_reader.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using util::ByteReader;
using util::FourCC;

enum class Token : uint16t {
  kNone  = 0U,
  kKnown = 0x0201U,
};

/// Bytes 1, 2, 3 ...
constexpr dakt::array<uint8t, 16> kData = {
 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10};

void checkNumbers(test::Checker& checker) {
  constexpr uint32t kSecondWord = 0x06050403U;
  constexpr uint64t kThirdQword = 0x0E0D0C0B0A090807ULL;
  constexpr usize   kOffset     = 14U;

  ByteReader        reader(kData);
  Token             token{};
  uint32t           word  = 0U;
  uint64t           qword = 0U;

  checker.check(reader.read(token) && token == Token::kKnown, "enum");
  checker.check(reader.read(word) && word == kSecondWord, "32-bit number");
  checker.check(reader.read(qword) && qword == kThirdQword, "64-bit number");
  checker.check(reader.getOffset()
                  == kOffset
                  && reader.getRemaining()
                  == 2U
                  && reader.getSize()
                  == kData.size(),
                "offsets");

  checker.check(
    !reader.read(word) && !reader && word == kSecondWord && reader.getOffset() == kOffset,
    "reading past the end fails");

  constexpr uint32t kFirstWord = 0x04030201U;
  float             value      = 0.0F;
  reader                       = ByteReader(kData);
  checker.check(reader.read(value) && value == dakt::bit_cast<float>(kFirstWord), "float");
}

void checkRanges(test::Checker& checker) {
  constexpr usize kOffset = 5U;
  ByteReader      reader(kData);

  checker.check(!ByteReader() && !ByteReader(dakt::span<const uint8t>()), "no data");
  checker.check(
    reader.skip(4U) && !reader.skip(kData.size()) && !reader && reader.getOffset() == 4U,
    "skipping past the end fails");

  ByteReader part = reader.getRangeRelative(1U, 2U);
  uint8t     byte = 0U;
  checker.check(
    static_cast<bool>(part) && part.getSize() == 2U && part.read(byte) && byte == kData[kOffset],
    "relative range");
  checker.check(static_cast<bool>(reader.getRange(kData.size(), 0U))
                  && !reader.getRange(kData.size(), 1U)
                  && !reader.getRange(kData.size() + 1U, 0U)
                  && !reader.getRangeRelative(~usize{0}, 1U),
                "ranges out of bounds");

  reader.moveTo(~usize{0});
  checker.check(reader.getRemaining() == 0U, "moving stops at the end");
}

void checkText(test::Checker& checker) {
  constexpr dakt::array<char, 10> kText = {'C', 'T', 'A', 'B', 'a', 'b', '\0', 'c', 'd', 'e'};
  const auto                      Bytes = dakt::bit_cast<dakt::array<uint8t, 10>>(kText);

  ByteReader                      reader(Bytes);
  FourCC                          code;
  checker.check(reader.read(code) && code == FourCC("CTAB") && code != FourCC("CTA"),
                "four-character code");

  dakt::string name;
  checker.check(reader.readString(name) && name == "ab", "null-terminated string");
  checker.check(!reader.readString(name) && name == "abcde", "string without an end");
  checker.check(!reader.read(code) && code == FourCC("CTAB"), "code past the end");

  constexpr dakt::array<char, 4> kPadded = {'a', 'b', ' ', ' '};
  checker.check(FourCC("ab").chars == kPadded, "short codes are padded");
}

auto run() -> int {
  test::Checker checker;

  checkNumbers(checker);
  checkRanges(checker);
  checkText(checker);

  return checker.exitCode();
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::dxbc_spv::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
