/// @file pass_propagate_types_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the type inference for phis and selects
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/propagate_types.hxx>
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

/// @brief A select with an unknown type whose result is consumed
struct Select {
    SsaDef a;
    SsaDef b;
    SsaDef drain;
};

/// @param inputType Type of the values that the select picks from
/// @param useType Type that the result is consumed as, or unknown if it is used directly
auto makeSelectShader(Builder& builder, ScalarType inputType, ScalarType useType) -> Select {
  const Type   Unknown(ScalarType::kUnknown);
  const Type   Bool(ScalarType::kBool);
  const SsaDef Entry = beginShader(builder);
  const SsaDef Face  = builder.add(Op::makeDclInputBuiltIn(Bool, Entry, BuiltIn::kIsFrontFace));

  const auto   Load  = [&](uint32t location) -> SsaDef {
    const SsaDef Input = builder.add(Op::makeDclInput(Type(inputType), Entry, location, 0U));
    return builder.add(Op::makeInputLoad(Type(inputType), Input, SsaDef()));
  };

  const auto Consume = [&](SsaDef value, ScalarType from, ScalarType type) -> SsaDef {
    return from == type ? value : builder.add(Op::makeConsumeAs(Type(type), value));
  };

  Select       result;
  const SsaDef Condition = builder.add(Op::makeInputLoad(Bool, Face, SsaDef()));
  result.a               = Load(0U);
  result.b               = Load(1U);

  const SsaDef A         = Consume(result.a, inputType, ScalarType::kUnknown);
  const SsaDef B         = Consume(result.b, inputType, ScalarType::kUnknown);
  const SsaDef Value     = builder.add(Op::makeSelect(Unknown, Condition, A, B));

  result.drain = builder.add(Op::makeDrain(Type(), Consume(Value, ScalarType::kUnknown, useType)));
  endShader(builder);
  return result;
}

void checkOperandType(test::Checker& checker) {
  Builder      builder;
  const Select Shader = makeSelectShader(builder, ScalarType::kF32, ScalarType::kF32);
  PropagateTypesPass::runPass(builder);

  const Op& select = builder.getOpForOperand(Shader.drain, 0U);
  checker.check(select.getOpCode()
                  == OpCode::kSelect
                  && select.getType()
                  == ScalarType::kF32
                  && test::operandOf(select, 1U)
                  == Shader.a
                  && test::operandOf(select, 2U)
                  == Shader.b,
                "the select gets the type of its operands");
  checker.check(test::findAll(builder, OpCode::kConsumeAs).empty(), "nothing is converted");
}

void checkUseType(test::Checker& checker) {
  Builder      builder;
  const Select Shader = makeSelectShader(builder, ScalarType::kUnknown, ScalarType::kI32);
  PropagateTypesPass::runPass(builder);

  const Op& select = builder.getOpForOperand(Shader.drain, 0U);
  checker.check(select.getOpCode() == OpCode::kSelect && select.getType() == ScalarType::kI32,
                "the select gets the type of its uses");
  checker.check(builder.getOpForOperand(select, 1U)
                  .isEquivalent(Op::makeConsumeAs(Type(ScalarType::kI32), Shader.a)),
                "the operands are converted");
}

void checkFallback(test::Checker& checker) {
  Builder      builder;
  const Select Shader = makeSelectShader(builder, ScalarType::kUnknown, ScalarType::kUnknown);
  PropagateTypesPass::runPass(builder);

  const Op& result = builder.getOpForOperand(Shader.drain, 0U);
  checker.check(result.getOpCode()
                  == OpCode::kConsumeAs
                  && builder.getOpForOperand(result, 0U).getType()
                  == ScalarType::kU32,
                "integer if nothing is known");
}

void run(test::Checker& checker) {
  checkOperandType(checker);
  checkUseType(checker);
  checkFallback(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
