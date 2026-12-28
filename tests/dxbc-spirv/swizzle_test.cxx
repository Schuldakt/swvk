/// @file swizzle_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks write masks, swizzles and flag iteration
/// @version 0.1
/// @date 2026-12-25

#include <core/config>
#include <core/flags>

#include <cstdlib>
#include <sstream>
#include <string>

#include <dxbc-spirv/util/flags.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using util::Component;
using util::ComponentBit;
using util::Swizzle;
using util::WriteMask;

constexpr uint32t          kSwizzles = 256U;
constexpr uint32t          kMasks    = 16U;

template <typename T> auto print(const T& value) -> dakt::string {
  dakt::ostringstream stream;
  stream << value;
  return stream.str();
}

/// @brief Compares a swizzle with its definition, one component at a time
void checkSwizzle(test::Checker& checker, Swizzle swizzle, WriteMask mask) {
  constexpr uint32t kBits    = 2U;
  uint32t           readMask = 0U;
  uint32t           compact  = 0U;
  uint32t           index    = 0U;

  for (uint32t i = 0U; i < util::kMaxComponents; i++) {
    if ((mask.raw() & (1U << i)) != 0U) {
      const uint32t Source  = (swizzle.raw() >> (kBits * i)) & 3U;
      readMask             |= 1U << Source;
      compact              |= Source << (kBits * index++);
    }
  }

  checker.check(swizzle.getReadMask(mask).raw() == readMask, "read mask");
  checker.check(swizzle.compact(mask).raw() == compact, "compact");
  checker.check(util::componentCount(mask) == index, "component count");
  checker.check(swizzle.contains(Component::kZ, mask) == ((readMask & 4U) != 0U), "contains");
}

void checkSwizzles(test::Checker& checker) {
  for (uint32t swizzle = 0U; swizzle < kSwizzles; swizzle++) {
    for (uint32t mask = 0U; mask < kMasks; mask++) {
      checkSwizzle(
        checker, Swizzle(static_cast<uint8t>(swizzle)), WriteMask(static_cast<uint8t>(mask)));
    }
  }

  constexpr uint8t kIdentity = 0xE4U;
  checker.check(Swizzle::identity().raw() == kIdentity, "identity");
  checker.check(Swizzle(Component::kY)
                  == Swizzle(Component::kY, Component::kY, Component::kY, Component::kY),
                "replicated component");

  constexpr Swizzle kReversed(Component::kW, Component::kZ, Component::kY, Component::kX);
  checker.check(kReversed.x()
                  == Component::kW
                  && kReversed.y()
                  == Component::kZ
                  && kReversed.z()
                  == Component::kY
                  && kReversed.w()
                  == Component::kX
                  && kReversed.map(ComponentBit::kY)
                  == Component::kZ,
                "named components");
  checker.check(util::makeWriteMaskForComponents(3U)
                  == WriteMask(ComponentBit::kX, ComponentBit::kY, ComponentBit::kZ)
                  && util::makeWriteMaskForComponents(0U).isClear()
                  && util::makeWriteMaskForComponents(4U)
                  == ComponentBit::kAll,
                "write mask for a component count");
}

void checkPrinting(test::Checker& checker) {
  constexpr uint8t kInvalid = 7U;
  const WriteMask  Mask(ComponentBit::kX, ComponentBit::kW);

  checker.check(print(Mask) == "xw" && print(WriteMask()).empty(), "write mask");
  checker.check(print(Swizzle::identity()) == "xyzw", "swizzle");
  checker.check(print(ComponentBit::kZ) == "z" && print(ComponentBit::kAll) == "ComponentBit(15)",
                "component bit");
  checker.check(
    print(Component::kY) == "y" && print(static_cast<Component>(kInvalid)) == "Component(7)",
    "component");

  dakt::ostringstream stream;
  util::printFlags(stream, Mask) << ' ';
  util::printFlags(stream, WriteMask());
  checker.check(stream.str() == "x|w None", "flags");
  checker.check(util::firstFlag(WriteMask(ComponentBit::kY, ComponentBit::kW)) == ComponentBit::kY,
                "first flag");
}

auto run() -> int {
  test::Checker checker;

  checkSwizzles(checker);
  checkPrinting(checker);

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
