/// @file pass_cfg_cleanup_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the removal of unreachable code
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/cfg_cleanup.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

/// @brief Definitions of a selection with a block for each side
struct Selection {
    SsaDef trueBlock;
    SsaDef falseBlock;
    SsaDef mergeBlock;
};

/// @brief Adds an instruction with side effects
void addBarrier(Builder& builder) {
  builder.add(Op::makeBarrier(Scope::kThread, Scope::kThread, MemoryTypeFlags()));
}

/// @brief Ends the current block with a selection. The side blocks have to be filled in.
/// @param header The current block
auto addSelection(Builder& builder, SsaDef header, SsaDef condition) -> Selection {
  const Selection Result = {
   .trueBlock  = builder.add(Op::makeLabel()),
   .falseBlock = builder.add(Op::makeLabel()),
   .mergeBlock = builder.add(Op::makeLabel()),
  };

  builder.rewriteOp(header, Op::makeLabelSelection(Result.mergeBlock));
  builder.addBefore(Result.trueBlock,
                    Op::makeBranchConditional(condition, Result.trueBlock, Result.falseBlock));
  builder.addBefore(Result.falseBlock, Op::makeBranch(Result.mergeBlock));
  builder.addBefore(Result.mergeBlock, Op::makeBranch(Result.mergeBlock));
  return Result;
}

void checkConstantBranch(test::Checker& checker) {
  Builder      builder;
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeEntryPoint(Function, ShaderStage::kPixel));

  const SsaDef    Header = builder.add(Op::makeLabel());
  const Selection Blocks = addSelection(builder, Header, builder.makeConstant(true));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  builder.setCursor(Blocks.trueBlock);
  addBarrier(builder);
  builder.setCursor(Blocks.falseBlock);
  builder.add(Op::makeDemote());

  checker.check(CleanupControlFlowPass::runPass(builder), "a constant branch is resolved");

  const dakt::vector<OpCode> Expected = {
   OpCode::kFunction,
   OpCode::kLabel,
   OpCode::kBarrier,
   OpCode::kReturn,
   OpCode::kFunctionEnd,
  };
  checker.check(test::codeOf(builder) == Expected, "only the taken block remains");
  checker.check(!CleanupControlFlowPass::runPass(builder), "nothing left to do");
}

void checkUnusedFunction(test::Checker& checker) {
  Builder builder;

  // One unused function calls another one
  const SsaDef Inner = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeLabel());
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeLabel());
  builder.add(Op::makeFunctionCall(Type(), Inner));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  const SsaDef Main = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeEntryPoint(Main, ShaderStage::kCompute));
  builder.add(Op::makeLabel());
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  checker.check(CleanupControlFlowPass::runPass(builder), "unused functions are found");
  checker.check(test::findAll(builder, OpCode::kFunction) == dakt::vector<SsaDef>{Main},
                "only the entry point remains");
}

void checkEmptySelection(test::Checker& checker) {
  Builder      builder;
  const Type   Float(ScalarType::kF32);
  const SsaDef Function  = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry     = builder.add(Op::makeEntryPoint(Function, ShaderStage::kPixel));
  const SsaDef Input     = builder.add(Op::makeDclInputBuiltIn(
    Type(ScalarType::kBool), Entry, BuiltIn::kIsFrontFace, InterpolationMode::kFlat));

  const SsaDef Header    = builder.add(Op::makeLabel());
  const SsaDef Condition = builder.add(Op::makeInputLoad(Type(ScalarType::kBool), Input, SsaDef()));
  const Selection Blocks = addSelection(builder, Header, Condition);

  const SsaDef    One    = builder.makeConstant(1.0F);
  const SsaDef    Two    = builder.makeConstant(2.0F);
  Op              phi    = Op::makePhi(Float);
  phi.addPhi(Blocks.trueBlock, One).addPhi(Blocks.falseBlock, Two);

  builder.add(Op::makeDrain(Type(), builder.add(phi)));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  checker.check(CleanupControlFlowPass::runPass(builder), "a selection without code is removed");
  checker.check(test::findAll(builder, OpCode::kLabel).size() == 1U, "one block remains");
  checker.check(test::findFirst(builder, OpCode::kSelect)
                  .isEquivalent(Op::makeSelect(Float, Condition, One, Two)),
                "the phi becomes a select");
}

void run(test::Checker& checker) {
  checkConstantBranch(checker);
  checkUnusedFunction(checker);
  checkEmptySelection(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
