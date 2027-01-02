/// @file dlaa_jitter_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the positions of the jitter for DLAA, and which frames get one
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <array>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <vector>

#include <d3d9/dlaa_jitter.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

constexpr uint32t kPhases = 16U;

void              checkPositions(test::Checker& checker) {
  constexpr double kCenter    = 0.5;
  constexpr double kTolerance = 1e-7;
  constexpr float  kLimit     = 0.5F;
  constexpr float  kSpread    = 0.05F;

  // The first positions of the sequence, as every textbook has them
  constexpr auto kExpected    = dakt::to_array<dakt::array<double, 2U>>({
   { 1.0 / 2.0,  1.0 / 3.0},
   { 1.0 / 4.0,  2.0 / 3.0},
   { 3.0 / 4.0,  1.0 / 9.0},
   { 1.0 / 8.0,  4.0 / 9.0},
   { 5.0 / 8.0,  7.0 / 9.0},
   { 3.0 / 8.0,  2.0 / 9.0},
   { 7.0 / 8.0,  5.0 / 9.0},
   {1.0 / 16.0,  8.0 / 9.0},
   {9.0 / 16.0, 1.0 / 27.0},
  });

  for (uint32t i = 0U; i < kExpected.size(); i++) {
    const DlaaOffset Offset = getHaltonOffset(i + 1U);
    checker.check(dakt::abs(Offset.x + kCenter - kExpected[i][0U])
                    < kTolerance
                    && dakt::abs(Offset.y + kCenter - kExpected[i][1U])
                    < kTolerance,
                  "a position of the sequence");
  }

  constexpr uint32t kMany = 1'024U;

  for (uint32t i = 0U; i <= kMany; i++) {
    const DlaaOffset Offset = getHaltonOffset(i);
    checker.check(
      Offset.x >= -kLimit && Offset.x < kLimit && Offset.y >= -kLimit && Offset.y < kLimit,
      "within the pixel");
  }

  // A period must not move the picture as a whole
  DlaaOffset sum;

  for (uint32t i = 1U; i <= kPhases; i++) {
    sum.x += getHaltonOffset(i).x;
    sum.y += getHaltonOffset(i).y;
  }

  checker.check(dakt::abs(sum.x) / kPhases < kSpread && dakt::abs(sum.y) / kPhases < kSpread,
                "the center of a period");
}

void checkSequence(test::Checker& checker) {
  DlaaJitter jitter;
  jitter.restart();
  jitter.advance();
  checker.check(jitter.offset() == DlaaOffset(), "off without a number of phases");

  jitter.setPhases(kPhases);
  checker.check(jitter.offset() == DlaaOffset(), "no offset before the first restart");

  jitter.restart();
  dakt::vector<DlaaOffset> offsets;

  for (uint32t i = 0U; i < kPhases; i++) {
    checker.check(jitter.offset() == getHaltonOffset(i + 1U), "one position after the other");

    for (const DlaaOffset& other : offsets) {
      checker.check(other != jitter.offset(), "all of them differ");
    }

    offsets.push_back(jitter.offset());
    jitter.advance();
  }

  checker.check(jitter.offset() == offsets.front(), "the period");

  jitter.advance();
  jitter.restart();
  checker.check(jitter.offset() == offsets.front(), "restart");

  jitter.stop();
  checker.check(jitter.offset() == DlaaOffset(), "stop");

  jitter.setPhases(1U);
  jitter.restart();
  jitter.advance();
  checker.check(jitter.offset() == offsets.front(), "a single phase");

  jitter.setPhases(0U);
  jitter.restart();
  checker.check(jitter.offset() == DlaaOffset(), "turned off");
}

auto run() -> int {
  test::Checker checker;

  checkPositions(checker);
  checkSequence(checker);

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
