/// @file pass_cse_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the elimination of common subexpressions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/cse.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

auto beginShader(Builder& builder) -> SsaDef {
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  return builder.add(Op::makeEntryPoint(Function, ShaderStage::kPixel));
}

void endShader(Builder& builder) {
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
}

void checkDuplicates(test::Checker& checker) {
  const Type   Uint(ScalarType::kU32);
  Builder      builder;

  const SsaDef Entry = beginShader(builder);
  const SsaDef Input = builder.add(Op::makeDclInput(Uint, Entry, 0U, 0U, InterpolationMode::kFlat));

  builder.add(Op::makeLabel());
  const SsaDef Load   = builder.add(Op::makeInputLoad(Uint, Input, SsaDef()));
  const SsaDef One    = builder.makeConstant(1U);
  const SsaDef First  = builder.add(Op::makeIAdd(Uint, Load, One));
  const SsaDef Second = builder.add(Op::makeIAdd(Uint, Load, One));
  const SsaDef Use    = builder.add(Op::makeDrain(Uint, Second));
  builder.add(Op::makeDrain(Uint, First));
  endShader(builder);

  checker.check(CsePass::runPass(builder, {}), "duplicate found");
  checker.check(test::operandOf(builder.getOp(Use), 0U) == First, "the first instruction is used");
  checker.check(!CsePass::runPass(builder, {}), "nothing is left to do");
}

void checkRelocation(test::Checker& checker) {
  const Type   Uint(ScalarType::kU32);
  const Type   Float(ScalarType::kF32);
  Builder      builder;

  const SsaDef Entry = beginShader(builder);
  const SsaDef Input = builder.add(Op::makeDclInput(Uint, Entry, 0U, 0U, InterpolationMode::kFlat));

  // Both branches cast the same value
  const SsaDef Header = builder.add(Op::makeLabel());
  const SsaDef Load   = builder.add(Op::makeInputLoad(Uint, Input, SsaDef()));
  const SsaDef Condition =
    builder.add(Op::makeIEq(Type(ScalarType::kBool), Load, builder.makeConstant(0U)));
  const SsaDef Then  = builder.add(Op::makeLabel());
  const SsaDef CastA = builder.add(Op::makeCast(Float, Load));
  builder.add(Op::makeDrain(Float, CastA));
  const SsaDef Else  = builder.add(Op::makeLabel());
  const SsaDef CastB = builder.add(Op::makeCast(Float, Load));
  const SsaDef Use   = builder.add(Op::makeDrain(Float, CastB));
  const SsaDef Merge = builder.add(Op::makeLabel());
  endShader(builder);

  const SsaDef Branch = builder.addBefore(Then, Op::makeBranchConditional(Condition, Then, Else));
  builder.addBefore(Else, Op::makeBranch(Merge));
  builder.addBefore(Merge, Op::makeBranch(Merge));
  builder.rewriteOp(Header, Op::makeLabelSelection(Merge));

  checker.check(CsePass::runPass(builder, {}), "duplicate in another branch found");
  checker.check(builder.getNext(CastA) == Branch, "moved to the block before the branch");
  checker.check(test::operandOf(builder.getOp(Use), 0U) == CastA, "both branches use it");
}

void checkOverlappingLoads(test::Checker& checker) {
  const Type   Uint(ScalarType::kU32);
  const Type   Vector(ScalarType::kU32, 2U);
  Builder      builder;

  const SsaDef Entry      = beginShader(builder);
  Type         bufferType = Uint;
  bufferType.addArrayDimension(0U);
  const SsaDef Srv =
    builder.add(Op::makeDclSrv(bufferType, Entry, 0U, 0U, 1U, ResourceKind::kBufferRaw));

  builder.add(Op::makeLabel());
  const SsaDef Descriptor =
    builder.add(Op::makeDescriptorLoad(Type(ScalarType::kSrv), Srv, builder.makeConstant(0U)));
  const SsaDef Address = builder.makeConstant(0U);
  const SsaDef Scalar = builder.add(Op::makeBufferLoad(Uint, Descriptor, Address, sizeof(uint32t)));
  const SsaDef Pair = builder.add(Op::makeBufferLoad(Vector, Descriptor, Address, sizeof(uint32t)));
  builder.add(Op::makeDrain(Uint, Scalar));
  builder.add(Op::makeDrain(Vector, Pair));
  endShader(builder);

  checker.check(!CsePass::runPass(builder, {}), "overlapping loads are ignored by default");
  checker.check(CsePass::runPass(builder, {.resolveOverlappingLoads = true}), "loads overlap");
  checker.check(builder.getOp(Pair).getOpCode() == OpCode::kCompositeConstruct,
                "the vector is loaded as scalars");
}

void run(test::Checker& checker) {
  checkDuplicates(checker);
  checkRelocation(checker);
  checkOverlappingLoads(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
