/// @file pass_buffer_indexing_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that selects between buffer loads become indexed loads
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/buffer_indexing.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;

constexpr BufferIndexingPass::Options kOptions   = {.allowDynamicIndexing = true};
constexpr uint32t                     kArraySize = 16U;

/// @brief Code that selects between elements of a buffer
struct Shader {
    SsaDef descriptor;
    SsaDef index;
};

/// @brief Declares a buffer and starts the code
auto beginShader(Builder& builder, const Type& type) -> Shader {
  const Type   Uint(ScalarType::kU32);
  const SsaDef Function = builder.add(Op::makeFunction(Type()));
  const SsaDef Entry    = builder.add(Op::makeEntryPoint(Function, ShaderStage::kVertex));
  const SsaDef Input    = builder.add(Op::makeDclInput(Uint, Entry, 0U, 0U));
  const SsaDef Cbv      = builder.add(Op::makeDclCbv(type, Entry, 0U, 0U, 1U));
  builder.add(Op::makeLabel());

  Shader shader;
  shader.descriptor =
    builder.add(Op::makeDescriptorLoad(Type(ScalarType::kCbv), Cbv, builder.makeConstant(0U)));
  shader.index = builder.add(Op::makeInputLoad(Uint, Input, SsaDef()));
  return shader;
}

/// @brief Selects a value if the index has a value, and another one if not
auto addSelect(Builder& builder, SsaDef index, uint32t value, SsaDef onTrue, SsaDef onFalse)
  -> SsaDef {
  const SsaDef Condition =
    builder.add(Op::makeIEq(Type(ScalarType::kBool), index, builder.makeConstant(value)));
  return builder.add(Op::makeSelect(Type(ScalarType::kF32), Condition, onTrue, onFalse));
}

void endShader(Builder& builder, SsaDef result) {
  builder.add(Op::makeDrain(Type(ScalarType::kF32), result));
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
}

void checkChain(test::Checker& checker) {
  constexpr uint32t kStride = 2U;
  constexpr uint32t kOffset = 3U;

  const Type        Float(ScalarType::kF32);
  Builder           builder;
  const Shader Shader = beginShader(builder, Type(ScalarType::kF32).addArrayDimension(kArraySize));
  SsaDef       value  = builder.makeConstant(0.0F);

  for (uint32t i = 0U; i < 3U; i++) {
    const SsaDef Load = builder.add(Op::makeBufferLoad(
      Float, Shader.descriptor, builder.makeConstant(kOffset + (i * kStride)), 4U));
    value             = addSelect(builder, Shader.index, i, Load, value);
  }

  endShader(builder, value);

  checker.check(!BufferIndexingPass::runPass(builder, {}), "disabled by default");
  checker.check(BufferIndexingPass::runPass(builder, kOptions), "chain replaced");

  for (const SsaDef Def : test::findAll(builder, OpCode::kSelect)) {
    const Op& load  = builder.getOpForOperand(Def, 1U);
    const Op& index = builder.getOpForOperand(load, 1U);
    checker.check(load.getOpCode()
                    == OpCode::kBufferLoad
                    && index.getOpCode()
                    == OpCode::kIAdd
                    && test::operandOf(index, 1U)
                    == builder.makeConstant(kOffset),
                  "load with a dynamic index");
    checker.check(builder.getOpForOperand(index, 0U).isEquivalent(Op::makeIMul(
                    Type(ScalarType::kU32), Shader.index, builder.makeConstant(kStride))),
                  "the index is multiplied with the stride");
  }
}

void checkVectorAddress(test::Checker& checker) {
  // The address of a load is a vector that is not put together from scalars, so there is no index
  // that could be changed
  const Type   Float(ScalarType::kF32);
  const Type   Address(ScalarType::kU32, 2U);
  Builder      builder;
  const Shader Shader = beginShader(
    builder, Type(ScalarType::kF32).addArrayDimension(2U).addArrayDimension(kArraySize));
  SsaDef value = builder.makeConstant(0.0F);

  for (uint32t i = 0U; i < 2U; i++) {
    const SsaDef Vector = builder.add(Op::makeDrain(Address, builder.makeConstant(i, i)));
    const SsaDef Load   = builder.add(Op::makeBufferLoad(Float, Shader.descriptor, Vector, 4U));
    value               = addSelect(builder, Shader.index, i, Load, value);
  }

  endShader(builder, value);
  checker.check(!BufferIndexingPass::runPass(builder, kOptions), "unknown index");
}

void run(test::Checker& checker) {
  checkChain(checker);
  checkVectorAddress(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
