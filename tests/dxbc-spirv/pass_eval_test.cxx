/// @file pass_eval_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the evaluation of compile-time instructions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/eval.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

void checkEvalIsSame(test::Checker& checker) {
  const Type Bool(ScalarType::kBool);
  Builder    builder;

  builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeLabel());
  const SsaDef A    = builder.add(Op::makeDrain(Type(ScalarType::kU32), builder.makeConstant(1U)));
  const SsaDef B    = builder.add(Op::makeDrain(Type(ScalarType::kU32), builder.makeConstant(2U)));
  const SsaDef Same = builder.add(Op::makeEvalIsSame(Bool, A, A, A));
  const SsaDef NotSame = builder.add(Op::makeEvalIsSame(Bool, A, B, B, A));
  const SsaDef UseSame = builder.add(Op::makeDrain(Bool, Same));
  const SsaDef UseNot  = builder.add(Op::makeDrain(Bool, NotSame));

  // Only the condition that is known to be true is replaced at first
  checker.check(EvalCompileTimePass::runPass(builder, true), "true condition found");
  checker.check(builder.getOp(UseSame).getOperand(0U) == Operand(builder.makeConstant(true)),
                "equal operands give true");
  checker.check(builder.getOp(UseNot).getOperand(0U) == Operand(NotSame), "other condition stays");
  checker.check(builder.getOp(NotSame).isEquivalent(Op::makeEvalIsSame(Bool, A, B)),
                "duplicate operands are removed");
  checker.check(!EvalCompileTimePass::runPass(builder, true), "nothing else is true");

  checker.check(EvalCompileTimePass::runPass(builder, false), "false condition found");
  checker.check(builder.getOp(UseNot).getOperand(0U) == Operand(builder.makeConstant(false)),
                "different operands give false");
  checker.check(!EvalCompileTimePass::runPass(builder, false), "no condition is left");
}

auto run() -> int {
  test::Checker checker;
  checkEvalIsSame(checker);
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
