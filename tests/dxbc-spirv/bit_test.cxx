/// @file bit_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the bit field helpers and the integer-to-float conversions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <bit>
#include <cmath>
#include <cstdlib>
#include <limits>

#include <dxbc-spirv/util/bit.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

constexpr uint32t kF32Exp      = 8U;
constexpr uint32t kF32Mantissa = 23U;
constexpr uint32t kF64Exp      = 11U;
constexpr uint32t kF64Mantissa = 52U;
constexpr uint32t kF16Exp      = 5U;
constexpr uint32t kF16Mantissa = 10U;

constexpr uint32t kDwordBits   = 32U;

/// Odd step that visits widely spread 64-bit values
constexpr uint64t kStep        = 0x9E3779B97F4A7C15ULL;
constexpr uint32t kSteps       = 20000U;

void              checkFields(test::Checker& checker) {
  constexpr uint32t kValue   = 0xDEADBEEFU;
  constexpr uint32t kUnalign = 13U;
  constexpr uint32t kAlign   = 16U;

  checker.check(util::align(kUnalign, kAlign) == kAlign && util::align(kAlign, kAlign) == kAlign,
                "align");
  checker.check(util::align(0U, 0U) == 0U, "a size of zero has no alignment");

  // Compare every bit range with a bit by bit copy
  for (uint32t first = 0U; first < kDwordBits; first++) {
    for (uint32t count = 0U; first + count <= kDwordBits; count++) {
      uint32t extracted = 0U;
      uint32t inserted  = kValue;

      for (uint32t i = 0U; i < count; i++) {
        const uint32t SourceBit  = (kValue >> (first + i)) & 1U;
        const uint32t InsertBit  = (~kValue >> i) & 1U;
        extracted               |= SourceBit << i;
        inserted                 = (inserted & ~(1U << (first + i))) | (InsertBit << (first + i));
      }

      checker.check(util::bextract(kValue, first, count) == extracted, "bextract");
      checker.check(util::binsert(kValue, ~kValue, first, count) == inserted, "binsert");
    }
  }

  // The shift field of a Shader Model 3 destination token is signed
  constexpr uint32t kNibble       = 4U;
  constexpr uint32t kMinusOne     = 0xF0U;
  constexpr uint32t kLowest       = 0x80U;
  constexpr uint32t kHighest      = 0x70U;
  constexpr int8t   kLowestValue  = -8;
  constexpr int8t   kHighestValue = 7;

  checker.check(util::bextractSigned<int8t>(kMinusOne, kNibble, kNibble)
                  == -1
                  && util::bextractSigned<int8t>(kLowest, kNibble, kNibble)
                  == kLowestValue
                  && util::bextractSigned<int8t>(kHighest, kNibble, kNibble)
                  == kHighestValue
                  && util::bextractSigned<int8t>(kHighest, kNibble, 0U)
                  == 0,
                "bextractSigned");
}

/// @brief Converts with the rounding mode of the host and corrects the result
template <typename F> auto roundTowardsZero(int64t value) -> F {
  const auto Nearest = static_cast<F>(value);
  const auto Limit   = dakt::ldexp(F{1}, dakt::numeric_limits<int64t>::digits);

  // Rounding up to 2^63 leaves the range of the integer
  const bool bTooLarge =
    Nearest > F{0} && (Nearest >= Limit || static_cast<int64t>(Nearest) > value);
  const bool bTooSmall = Nearest < F{0} && static_cast<int64t>(Nearest) < value;

  return bTooLarge || bTooSmall ? dakt::nextafter(Nearest, F{0}) : Nearest;
}

void checkConversion(test::Checker& checker, int64t value) {
  const auto Float  = util::convertSintToFloatRtz<uint32t, kF32Exp, kF32Mantissa>(value);
  const auto Double = util::convertSintToFloatRtz<uint64t, kF64Exp, kF64Mantissa>(value);

  checker.check(Float == dakt::bit_cast<uint32t>(roundTowardsZero<float>(value)), "to float");
  checker.check(Double == dakt::bit_cast<uint64t>(roundTowardsZero<double>(value)), "to double");
}

void checkConversions(test::Checker& checker) {
  constexpr uint32t kQwordBits = 64U;
  uint64t           value      = 0U;

  for (uint32t i = 0U; i < kSteps; i++) {
    value                += kStep;

    // Cover all magnitudes, not only the large ones
    const uint64t Scaled  = value >> (i % kQwordBits);
    checkConversion(checker, static_cast<int64t>(Scaled));
    checkConversion(checker, static_cast<int64t>(0U - Scaled));
  }

  checkConversion(checker, 0);
  checkConversion(checker, 1);
  checkConversion(checker, -1);
  checkConversion(checker, dakt::numeric_limits<int64t>::max());
  checkConversion(checker, dakt::numeric_limits<int64t>::min());

  constexpr uint32t kMaxU64Float  = 0x5F7FFFFFU;
  constexpr uint16t kMinusTwoHalf = 0xC000U;
  checker.check(util::convertUintToFloatRtz<uint32t, kF32Exp, kF32Mantissa>(
                  dakt::numeric_limits<uint64t>::max())
                  == kMaxU64Float,
                "largest unsigned");
  checker.check(util::convertSintToFloatRtz<uint16t, kF16Exp, kF16Mantissa>(-2) == kMinusTwoHalf,
                "to 16-bit float");
}

auto run() -> int {
  test::Checker checker;

  checkFields(checker);
  checkConversions(checker);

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
