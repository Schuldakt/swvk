/// @file float16_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the 16-bit float conversions with the bit-level algorithm of DXVK
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <bit>
#include <cstdlib>
#include <limits>

#include <dxbc-spirv/util/float16.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

constexpr uint32t kF16Values = 0x10000U;

/// Odd step that visits widely spread 32-bit values
constexpr uint32t kStep      = 0x9E35U;
constexpr uint32t kSteps     = 0xFFFFFFFFU / kStep;

/// @brief The conversion as DXVK writes it
constexpr auto referenceF32ToF16(uint32t u32) -> uint16t {
  constexpr uint32t kLargest  = 142U;
  constexpr uint32t kSmallest = 113U;
  constexpr uint32t kDenorm   = 103U;
  constexpr uint32t kSpecial  = 0xFFU;
  constexpr uint32t kInfinity = 0x7C00U;
  constexpr uint32t kQuiet    = 0x200U;
  constexpr uint32t kMaximum  = 0x7BFFU;
  constexpr uint32t kImplied  = 0x400U;
  constexpr uint32t kBias     = 112U;
  constexpr uint32t kSignMask = 0x80000000U;
  constexpr uint32t kExpMask  = 0x7F800000U;
  constexpr uint32t kFracMask = 0x007FFFFFU;
  constexpr uint32t kExpShift = 23U;
  constexpr uint32t kHalf     = 16U;
  constexpr uint32t kDrop     = 13U;
  constexpr uint32t kHalfExp  = 10U;

  const uint32t     Exp       = (u32 & kExpMask) >> kExpShift;
  const uint32t     Frac      = u32 & kFracMask;
  uint32t           result    = 0U;

  if (Exp == kSpecial) {
    result = kInfinity | (Frac >> kDrop) | (Frac != 0U ? kQuiet : 0U);
  } else if (Exp > kLargest) {
    result = kMaximum;
  } else if (Exp >= kSmallest) {
    result = ((Exp - kBias) << kHalfExp) | (Frac >> kDrop);
  } else if (Exp >= kDenorm) {
    result = (kImplied | (Frac >> kDrop)) >> (kSmallest - Exp);
  }

  return static_cast<uint16t>(((u32 & kSignMask) >> kHalf) | result);
}

void checkToF16(test::Checker& checker) {
  uint32t bits = 0U;

  for (uint32t i = 0U; i < kSteps; i++) {
    bits += kStep;
    checker.check(util::f32ToF16(dakt::bit_cast<float>(bits)) == referenceF32ToF16(bits),
                  "32-bit to 16-bit");
  }
}

void checkRoundTrip(test::Checker& checker) {
  constexpr uint32t kExpMask  = 0x7C00U;
  constexpr uint32t kFracMask = 0x03FFU;
  constexpr uint32t kQuiet    = 0x0200U;

  for (uint32t i = 0U; i < kF16Values; i++) {
    // Conversion makes a NaN quiet and keeps the rest of its bits
    const bool    bNan     = (i & kExpMask) == kExpMask && (i & kFracMask) != 0U;
    const uint32t Expected = bNan ? i | kQuiet : i;

    const auto    Value    = util::Float16::fromRaw(static_cast<uint16t>(i));
    checker.check(util::Float16(static_cast<float>(Value)).data == Expected,
                  "every 16-bit float survives the round trip");
  }
}

void checkValues(test::Checker& checker) {
  constexpr float   kMaximum       = 65504.0F;
  constexpr float   kSmallestValue = 0x1p-24F;
  constexpr float   kThird         = 0x1.554p-2F;
  constexpr uint16t kOne           = 0x3C00U;
  constexpr uint16t kThirdBits     = 0x3555U;
  constexpr uint16t kInfinityBits  = 0x7C00U;

  checker.check(util::Float16(1.0F).data == kOne, "1.0");
  checker.check(static_cast<float>(util::Float16::fromRaw(1U)) == kSmallestValue,
                "smallest denormal");
  checker.check(util::f16ToF32(kThirdBits) == kThird, "0.333");
  checker.check(static_cast<float>(util::Float16::maxValue())
                  == kMaximum
                  && static_cast<double>(util::Float16::minValue())
                  == -double{kMaximum},
                "limits");
  checker.check(util::Float16(dakt::numeric_limits<float>::max()) == util::Float16::maxValue(),
                "out of range numbers are clamped");
  checker.check(util::Float16(dakt::numeric_limits<float>::infinity()).data == kInfinityBits,
                "infinity");
}

auto run() -> int {
  test::Checker checker;

  checkToF16(checker);
  checkRoundTrip(checker);
  checkValues(checker);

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
