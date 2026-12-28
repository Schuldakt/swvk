/// @file pass_ssa_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the conversion of variables to SSA form
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/ssa.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"
#include "test_shader.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

void checkVariable(test::Checker& checker) {
  Builder      builder;
  const Shader Blocks = makeShader(builder);
  const Type   Float(ScalarType::kF32);
  const SsaDef Entry = test::findFirst(builder, OpCode::kEntryPoint).getDef();
  const SsaDef Temp  = builder.add(Op::makeDclTmp(Float, Entry));
  const SsaDef One   = builder.makeConstant(1.0F);
  const SsaDef Two   = builder.makeConstant(2.0F);
  builder.add(Op::makeDebugName(Temp, "variable"));

  // The value depends on whether the first branch is taken
  builder.addAfter(Blocks.entry, Op::makeTmpStore(Temp, One));
  builder.addAfter(Blocks.thenBlock, Op::makeTmpStore(Temp, Two));
  const SsaDef Load  = builder.addAfter(Blocks.exit, Op::makeTmpLoad(Float, Temp));
  const SsaDef Drain = builder.addAfter(Load, Op::makeDrain(Type(), Load));

  SsaConstructionPass::runPass(builder);

  checker.check(test::findAll(builder, OpCode::kTmpLoad).empty()
                  && test::findAll(builder, OpCode::kTmpStore).empty()
                  && !builder.getOp(Temp),
                "the variable is gone");

  // The loop does not change the value
  const auto Phis = test::findAll(builder, OpCode::kPhi);
  checker.check(Phis.size() == 1U && builder.getNext(Blocks.merge) == Phis.front(),
                "one phi in the merge block");
  checker.check(test::operandOf(builder.getOp(Drain), 0U) == Phis.front(), "the phi is used");

  Op expected = Op::makePhi(Float);
  expected.addPhi(Blocks.entry, One).addPhi(Blocks.thenBlock, Two);
  checker.check(builder.getOp(Phis.front()).isEquivalent(expected), "value for each predecessor");
}

void checkUninitializedVariable(test::Checker& checker) {
  Builder      builder;
  const Shader Blocks = makeShader(builder);
  const Type   Float(ScalarType::kF32);
  const SsaDef Entry = test::findFirst(builder, OpCode::kEntryPoint).getDef();
  const SsaDef Temp  = builder.add(Op::makeDclTmp(Float, Entry));
  const SsaDef Load  = builder.addAfter(Blocks.exit, Op::makeTmpLoad(Float, Temp));
  const SsaDef Drain = builder.addAfter(Load, Op::makeDrain(Type(), Load));

  SsaConstructionPass::runPass(builder);
  checker.check(builder.getOpForOperand(Drain, 0U).isUndef()
                  && test::findAll(builder, OpCode::kPhi).empty(),
                "a variable that is never written is undefined");
}

void checkTrivialPhi(test::Checker& checker) {
  Builder      builder;
  const Shader Blocks = makeShader(builder);
  const SsaDef One    = builder.makeConstant(1.0F);

  // The second phi only becomes trivial without the first one
  Op first            = Op::makePhi(Type(ScalarType::kF32));
  first.addPhi(Blocks.entry, One).addPhi(Blocks.thenBlock, One);
  const SsaDef First  = builder.addAfter(Blocks.merge, first);

  Op           second = Op::makePhi(Type(ScalarType::kF32));
  second.addPhi(Blocks.merge, First).addPhi(Blocks.body, One);
  const SsaDef Second = builder.addAfter(Blocks.header, second);
  const SsaDef Drain  = builder.addAfter(Second, Op::makeDrain(Type(), Second));

  checker.check(SsaConstructionPass::runResolveTrivialPhiPass(builder), "trivial phis are found");
  checker.check(test::findAll(builder, OpCode::kPhi).empty()
                  && test::operandOf(builder.getOp(Drain), 0U)
                  == One,
                "the value is used directly");
  checker.check(!SsaConstructionPass::runResolveTrivialPhiPass(builder), "none are left");
}

void checkExitPhi(test::Checker& checker) {
  Builder      builder;
  const Shader Blocks = makeShader(builder);
  const Type   Float(ScalarType::kF32);

  const SsaDef Value  = builder.addAfter(Blocks.body, Op::makeFNeg(Float, Blocks.load));
  const SsaDef Inside = builder.addAfter(Value, Op::makeDrain(Type(), Value));
  const SsaDef After  = builder.addAfter(Blocks.exit, Op::makeDrain(Type(), Value));

  SsaConstructionPass::runInsertExitPhiPass(builder);

  const SsaDef Phi = test::operandOf(builder.getOp(After), 0U);
  checker.check(builder.getOp(Phi).isEquivalent(Op::makePhi(Float).addPhi(Blocks.body, Value))
                  && builder.getNext(Blocks.exit)
                  == Phi,
                "a use after the loop goes through a phi");
  checker.check(test::operandOf(builder.getOp(Inside), 0U) == Value,
                "a use inside the loop does not change");
}

void run(test::Checker& checker) {
  checkVariable(checker);
  checkUninitializedVariable(checker);
  checkTrivialPhi(checker);
  checkExitPhi(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
