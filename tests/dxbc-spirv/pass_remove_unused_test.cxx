/// @file pass_remove_unused_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the removal of unused instructions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

/// @brief Starts the function of a compute shader
/// @returns The entry point
auto beginShader(Builder& builder) -> SsaDef {
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry    = builder.add(Op::makeEntryPoint(Function, ShaderStage::kCompute));
  builder.add(Op::makeLabel());
  return Entry;
}

void endShader(Builder& builder) {
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
}

void checkInstructions(test::Checker& checker) {
  Builder      builder;
  const Type   Float(ScalarType::kF32);
  const SsaDef Entry  = beginShader(builder);
  const SsaDef Input  = builder.add(Op::makeDclInput(Float, Entry, 0U, 0U));
  const SsaDef Value  = builder.add(Op::makeInputLoad(Float, Input, SsaDef()));
  const SsaDef Used   = builder.add(Op::makeFNeg(Float, Value));
  const SsaDef First  = builder.add(Op::makeFAbs(Float, Value));
  const SsaDef Second = builder.add(Op::makeFAdd(Float, First, First));
  const SsaDef Name   = builder.add(Op::makeDebugName(Second, "unused"));
  const SsaDef Drain  = builder.add(Op::makeDrain(Type(), Used));
  endShader(builder);

  RemoveUnusedPass::runPass(builder);

  checker.check(!builder.getOp(Second) && !builder.getOp(First),
                "unused instructions and their operands are removed");
  checker.check(!builder.getOp(Name), "a name does not keep an instruction");
  checker.check(builder.getOp(Used) && builder.getOp(Value) && builder.getOp(Drain),
                "other instructions stay");
}

void checkVariables(test::Checker& checker) {
  Builder      builder;
  const Type   Float(ScalarType::kF32);
  const SsaDef Entry   = beginShader(builder);
  const SsaDef Written = builder.add(Op::makeDclScratch(Type(Float).addArrayDimension(4U), Entry));
  const SsaDef Read    = builder.add(Op::makeDclScratch(Type(Float).addArrayDimension(4U), Entry));
  const SsaDef One     = builder.makeConstant(1.0F);
  const SsaDef Zero    = builder.makeConstant(0U);
  const SsaDef StoreA  = builder.add(Op::makeScratchStore(Written, Zero, One));
  const SsaDef StoreB  = builder.add(Op::makeScratchStore(Read, Zero, One));
  builder.add(Op::makeDrain(Type(), builder.add(Op::makeScratchLoad(Float, Read, Zero))));
  endShader(builder);

  RemoveUnusedPass::runPass(builder);

  checker.check(!builder.getOp(Written) && !builder.getOp(StoreA),
                "an array that is only written is removed");
  checker.check(builder.getOp(Read) && builder.getOp(StoreB), "an array that is read stays");
}

void checkFunctionCalls(test::Checker& checker) {
  Builder    builder;
  const Type Float(ScalarType::kF32);

  const auto AddFunction = [&](bool sideEffects) -> SsaDef {
    const SsaDef Function = builder.add(Op::makeFunction(Float));
    builder.add(Op::makeLabel());

    if (sideEffects) {
      builder.add(Op::makeDemote());
    }

    builder.add(Op::makeReturn(Float, builder.makeConstant(1.0F)));
    builder.add(Op::makeFunctionEnd());
    return Function;
  };

  const SsaDef Pure   = AddFunction(false);
  const SsaDef Demote = AddFunction(true);

  beginShader(builder);
  const SsaDef CallPure   = builder.add(Op::makeFunctionCall(Float, Pure));
  const SsaDef CallDemote = builder.add(Op::makeFunctionCall(Float, Demote));
  endShader(builder);

  RemoveUnusedPass::runPass(builder);
  checker.check(!builder.getOp(CallPure), "a call without side effects is removed");
  checker.check(static_cast<bool>(builder.getOp(CallDemote)), "a call with side effects stays");
}

void checkFloatModes(test::Checker& checker) {
  Builder      builder;
  const SsaDef Entry   = beginShader(builder);
  const auto   AddMode = [&](ScalarType type) -> SsaDef {
    return builder.add(
      Op::makeSetFpMode(Entry, type, OpFlags(), RoundMode::kNearestEven, DenormMode::kPreserve));
  };

  const SsaDef Single = AddMode(ScalarType::kF32);
  const SsaDef Double = AddMode(ScalarType::kF64);
  const SsaDef Input  = builder.add(Op::makeDclInput(Type(ScalarType::kF32), Entry, 0U, 0U));
  builder.add(
    Op::makeDrain(Type(), builder.add(Op::makeInputLoad(Type(ScalarType::kF32), Input, SsaDef()))));
  endShader(builder);

  RemoveUnusedPass::runRemoveUnusedFloatModePass(builder);
  checker.check(builder.getOp(Single) && !builder.getOp(Double), "only modes of types in use stay");
}

void run(test::Checker& checker) {
  checkInstructions(checker);
  checkVariables(checker);
  checkFunctionCalls(checker);
  checkFloatModes(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
