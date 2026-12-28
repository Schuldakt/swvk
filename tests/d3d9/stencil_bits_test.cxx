/// @file stencil_bits_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the stencil bits that draws can set with what the stencil test does to every
///        value
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <array>
#include <cstdlib>
#include <string_view>

#include <d3d9/include.hxx>
#include <d3d9/stencil_bits.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

constexpr dakt::array kOps = {D3DSTENCILOP_KEEP,
                              D3DSTENCILOP_ZERO,
                              D3DSTENCILOP_REPLACE,
                              D3DSTENCILOP_INCRSAT,
                              D3DSTENCILOP_DECRSAT,
                              D3DSTENCILOP_INVERT,
                              D3DSTENCILOP_INCR,
                              D3DSTENCILOP_DECR};

/// @returns The result of an operation, as Direct3D 9 defines it
auto apply(D3DSTENCILOP op, uint32t value, uint32t reference) -> uint32t {
  switch (op) {
    case D3DSTENCILOP_ZERO   : return 0U;
    case D3DSTENCILOP_REPLACE: return reference;
    case D3DSTENCILOP_INCRSAT: return value == kAllStencilBits ? value : value + 1U;
    case D3DSTENCILOP_DECRSAT: return value == 0U ? value : value - 1U;
    case D3DSTENCILOP_INVERT : return ~value & kAllStencilBits;
    case D3DSTENCILOP_INCR   : return (value + 1U) & kAllStencilBits;
    case D3DSTENCILOP_DECR   : return (value - 1U) & kAllStencilBits;
    default                  : return value;
  }
}

/// @returns Whether the test passes. The comparison has the reference on the left.
auto passes(D3DCMPFUNC func, uint32t reference, uint32t value) -> bool {
  switch (func) {
    case D3DCMP_NEVER       : return false;
    case D3DCMP_LESS        : return reference < value;
    case D3DCMP_EQUAL       : return reference == value;
    case D3DCMP_LESSEQUAL   : return reference <= value;
    case D3DCMP_GREATER     : return reference > value;
    case D3DCMP_NOTEQUAL    : return reference != value;
    case D3DCMP_GREATEREQUAL: return reference >= value;
    default                 : return true;
  }
}

/// @brief Draws over every value with and without passing the depth test
/// @returns Whether no bit is set that was not expected
auto isCovered(const D3D9StencilFace& face, const D3D9StencilMasks& masks) -> bool {
  const uint32t Bits = getStencilBits(face, masks);

  for (uint32t value = 0U; value <= kAllStencilBits; value++) {
    const bool bPass = passes(face.func, masks.reference & masks.read, value & masks.read);

    for (const D3DSTENCILOP Op : {bPass ? face.pass : face.fail, bPass ? face.zFail : face.fail}) {
      const uint32t Result =
        (value & ~masks.write) | (apply(Op, value, masks.reference) & masks.write);

      if ((Result & ~(value | Bits)) != 0U) {
        return false;
      }
    }
  }

  return true;
}

void checkCoverage(test::Checker& checker) {
  constexpr dakt::array kReferences = {0x00U, 0x01U, 0x7FU, 0x80U, 0xFEU, 0xFFU};
  constexpr dakt::array kMasks      = {0xFFU, 0x0FU, 0x01U, 0x00U};
  bool                  isRight     = true;

  for (uint32t func = D3DCMP_NEVER; func <= D3DCMP_ALWAYS; func++) {
    for (const D3DSTENCILOP First : kOps) {
      for (const D3DSTENCILOP Second : kOps) {
        // Each operation in each place, along with every other one
        const D3D9StencilFace Face = {
         .fail = First, .zFail = Second, .pass = First, .func = static_cast<D3DCMPFUNC>(func)};

        for (const uint32t Reference : kReferences) {
          for (const uint32t Read : kMasks) {
            for (const uint32t Write : kMasks) {
              isRight =
                isRight && isCovered(Face, {.reference = Reference, .read = Read, .write = Write});
            }
          }
        }
      }
    }
  }

  checker.check(isRight, "no draw sets any other bit");
}

void checkGame(test::Checker& checker) {
  // The states that the game draws its world with. All of them only need the lowest bit.
  const D3D9StencilFace Mark  = {.fail  = D3DSTENCILOP_KEEP,
                                 .zFail = D3DSTENCILOP_REPLACE,
                                 .pass  = D3DSTENCILOP_REPLACE,
                                 .func  = D3DCMP_ALWAYS};
  const D3D9StencilFace Count = {.fail  = D3DSTENCILOP_KEEP,
                                 .zFail = D3DSTENCILOP_REPLACE,
                                 .pass  = D3DSTENCILOP_INCR,
                                 .func  = D3DCMP_EQUAL};
  const D3D9StencilFace Test  = {.fail  = D3DSTENCILOP_KEEP,
                                 .zFail = D3DSTENCILOP_REPLACE,
                                 .pass  = D3DSTENCILOP_KEEP,
                                 .func  = D3DCMP_LESSEQUAL};

  checker.check(getStencilBits(Mark, {.reference = 0U}) == 0U, "marks with 0");
  checker.check(getStencilBits(Mark, {.reference = 1U}) == 1U, "marks with 1");
  checker.check(getStencilBits(Count, {.reference = 0U}) == 1U, "counts from 0");
  checker.check(getStencilBits(Test, {.reference = 1U}) == 1U, "only tests");

  checker.check(getStencilBits(Count, {.reference = 0U, .read = 1U}) == kAllStencilBits,
                "a test of some bits does not tell the value");
}

auto run() -> int {
  test::Checker checker;

  checkCoverage(checker);
  checkGame(checker);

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
