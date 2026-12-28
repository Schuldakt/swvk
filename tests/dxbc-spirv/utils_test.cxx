/// @file utils_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks constant conversion, vector and phi helpers
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <limits>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;
using util::Component;
using util::ComponentBit;
using util::Swizzle;
using util::WriteMask;

void checkConstants(test::Checker& checker) {
  constexpr float   kNumber     = -2.75F;
  constexpr uint32t kOneBits    = 0x3F800000U;
  constexpr uint32t kHighHalf   = 0x3F80U;
  constexpr double  kOutOfRange = 1e30;

  const Op Converted = convertConstant(Op::makeConstant(kNumber), BasicType(ScalarType::kI32));
  checker.check(
    Converted.getType() == ScalarType::kI32 && Converted.getOperand(0U).as<int64t>() == -2,
    "float to integer rounds towards zero");
  checker.check(convertConstant(Op::makeConstant(-1, 0), BasicType(ScalarType::kBool, 2U))
                    .getOperand(0U)
                    .as<uint32t>()
                  == 1U,
                "integer to boolean");
  checker.check(convertConstant(Op::makeConstant(kOutOfRange), BasicType(ScalarType::kI64))
                    .getOperand(0U)
                    .as<int64t>()
                  == dakt::numeric_limits<int64t>::min(),
                "out of range numbers");

  const BasicType Words(ScalarType::kU16, 2U);
  const Op        Split = castConstant(Op::makeConstant(1.0F), Words);
  checker.check(
    Split.getOperand(0U).as<uint32t>() == 0U && Split.getOperand(1U).as<uint32t>() == kHighHalf,
    "cast to a longer vector");
  checker.check(
    castConstant(Split, BasicType(ScalarType::kU32)).isEquivalent(Op::makeConstant(kOneBits)),
    "cast to a shorter vector");
  checker.check(castConstant(Op::makeConstant(~0U, 1U), BasicType(ScalarType::kI32, 2U))
                  .isEquivalent(Op::makeConstant(-1, 1)),
                "signed vectors are sign-extended");
  checker.check(consumeConstant(Op::makeConstant(Float16(1.0F)), BasicType(ScalarType::kU32))
                  .isEquivalent(Op::makeConstant(kOneBits)),
                "consume extends to 32 bits first");
}

void checkVectors(test::Checker& checker) {
  constexpr uint32t             kSeven = 7U;
  constexpr auto                kMask  = WriteMask(ComponentBit::kX, ComponentBit::kZ);

  Builder                       builder;
  const dakt::array<SsaDef, 3U> Scalars = {
   builder.makeConstant(1.0F), builder.makeConstant(2.0F), builder.makeConstant(3.0F)};
  const auto [One, Two, Three] = Scalars;
  const SsaDef Vector          = buildVector(builder, ScalarType::kF32, Scalars);

  checker.check(builder.getOp(Vector).getType()
                  == Type(ScalarType::kF32, 3U)
                  && buildVector(builder, ScalarType::kF32, dakt::span(Scalars).first(1U))
                  == One
                  && !buildVector(builder, ScalarType::kF32, {}),
                "buildVector");
  checker.check(
    extractFromVector(builder, Vector, 1U) == Two && extractFromVector(builder, One, 0U) == One,
    "extractFromVector");

  const Op& inserted = builder.getOp(insertIntoVector(builder, Vector, 1U, Three));
  checker.check(
    inserted.isEquivalent(Op::makeCompositeConstruct(Type(ScalarType::kF32, 3U), One, Three, Three))
      && insertIntoVector(builder, One, 0U, Two)
      == Two,
    "insertIntoVector");

  constexpr Swizzle kReversed(Component::kZ, Component::kY, Component::kX, Component::kX);
  const Op&         swizzled = builder.getOp(swizzleVector(builder, Vector, kReversed, kMask));
  checker.check(swizzled.getOperandCount()
                  == 2U
                  && builder.getOpForOperand(builder.getOpForOperand(swizzled, 0U), 1U)
                       .isEquivalent(Op::makeConstant(2U)),
                "swizzleVector");
  checker.check(builder.getOp(swizzleVector(builder, One, kReversed, kMask))
                    .isEquivalent(Op::makeCompositeConstruct(Type(ScalarType::kF32, 2U), One, One))
                  && broadcastScalar(builder, One, ComponentBit::kY)
                  == One,
                "broadcast");
  checker.check(
    builder.getOp(composite(builder, BasicType(ScalarType::kF32, 2U), Scalars, kReversed, kMask))
      .isEquivalent(Op::makeCompositeConstruct(Type(ScalarType::kF32, 2U), Three, One)),
    "composite");
  checker.check(makeVectorType(ScalarType::kF64, ComponentBit::kAll)
                  == BasicType(ScalarType::kF64, 2U),
                "64-bit components take two bits of the mask");
  checker.check(makeTypedConstant(builder, BasicType(ScalarType::kF16, 2U), kSeven)
                  == builder.makeConstant(Float16(kSeven), Float16(kSeven)),
                "makeTypedConstant");
}

void checkPhis(test::Checker& checker) {
  const Type   Integer(ScalarType::kI32);
  Builder      builder;

  const SsaDef One    = builder.makeConstant(1);
  const SsaDef Two    = builder.makeConstant(2);
  const SsaDef BlockA = builder.add(Op::makeLabel());
  const SsaDef Start  = builder.add(Op::makeBranchConditional(One, BlockA, BlockA));
  const SsaDef BlockB = builder.add(Op::makeLabel());
  const SsaDef Phi    = builder.add(Op::makePhi(Integer).addPhi(BlockA, One).addPhi(BlockB, Two));
  const SsaDef User   = builder.add(Op::makeINeg(Integer, Phi));
  builder.add(Op::makeSwitch(User, BlockA).addCase(One, BlockB));

  dakt::vector<SsaDef> targets;
  for (const Op& op : builder.getCode()) {
    forEachBranchTarget(op, [&targets](SsaDef block) -> void { targets.push_back(block); });
  }
  checker.check(targets == dakt::vector<SsaDef>{BlockA, BlockA, BlockA, BlockB}, "branch targets");

  checker.check(findContainingBlock(builder, User)
                  == BlockB
                  && findContainingBlock(builder, Start)
                  == BlockA
                  && !findContainingBlock(builder, BlockB),
                "containing block");

  rewriteBlockInPhiUsesInBlock(builder, BlockA, BlockA, BlockB);
  checker.check(builder.getOp(Phi).getOperand(0U).as<SsaDef>() == BlockA, "phi in another block");

  builder.add(Op::makeDebugName(Phi, "phi"));
  checker.check(isOnlyUse(builder, Phi, User) && !isOnlyUse(builder, Phi, One),
                "debug names do not count");

  rewriteBlockInPhiUses(builder, BlockA, SsaDef());
  checker.check(!builder.getOp(Phi) && builder.getOp(User).getOperand(0U).as<SsaDef>() == Two,
                "a phi with one value is replaced by it");
  checker.check(removeIfUnused(builder, User) == dakt::pair(false, User), "used instructions stay");
  checker.check(removeIfUnused(builder, Start).first && !builder.getOp(Start), "removeIfUnused");
}

auto run() -> int {
  test::Checker checker;

  checkConstants(checker);
  checkVectors(checker);
  checkPhis(checker);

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
