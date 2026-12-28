/// @file pass_lower_consume_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the lowering of consume instructions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/lower_consume.hxx>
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

/// @brief Uses a value, so that it is not optimized away
auto drain(Builder& builder, SsaDef value) -> SsaDef {
  return builder.add(Op::makeDrain(Type(), value));
}

/// @brief Adds a value of a type that is not known at compile time
auto addInput(Builder& builder, SsaDef entry, ScalarType type) -> SsaDef {
  const SsaDef Input = builder.add(Op::makeDclInput(Type(type), entry, 0U, 0U));
  return builder.add(Op::makeInputLoad(Type(type), Input, SsaDef()));
}

void checkLowering(test::Checker& checker) {
  Builder      builder;
  const SsaDef Entry = beginShader(builder);
  const SsaDef Value = addInput(builder, Entry, ScalarType::kF32);
  const SsaDef Half  = addInput(builder, Entry, ScalarType::kF16);

  const SsaDef Cast = drain(builder, builder.add(Op::makeConsumeAs(Type(ScalarType::kU32), Value)));
  const SsaDef Convert =
    drain(builder, builder.add(Op::makeConsumeAs(Type(ScalarType::kF32), Half)));
  const SsaDef Both = drain(builder, builder.add(Op::makeConsumeAs(Type(ScalarType::kU32), Half)));
  endShader(builder);

  LowerConsumePass::runLowerConsumePass(builder);

  checker.check(
    builder.getOpForOperand(Cast, 0U).isEquivalent(Op::makeCast(Type(ScalarType::kU32), Value)),
    "types of the same size are cast");
  checker.check(builder.getOpForOperand(Convert, 0U)
                  .isEquivalent(Op::makeConvertFtoF(Type(ScalarType::kF32), Half)),
                "types of the same kind are converted");

  const Op& last = builder.getOpForOperand(Both, 0U);
  checker.check(last.getOpCode()
                  == OpCode::kCast
                  && builder.getOpForOperand(last, 0U).isEquivalent(
                    Op::makeConvertFtoF(Type(ScalarType::kF32), Half)),
                "small types are extended before the cast");
}

void checkConstants(test::Checker& checker) {
  constexpr uint32t kOneBits = 0x3F800000U;

  Builder           builder;
  beginShader(builder);
  const SsaDef One = builder.makeConstant(1.0F);
  const SsaDef Use = drain(builder, builder.add(Op::makeConsumeAs(Type(ScalarType::kU32), One)));
  endShader(builder);

  LowerConsumePass::runLowerConsumePass(builder);
  checker.check(builder.getOpForOperand(Use, 0U).isEquivalent(Op::makeConstant(kOneBits)),
                "constants keep their bits");
}

void checkChains(test::Checker& checker) {
  Builder      builder;
  const SsaDef Entry = beginShader(builder);
  const SsaDef Value = addInput(builder, Entry, ScalarType::kF32);
  const SsaDef First = builder.add(Op::makeConsumeAs(Type(ScalarType::kUnknown), Value));
  const SsaDef Same = drain(builder, builder.add(Op::makeConsumeAs(Type(ScalarType::kF32), First)));
  const SsaDef Direct =
    drain(builder, builder.add(Op::makeConsumeAs(Type(ScalarType::kI32), First)));
  endShader(builder);

  checker.check(LowerConsumePass::runResolveCastChainsPass(builder), "chains are found");
  checker.check(test::operandOf(builder.getOp(Same), 0U) == Value,
                "a chain back to the same type is removed");
  checker.check(builder.getOpForOperand(Direct, 0U)
                  .isEquivalent(Op::makeConsumeAs(Type(ScalarType::kI32), Value)),
                "a chain to another type is shortened");
  checker.check(!builder.getOp(First), "the first instruction is unused");
  checker.check(!LowerConsumePass::runResolveCastChainsPass(builder), "no chains are left");
}

void run(test::Checker& checker) {
  checkLowering(checker);
  checkConstants(checker);
  checkChains(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
