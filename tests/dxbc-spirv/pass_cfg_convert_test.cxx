/// @file pass_cfg_convert_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the conversion of scoped control flow to structured blocks
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/cfg_convert.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

/// @brief Starts a function that returns nothing
void beginFunction(Builder& builder) {
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeEntryPoint(Function, ShaderStage::kCompute));
}

/// @brief Sets the reference of a scoped construct to its end, which is added after it
void linkEnd(Builder& builder, SsaDef begin, SsaDef end) {
  Op op = builder.getOp(begin);
  op.setOperand(0U, end);
  builder.rewriteOp(begin, op);
}

void checkIf(test::Checker& checker) {
  Builder builder;
  beginFunction(builder);

  const SsaDef Condition = builder.makeConstant(true);
  const SsaDef If        = builder.add(Op::makeScopedIf(SsaDef(), Condition));
  builder.add(Op::makeDemote());
  builder.add(Op::makeScopedElse(If));
  builder.add(Op::makeBarrier(Scope::kThread, Scope::kThread, MemoryTypeFlags()));
  linkEnd(builder, If, builder.add(Op::makeScopedEndIf(If)));
  builder.add(Op::makeFunctionEnd());

  ConvertControlFlowPass::runPass(builder);

  const dakt::vector<OpCode> Expected = {
   OpCode::kFunction,
   OpCode::kLabel,
   OpCode::kBranchConditional,
   OpCode::kLabel,
   OpCode::kDemote,
   OpCode::kBranch,
   OpCode::kLabel,
   OpCode::kBarrier,
   OpCode::kBranch,
   OpCode::kLabel,
   OpCode::kReturn,
   OpCode::kFunctionEnd,
  };
  checker.check(test::codeOf(builder) == Expected, "blocks of an if construct");

  const auto Labels = test::findAll(builder, OpCode::kLabel);
  checker.check(builder.getOp(Labels.front()).isEquivalent(Op::makeLabelSelection(Labels.back())),
                "the block before the branch declares the construct");
  checker.check(test::findFirst(builder, OpCode::kBranchConditional)
                  .isEquivalent(Op::makeBranchConditional(Condition, Labels[1U], Labels[2U])),
                "branch to both blocks");
}

void checkLoop(test::Checker& checker) {
  Builder builder;
  beginFunction(builder);

  const SsaDef Loop = builder.add(Op::makeScopedLoop(SsaDef()));
  builder.add(Op::makeScopedLoopContinue(Loop));
  builder.add(Op::makeScopedLoopBreak(Loop));
  linkEnd(builder, Loop, builder.add(Op::makeScopedEndLoop(Loop)));
  builder.add(Op::makeFunctionEnd());

  ConvertControlFlowPass::runPass(builder);

  const auto Labels              = test::findAll(builder, OpCode::kLabel);
  const auto Branches            = test::findAll(builder, OpCode::kBranch);

  // Entry, header, body, after continue, after break, continue block, merge block
  constexpr usize kContinueBlock = 5U;
  constexpr usize kMergeBlock    = 6U;
  checker.check(Labels.size() == kMergeBlock + 1U && Branches.size() == kMergeBlock,
                "blocks of a loop");
  checker.check(builder.getOp(Labels[1U])
                  .isEquivalent(Op::makeLabelLoop(Labels[kMergeBlock], Labels[kContinueBlock])),
                "loop header");

  const auto Target = [&builder, &Branches](usize index) -> SsaDef {
    return test::operandOf(builder.getOp(Branches[index]), 0U);
  };
  checker.check(Target(0U) == Labels[1U] && Target(1U) == Labels[2U], "branches into the loop");
  checker.check(Target(2U) == Labels[kContinueBlock] && Target(3U) == Labels[kMergeBlock],
                "continue and break");
  checker.check(Target(4U) == Labels[kContinueBlock] && Target(kMergeBlock - 1U) == Labels[1U],
                "the continue block branches back");
}

void checkSwitch(test::Checker& checker) {
  constexpr uint32t kCaseValue = 7U;

  Builder           builder;
  beginFunction(builder);

  const SsaDef Value  = builder.makeConstant(1U);
  const SsaDef Switch = builder.add(Op::makeScopedSwitch(SsaDef(), Value));
  builder.add(Op::makeScopedSwitchCase(Switch, kCaseValue));
  builder.add(Op::makeScopedSwitchBreak(Switch));
  builder.add(Op::makeScopedSwitchDefault(Switch));
  builder.add(Op::makeScopedSwitchBreak(Switch));
  linkEnd(builder, Switch, builder.add(Op::makeScopedEndSwitch(Switch)));
  builder.add(Op::makeFunctionEnd());

  ConvertControlFlowPass::runPass(builder);

  const Op& branch = test::findFirst(builder, OpCode::kSwitch);
  checker.check(branch.getOperandCount() == 4U && test::operandOf(branch, 0U) == Value,
                "one case and a default block");
  checker.check(
    builder.getOp(test::operandOf(branch, 2U)).isEquivalent(Op::makeConstant(kCaseValue)),
    "case value");

  const Op& header = builder.getOp(test::findAll(builder, OpCode::kLabel).front());
  const Op& leave  = builder.getOp(builder.getNext(test::operandOf(branch, 1U)));
  checker.check(leave.isEquivalent(Op::makeBranch(test::operandOf(header, 0U))),
                "the default block branches to the merge block");
}

void checkReturnValue(test::Checker& checker) {
  Builder      builder;
  const SsaDef Function = builder.add(Op::makeFunction(Type(ScalarType::kF32)));
  const SsaDef One      = builder.makeConstant(1.0F);
  builder.add(Op::makeEntryPoint(Function, ShaderStage::kCompute));
  builder.add(Op::makeReturn(Type(ScalarType::kF32), One));
  builder.add(Op::makeFunctionEnd());

  ConvertControlFlowPass::runPass(builder);

  const auto Returns = test::findAll(builder, OpCode::kReturn);
  checker.check(Returns.size()
                  == 2U
                  && builder.getOpForOperand(Returns.front(), 0U).getDef()
                  == One
                  && builder.getOpForOperand(Returns.back(), 0U).isUndef(),
                "the block after a return returns an undefined value");
}

void run(test::Checker& checker) {
  checkIf(checker);
  checkLoop(checker);
  checkSwitch(checker);
  checkReturnValue(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
