/// @file pass_function_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the removal of shared variables and unused parameters
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/function.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

void checkSharedTemps(test::Checker& checker) {
  Builder    builder;
  const Type Float(ScalarType::kF32);

  // The variable is written by a function and read by its caller
  const SsaDef Main   = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry  = builder.add(Op::makeEntryPoint(Main, ShaderStage::kCompute));
  const SsaDef Shared = builder.add(Op::makeDclTmp(Float, Entry));
  const SsaDef One    = builder.makeConstant(1.0F);
  const SsaDef Start  = builder.add(Op::makeLabel());
  const SsaDef Load   = builder.add(Op::makeTmpLoad(Float, Shared));
  builder.add(Op::makeDrain(Type(), Load));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  const SsaDef Helper = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeLabel());
  builder.add(Op::makeTmpStore(Shared, One));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  builder.addAfter(Start, Op::makeFunctionCall(Type(), Helper));

  FunctionCleanupPass::runResolveSharedTempPass(builder);

  const Op& function = builder.getOp(Helper);
  checker.check(function.getType() == ScalarType::kF32 && function.getOperandCount() == 1U,
                "the function has a parameter and returns the variable");
  checker.check(builder.getCode().first->getDef() == Helper, "the callee comes first");

  const Op& call = test::findFirst(builder, OpCode::kFunctionCall);
  checker.check(call.getType() == ScalarType::kF32 && call.getOperandCount() == 2U,
                "the call passes the variable and gets it back");
  checker.check(test::findAll(builder, OpCode::kDclTmp).size() == 2U,
                "the function has its own variable");

  // Value, conversion and store after the call
  const SsaDef Store = builder.getNext(builder.getNext(call.getDef()));
  checker.check(test::operandOf(builder.getOp(Store), 0U) == Shared,
                "the caller stores the result in the variable");
}

void checkUnusedParameters(test::Checker& checker) {
  Builder      builder;
  const Type   Float(ScalarType::kF32);

  const SsaDef Unused   = builder.add(Op::makeDclParam(Float));
  const SsaDef Used     = builder.add(Op::makeDclParam(Float));
  const SsaDef One      = builder.makeConstant(1.0F);
  const SsaDef Two      = builder.makeConstant(2.0F);

  Op           function = Op::makeFunction(Float);
  function.addParam(Unused).addParam(Used);

  const SsaDef Helper = builder.add(function);
  builder.add(Op::makeLabel());
  const SsaDef Value = builder.add(Op::makeParamLoad(Float, Helper, Used));
  builder.add(Op::makeDrain(Type(), Value));
  builder.add(Op::makeReturn(Float, Value));
  builder.add(Op::makeFunctionEnd());

  const SsaDef Main = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeEntryPoint(Main, ShaderStage::kCompute));
  builder.add(Op::makeLabel());

  Op call = Op::makeFunctionCall(Float, Helper);
  call.addParam(One).addParam(Two);
  const SsaDef Call = builder.add(call);

  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());

  checker.check(FunctionCleanupPass::runRemoveParameterPass(builder), "something is unused");
  checker.check(builder.getOp(Helper).isEquivalent(Op::makeFunction(Type()).addParam(Used)),
                "the parameter and the return value are gone");
  checker.check(
    builder.getOp(Call).isEquivalent(Op::makeFunctionCall(Type(), Helper).addParam(Two)),
    "the call only passes the used parameter");
  checker.check(!builder.getOp(Unused), "the declaration is gone");
  checker.check(!FunctionCleanupPass::runRemoveParameterPass(builder), "nothing left to remove");
}

void run(test::Checker& checker) {
  checkSharedTemps(checker);
  checkUnusedParameters(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
