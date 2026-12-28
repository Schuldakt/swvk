/// @file pass_derivative_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that derivatives are moved out of non-uniform control flow
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/derivative.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"
#include "test_shader.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;

/// @returns Block of an instruction
auto blockOf(const Builder& builder, SsaDef def) -> SsaDef {
  while (builder.getOp(def).getOpCode() != OpCode::kLabel) {
    def = builder.getPrev(def);
  }

  return def;
}

/// @brief Adds an instruction to the block that only some pixels execute
auto addToBranch(Builder& builder, const Shader& shader, const Op& op) -> SsaDef {
  SsaDef end = shader.thenBlock;

  while (builder.getOp(end).getOpCode() != OpCode::kBranch) {
    end = builder.getNext(end);
  }

  return builder.addBefore(end, op);
}

void checkExplicit(test::Checker& checker) {
  const Type   Float(ScalarType::kF32);
  Builder      builder;
  const Shader Shader = makeShader(builder);

  const SsaDef Product =
    addToBranch(builder, Shader, Op::makeFMul(Float, Shader.load, Shader.load));
  const SsaDef Derivative =
    addToBranch(builder, Shader, Op::makeDerivY(Float, Product, DerivativeMode::kFine));
  const SsaDef Use = addToBranch(builder, Shader, Op::makeDrain(Float, Derivative));

  checker.check(!DerivativePass::runPass(builder, {.hoistNontrivialDerivativeOps = false}),
                "the operand is not a shader input");
  checker.check(DerivativePass::runPass(builder, {}), "derivative moved");

  const Op& moved = builder.getOpForOperand(Use, 0U);
  checker.check(moved.getOpCode()
                  == OpCode::kDerivY
                  && blockOf(builder, moved.getDef())
                  == Shader.entry
                  && blockOf(builder, test::operandOf(moved, 0U))
                  == Shader.entry,
                "the derivative and its operand are in the first block");
  checker.check(blockOf(builder, Use) == Shader.thenBlock, "the user stays");
  checker.check(!DerivativePass::runPass(builder, {}), "nothing left to move");
}

/// @brief Adds a sample instruction with a bias and implicit derivatives to the branch
auto addSample(Builder& builder, const Shader& shader, SsaDef bias) -> SsaDef {
  const Type   Float(ScalarType::kF32);
  const SsaDef Entry = test::findFirst(builder, OpCode::kEntryPoint).getDef();
  const SsaDef Zero  = builder.makeConstant(0U);
  const SsaDef Srv = builder.add(Op::makeDclSrv(Float, Entry, 0U, 0U, 1U, ResourceKind::kImage1D));
  const SsaDef Sampler = builder.add(Op::makeDclSampler(Entry, 0U, 0U, 1U));
  const SsaDef Image =
    addToBranch(builder, shader, Op::makeDescriptorLoad(Type(ScalarType::kSrv), Srv, Zero));
  const SsaDef State =
    addToBranch(builder, shader, Op::makeDescriptorLoad(Type(ScalarType::kSampler), Sampler, Zero));
  const SsaDef None;

  return addToBranch(
    builder,
    shader,
    Op::makeImageSample(
      Float, Image, State, None, shader.load, None, None, bias, None, None, None, None));
}

void checkImplicitLod(test::Checker& checker) {
  Builder      builder;
  const Shader Shader = makeShader(builder);
  const SsaDef Bias   = builder.makeConstant(1.0F);
  const SsaDef Sample = addSample(builder, Shader, Bias);

  checker.check(DerivativePass::runPass(builder, {}), "coordinate that is a shader input");

  constexpr uint32t kBiasOperand   = 6U;
  constexpr uint32t kDerivXOperand = 8U;
  const Op&         sample         = builder.getOp(Sample);
  const Op&         scaled         = builder.getOpForOperand(sample, kDerivXOperand);
  checker.check(!test::operandOf(sample, kBiasOperand), "the bias is removed");
  checker.check(scaled.getOpCode()
                  == OpCode::kFMul
                  && builder.getOpForOperand(scaled, 1U)
                       .isEquivalent(Op::makeFExp2(Type(ScalarType::kF32), Bias)),
                "derivatives are scaled with the bias");
  checker.check(blockOf(builder, test::operandOf(scaled, 0U))
                  == Shader.entry
                  && blockOf(builder, Sample)
                  == Shader.thenBlock,
                "only the derivative is moved");
}

void checkDependentSample(test::Checker& checker) {
  // The bias is a phi, which cannot be moved. The derivative depends on it only through
  // instructions that the pass adds for the sample instruction.
  const Type   Float(ScalarType::kF32);
  Builder      builder;
  const Shader Shader = makeShader(builder);
  const SsaDef Bias =
    builder.addAfter(Shader.thenBlock, Op::makePhi(Float).addPhi(Shader.entry, Shader.load));
  const SsaDef Sample = addSample(builder, Shader, Bias);
  const SsaDef Derivative =
    addToBranch(builder, Shader, Op::makeDerivX(Float, Sample, DerivativeMode::kCoarse));
  addToBranch(builder, Shader, Op::makeDrain(Float, Derivative));

  checker.check(DerivativePass::runPass(builder, {}), "sample instruction changed");
  checker.check(blockOf(builder, Derivative) == Shader.thenBlock, "the derivative stays");
}

void checkConstants(test::Checker& checker) {
  const Type   Float(ScalarType::kF32);
  Builder      builder;
  const Shader Shader     = makeShader(builder);
  const SsaDef Derivative = addToBranch(
    builder, Shader, Op::makeDerivX(Float, builder.makeConstant(2.0F), DerivativeMode::kCoarse));
  const SsaDef Use   = addToBranch(builder, Shader, Op::makeDrain(Float, Derivative));

  const SsaDef Entry = test::findFirst(builder, OpCode::kEntryPoint).getDef();
  const SsaDef Spec  = builder.add(Op::makeDclSpecConstant(Float, Entry, 0U, 1.0F));
  const SsaDef Sum   = addToBranch(builder, Shader, Op::makeFAdd(Float, Shader.load, Spec));
  const SsaDef Other =
    addToBranch(builder, Shader, Op::makeDerivX(Float, Sum, DerivativeMode::kCoarse));

  checker.check(DerivativePass::runPass(builder, {}), "derivative of a constant replaced");
  checker.check(test::operandOf(builder.getOp(Use), 0U) == builder.makeConstant(0.0F), "by zero");
  checker.check(blockOf(builder, Other) == Shader.thenBlock,
                "derivatives that depend on a specialization constant stay");
}

void checkStage(test::Checker& checker) {
  const Type   Float(ScalarType::kF32);
  Builder      builder;
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeEntryPoint(Function, ShaderStage::kCompute));
  builder.add(Op::makeLabel());
  builder.add(Op::makeDerivX(Float, builder.makeConstant(1.0F), DerivativeMode::kCoarse));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
  checker.check(!DerivativePass::runPass(builder, {}), "only pixel shaders are changed");
}

void run(test::Checker& checker) {
  checkExplicit(checker);
  checkImplicitLod(checker);
  checkDependentSample(checker);
  checkConstants(checker);
  checkStage(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
