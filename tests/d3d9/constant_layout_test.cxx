/// @file constant_layout_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the limits and the layout of the shader constants
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <span>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/constant_layout.hxx>
#include <d3d9/constant_set.hxx>
#include <support/check.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Size of a float or integer constant in bytes
constexpr uint32t kConstantSize = 16U;

void              checkCaps(test::Checker& checker) {
  // The computed limits, against the numbers they stand for
  constexpr uint32t kSubresources  = 90U;
  constexpr uint32t kPrimitives    = 5'592'405U;
  constexpr uint32t kVertexIndex   = 16'777'215U;
  constexpr uint32t kTransforms    = 266U;
  constexpr uint32t kTextures      = 21U;
  constexpr uint32t kRenderTargets = 4U;

  checker.check(caps::kMaxSubresources == kSubresources, "subresources");
  checker.check(caps::kMaxPrimitiveCount == kPrimitives, "primitives");
  checker.check(caps::kMaxVertexIndex == kVertexIndex, "vertex index");
  checker.check(caps::kMaxTransforms == kTransforms, "transforms");
  checker.check(caps::kMaxTextures == kTextures, "textures");
  checker.check(caps::kMaxSimultaneousRenderTargets == kRenderTargets, "render targets");
}

void checkLayout(test::Checker& checker) {
  constexpr uint32t            kSoftwareDwords = 64U;

  constexpr D3D9ConstantLayout kHardware       = {
   .floatCount   = caps::kMaxFloatConstantsVs,
   .intCount     = caps::kMaxOtherConstants,
   .boolCount    = caps::kMaxOtherConstants,
   .bitmaskCount = 1U,
  };

  checker.check(D3D9ConstantLayout::intOffset()
                  == 0U
                  && kHardware.intSize()
                  == caps::kMaxOtherConstants
                  * kConstantSize,
                "integer constants come first");
  checker.check(kHardware.floatOffset()
                  == kHardware.intSize()
                  && kHardware.floatSize()
                  == caps::kMaxFloatConstantsVs
                  * kConstantSize,
                "then the float constants");
  checker.check(kHardware.bitmaskOffset()
                  == kHardware.floatOffset()
                  + kHardware.floatSize()
                  && kHardware.bitmaskSize()
                  == 0U
                  && kHardware.totalSize()
                  == kHardware.bitmaskOffset(),
                "a single dword of booleans takes no space");

  constexpr D3D9ConstantLayout kSoftware = {
   .floatCount   = caps::kMaxFloatConstantsSoftware,
   .intCount     = caps::kMaxOtherConstantsSoftware,
   .boolCount    = caps::kMaxOtherConstantsSoftware,
   .bitmaskCount = kSoftwareDwords,
  };

  checker.check(kSoftware.bitmaskSize()
                  == kSoftwareDwords
                  * sizeof(uint32t)
                  && kSoftware.totalSize()
                  == kSoftware.bitmaskOffset()
                  + kSoftware.bitmaskSize()
                  && kSoftware.totalSize()
                  == sizeof(D3D9ShaderConstantsVsSoftware),
                "more booleans are part of the buffer");
  checker.check(D3D9ConstantLayout{}.totalSize() == 0U, "empty layout");
}

void checkSets(test::Checker& checker) {
  checker.check(offsetof(D3D9ShaderConstantsPs, iConsts)
                  == 0U
                  && offsetof(D3D9ShaderConstantsPs, fConsts)
                  == caps::kMaxOtherConstants
                  * sizeof(Vector4i)
                  && offsetof(D3D9ShaderConstantsPs, bConsts)
                  == offsetof(D3D9ShaderConstantsPs, fConsts)
                  + (caps::kMaxSm3FloatConstantsPs * sizeof(Vector4)),
                "the pixel shader constants are packed in the order of the layout");

  const D3D9ShaderConstantsPs Constants;
  checker.check(Constants.bConsts[0]
                  == 0U
                  && Constants.fConsts.back()
                  == Vector4()
                  && Constants.iConsts.back()
                  == Vector4i(),
                "constants start as zero");
}

void checkUpdates(test::Checker& checker) {
  D3D9ShaderConstantsPs           constants;
  const dakt::span<Vector4>       Floats(constants.fConsts);

  const dakt::array               Values = {Vector4(1.0F), Vector4(2.0F)};
  const dakt::span<const Vector4> Source(Values);

  checker.check(updateConstants(Floats.subspan(1U, 2U), Source)
                  && constants.fConsts[0]
                  == Vector4()
                  && constants.fConsts[1]
                  == Values[0]
                  && constants.fConsts[2]
                  == Values[1]
                  && constants.fConsts[3]
                  == Vector4(),
                "new constants are stored");
  checker.check(!updateConstants(Floats.subspan(1U, 2U), Source), "the same constants again");

  const dakt::array Zero = {Vector4(-0.0F)};
  checker.check(updateConstants(Floats.first(1U), dakt::span<const Vector4>(Zero)),
                "constants are compared bit by bit");

  constexpr uint32t              kStart   = 30U;
  constexpr uint32t              kMask    = 0x4000'0000U;
  constexpr dakt::array<BOOL, 4> kBools   = {TRUE, FALSE, -1, FALSE};
  constexpr uint32t              kOldBits = 0x8000'0000U;
  dakt::array<uint32t, 2>        bits     = {kOldBits, 2U};

  updateBoolConstants(bits, kStart, kBools);
  checker.check(bits[0] == kMask && bits[1] == 1U, "booleans across two dwords");
}

auto run() -> int {
  test::Checker checker;

  checkCaps(checker);
  checkLayout(checker);
  checkSets(checker);
  checkUpdates(checker);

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
