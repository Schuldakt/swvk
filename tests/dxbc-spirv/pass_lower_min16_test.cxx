/// @file pass_lower_min16_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the lowering of minimum precision types
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/lower_min16.hxx>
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

constexpr int32t kNegative = -5;
constexpr float  kHalf     = 0.5F;

/// @brief Instructions with minimum precision types
struct MinPrecision {
    SsaDef load;
    SsaDef drain;
};

auto makeMinPrecisionShader(Builder& builder) -> MinPrecision {
  const SsaDef Entry = beginShader(builder);
  const SsaDef Input = builder.add(Op::makeDclInput(Type(ScalarType::kMinF16, 2U), Entry, 0U, 0U));

  const SsaDef Float =
    builder.add(Op(OpCode::kConstant, Type(ScalarType::kMinF16)).addOperand(kHalf));
  const SsaDef Int =
    builder.add(Op(OpCode::kConstant, Type(ScalarType::kMinI16)).addOperand(kNegative));
  const SsaDef Undef = builder.makeUndef(Type(ScalarType::kMinU16));

  MinPrecision result;
  result.load  = builder.add(Op::makeInputLoad(Type(ScalarType::kMinF16, 2U), Input, SsaDef()));
  result.drain = builder.add(Op::makeDrain(Type(), Float, Int, Undef));
  endShader(builder);
  return result;
}

void checkEnabled(test::Checker& checker) {
  Builder            builder;
  const MinPrecision Shader = makeMinPrecisionShader(builder);
  LowerMin16Pass::runPass(builder, {.enableFloat16 = true, .enableInt16 = true});

  checker.check(builder.getOp(Shader.load).getType() == BasicType(ScalarType::kF16, 2U),
                "vector type");
  checker.check(
    builder.getOpForOperand(Shader.drain, 0U).isEquivalent(Op::makeConstant(Float16(kHalf))),
    "float constant");
  checker.check(builder.getOpForOperand(Shader.drain, 1U)
                  .isEquivalent(Op::makeConstant(static_cast<int16t>(kNegative))),
                "integer constant");
  checker.check(
    builder.getOpForOperand(Shader.drain, 2U).isEquivalent(Op::makeUndef(Type(ScalarType::kU16))),
    "undefined value");
}

void checkDisabled(test::Checker& checker) {
  Builder            builder;
  const MinPrecision Shader = makeMinPrecisionShader(builder);
  LowerMin16Pass::runPass(builder, {.enableFloat16 = false, .enableInt16 = false});

  checker.check(builder.getOp(Shader.load).getType() == BasicType(ScalarType::kF32, 2U),
                "vector type without 16-bit support");
  checker.check(
    builder.getOpForOperand(Shader.drain, 0U).isEquivalent(Op::makeConstant(kHalf))
      && builder.getOpForOperand(Shader.drain, 1U).isEquivalent(Op::makeConstant(kNegative)),
    "constants without 16-bit support");
}

void run(test::Checker& checker) {
  checkEnabled(checker);
  checkDisabled(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
