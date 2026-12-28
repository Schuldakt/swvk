/// @file math_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the math helpers with the DXVK originals
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>

#include <support/check.hxx>
#include <util/math.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

// The upstream functions, as the reference.
template <typename T, typename U = T> constexpr auto upstreamAlign(T what, U to) -> T {
  return (what + to - 1) & ~static_cast<T>(to - 1);
}

template <typename T, typename U = T> constexpr auto upstreamAlignDown(T what, U to) -> T {
  return (what / to) * static_cast<T>(to);
}

auto upstreamFClamp(float value, float min, float max) -> float {
  return dakt::fmin(dakt::fmax(value, min), max);
}

auto sameFloat(float a, float b) -> bool {
  return (dakt::isnan(a) && dakt::isnan(b)) || a == b;
}

constexpr uint32t kMaxValue     = 300U;
constexpr uint32t kMaxAlignment = 67U;
constexpr uint32t kMaxShift     = 12U;

auto              run() -> int {
  test::Checker checker;

  for (uint32t value = 0U; value < kMaxValue; value++) {
    for (uint32t shift = 0U; shift < kMaxShift; shift++) {
      const uint32t To = 1U << shift;
      checker.check(align(value, To) == upstreamAlign(value, To), "align uint32");
      checker.check(align(uint64t{value}, To) == upstreamAlign(uint64t{value}, To), "align mixed");
    }

    for (uint32t to = 1U; to < kMaxAlignment; to++) {
      checker.check(alignDown(value, to) == upstreamAlignDown(value, to), "alignDown uint32");
      checker.check(alignDown(uint64t{value}, to) == upstreamAlignDown(uint64t{value}, to),
                    "alignDown mixed");
    }
  }

  constexpr float kMin      = -2.0F;
  constexpr float kMax      = 1.0F;
  constexpr float kNan      = dakt::numeric_limits<float>::quiet_NaN();
  constexpr float kInfinity = dakt::numeric_limits<float>::infinity();
  constexpr auto  kValues   = dakt::to_array<float>({
   -kInfinity,
   -3.0F,
   -2.0F,
   -0.5F,
   0.0F,
   0.25F,
   1.0F,
   2.5F,
   kInfinity,
   kNan,
  });

  for (const float fValue : kValues) {
    checker.check(sameFloat(fClamp(fValue, kMin, kMax), upstreamFClamp(fValue, kMin, kMax)),
                  "fClamp");
  }

  checker.check(fClamp(kNan, kMin, kMax) == kMin, "fClamp of NaN gives min");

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
