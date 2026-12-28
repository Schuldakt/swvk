/// @file vle_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the variable-length encoding
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <span>

#include <dxbc-spirv/util/vle.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

namespace vle           = util::vle;

using Buffer            = dakt::array<uint8t, vle::kMaxEncodedSize>;

constexpr uint64t kStep = 0x9E3779B97F4A7C15ULL;

/// @brief Size table as DXVK writes it
constexpr auto referenceSize(uint64t sym) -> usize {
  constexpr dakt::array<uint64t, 8> kLimits = {
   0x3FULL,
   0x1FFFULL,
   0xFFFFFULL,
   0x7FFFFFFULL,
   0x3FFFFFFFFULL,
   0x1FFFFFFFFFFULL,
   0xFFFFFFFFFFFFULL,
   0x7FFFFFFFFFFFFFULL,
  };
  constexpr uint32t kSignShift = 63U;

  if ((sym >> kSignShift) != 0U) {
    sym = 0U - sym;
  }

  usize size = 1U;

  for (const uint64t Limit : kLimits) {
    size += sym > Limit ? 1U : 0U;
  }

  return size;
}

void checkSymbol(test::Checker& checker, uint64t sym) {
  Buffer      buffer{};
  const usize Size = vle::encode(sym, buffer);

  checker.check(Size == referenceSize(sym) && vle::encodedSize(sym) == Size, "encoded size");

  const dakt::span<uint8t> Encoded(buffer.data(), Size);
  uint64t                  decoded = 0U;
  checker.check(vle::decode(decoded, Encoded) == Size && decoded == sym, "round trip");

  decoded = 1U;
  checker.check(vle::decode(decoded, Encoded.first(Size - 1U)) == 0U && decoded == 1U,
                "decoding truncated data fails");
  checker.check(vle::encode(sym, Encoded.first(Size - 1U)) == 0U,
                "encoding into a small buffer fails");
}

void checkSymbols(test::Checker& checker) {
  constexpr uint32t kBits  = 64U;
  constexpr uint32t kSteps = 100000U;
  constexpr uint32t kSmall = 0x5000U;

  for (uint32t i = 0U; i < kSmall; i++) {
    checkSymbol(checker, i);
    checkSymbol(checker, 0U - uint64t{i});
  }

  for (uint32t i = 0U; i < kBits; i++) {
    const uint64t Power = uint64t{1} << i;
    checkSymbol(checker, Power - 1U);
    checkSymbol(checker, Power);
    checkSymbol(checker, 0U - Power);
    checkSymbol(checker, ~Power);
  }

  uint64t value = 0U;

  for (uint32t i = 0U; i < kSteps; i++) {
    value += kStep;
    checkSymbol(checker, value >> (i % kBits));
  }
}

/// @brief Vectors computed with DXVK's encoder, since cached shaders depend on the exact bytes
void checkBytes(test::Checker& checker) {
  constexpr uint64t kMinusOne = 0xFFFFFFFFFFFFFFFFULL;
  constexpr uint64t kTwoBytes = 0x1234U;
  constexpr uint64t kEight    = 0x0055667788990011ULL;
  constexpr uint64t kNine     = 0x1122334455667788ULL;

  Buffer            buffer{};
  constexpr Buffer  kMinusOneBytes = {0x7F};
  checker.check(vle::encode(kMinusOne, buffer) == 1U && buffer == kMinusOneBytes, "-1");

  buffer                          = {};
  constexpr Buffer kTwoBytesBytes = {0x92, 0x34};
  checker.check(vle::encode(kTwoBytes, buffer) == 2U && buffer == kTwoBytesBytes, "two bytes");

  buffer                       = {};
  constexpr Buffer kEightBytes = {0xFE, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00, 0x11};
  checker.check(vle::encode(kEight, buffer) == vle::kMaxEncodedSize - 1U && buffer == kEightBytes,
                "eight bytes");

  buffer                      = {};
  constexpr Buffer kNineBytes = {0xFF, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  checker.check(vle::encode(kNine, buffer) == vle::kMaxEncodedSize && buffer == kNineBytes,
                "nine bytes");
}

auto run() -> int {
  test::Checker checker;

  checkSymbols(checker);
  checkBytes(checker);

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
