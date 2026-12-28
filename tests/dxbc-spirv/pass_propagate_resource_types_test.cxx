/// @file pass_propagate_resource_types_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the type inference for resources
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/propagate_resource_types.hxx>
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

constexpr uint32t kVec4Size = 4U;
constexpr uint32t kDword    = sizeof(uint32t);

/// @brief A constant buffer of eight unknown vectors
struct ConstantBuffer {
    SsaDef buffer;
    SsaDef descriptor;
    SsaDef index;
};

auto addConstantBuffer(Builder& builder, SsaDef entry) -> ConstantBuffer {
  constexpr uint32t kVectorCount = 8U;

  const Type        Uint(ScalarType::kU32);
  ConstantBuffer    result;
  result.buffer     = builder.add(Op::makeDclCbv(
    Type(ScalarType::kUnknown, kVec4Size).addArrayDimension(kVectorCount), entry, 0U, 0U, 1U));
  result.descriptor = builder.add(
    Op::makeDescriptorLoad(Type(ScalarType::kCbv), result.buffer, builder.makeConstant(0U)));

  const SsaDef Input = builder.add(Op::makeDclInput(Uint, entry, 0U, 0U));
  result.index       = builder.add(Op::makeInputLoad(Uint, Input, SsaDef()));
  return result;
}

/// @brief Loads a value and uses it with a known type
/// @returns The instruction that uses the value
auto loadAs(Builder& builder, const ConstantBuffer& buffer, SsaDef address, BasicType type)
  -> SsaDef {
  const SsaDef Value =
    builder.add(Op::makeBufferLoad(Type(ScalarType::kUnknown, type.getVectorSize()),
                                   buffer.descriptor,
                                   address,
                                   type.isScalar() ? kDword : kDword * kVec4Size));
  return builder.add(Op::makeDrain(Type(), builder.add(Op::makeConsumeAs(Type(type), Value))));
}

void checkConstantBuffer(test::Checker& checker) {
  Builder              builder;
  const SsaDef         Entry  = beginShader(builder);
  const ConstantBuffer Buffer = addConstantBuffer(builder, Entry);

  const SsaDef         Vector =
    loadAs(builder, Buffer, builder.makeConstant(0U), BasicType(ScalarType::kF32, kVec4Size));
  const SsaDef Scalar =
    loadAs(builder, Buffer, builder.makeConstant(1U, 2U), BasicType(ScalarType::kI32));
  endShader(builder);

  PropagateResourceTypesPass::runPass(builder, {});

  // Unused vectors at the end are cut off
  Type expected(ScalarType::kF32, kVec4Size);
  expected.addStructMember(ScalarType::kI32, kVec4Size);
  checker.check(builder.getOp(Buffer.buffer).getType() == expected, "structure of both vectors");

  const Op& scalar = builder.getOpForOperand(Scalar, 0U);
  checker.check(scalar.getOpCode()
                  == OpCode::kBufferLoad
                  && scalar.getType()
                  == ScalarType::kI32
                  && builder.getOpForOperand(scalar, 1U).isEquivalent(Op::makeConstant(1U, 2U)),
                "a component is loaded with its type");
  checker.check(test::findFirst(builder, OpCode::kBufferLoad).getType()
                  == BasicType(ScalarType::kF32, kVec4Size)
                  && builder.getOp(Vector),
                "a vector is loaded with its type");
}

void checkDynamicIndex(test::Checker& checker) {
  Builder              builder;
  const SsaDef         Entry  = beginShader(builder);
  const ConstantBuffer Buffer = addConstantBuffer(builder, Entry);

  loadAs(builder, Buffer, Buffer.index, BasicType(ScalarType::kF32, kVec4Size));
  endShader(builder);

  PropagateResourceTypesPass::runPass(builder, {});

  checker.check(builder.getOp(Buffer.buffer).getType().isArrayType()
                  && builder.getOp(Buffer.buffer).getType().getBaseType(0U)
                  == BasicType(ScalarType::kF32, kVec4Size),
                "a dynamically indexed buffer stays an array");
  checker.check(test::operandOf(test::findFirst(builder, OpCode::kBufferLoad), 1U) == Buffer.index,
                "the index does not change");
}

void checkScratch(test::Checker& checker) {
  Builder      builder;
  const Type   Unknown(ScalarType::kUnknown);
  const SsaDef Entry = beginShader(builder);
  const SsaDef Array = builder.add(
    Op::makeDclScratch(Type(ScalarType::kUnknown, kVec4Size).addArrayDimension(kVec4Size), Entry));

  // Only the third component is used
  const SsaDef Address = builder.makeConstant(1U, 2U);
  const SsaDef One     = builder.makeConstant(1.0F);
  const SsaDef Store =
    builder.add(Op::makeScratchStore(Array, Address, builder.add(Op::makeConsumeAs(Unknown, One))));
  const SsaDef Load = builder.add(Op::makeScratchLoad(Unknown, Array, Address));
  builder.add(Op::makeDrain(Type(), builder.add(Op::makeConsumeAs(Type(ScalarType::kF32), Load))));
  endShader(builder);

  PropagateResourceTypesPass::runPass(builder, {});

  checker.check(builder.getOp(Array).getType()
                  == Type(ScalarType::kF32).addArrayDimension(kVec4Size),
                "unused components are removed");
  checker.check(
    builder.getOp(Store).isEquivalent(Op::makeScratchStore(Array, builder.makeConstant(1U), One)),
    "the store has the right type and address");
}

void checkTypedBuffer(test::Checker& checker) {
  Builder      builder;
  const SsaDef Entry = beginShader(builder);
  const auto   Add   = [&](ResourceKind kind) -> SsaDef {
    return builder.add(
      Op::makeDclSrv(Type(ScalarType::kUnknown).addArrayDimension(0U), Entry, 0U, 0U, 1U, kind));
  };

  const SsaDef Raw   = Add(ResourceKind::kBufferRaw);
  const SsaDef Typed = Add(ResourceKind::kBufferTyped);
  endShader(builder);

  PropagateResourceTypesPass::runPass(builder, {});
  checker.check(builder.getOp(Raw).getType() == Type(ScalarType::kU32).addArrayDimension(0U),
                "a raw buffer without uses has integers");
  checker.check(builder.getOp(Typed).getType().getBaseType(0U).isUnknownType(),
                "typed buffers are ignored");
}

/// Loads the last two components of a vector, with sparse feedback
void checkPartialLoad(test::Checker& checker) {
  Builder      builder;
  const Type   Uint(ScalarType::kU32);
  const SsaDef Entry = beginShader(builder);
  const SsaDef Buffer =
    builder.add(Op::makeDclSrv(Type(ScalarType::kF32, kVec4Size).addArrayDimension(0U),
                               Entry,
                               0U,
                               0U,
                               1U,
                               ResourceKind::kBufferStructured));
  const SsaDef Descriptor =
    builder.add(Op::makeDescriptorLoad(Type(ScalarType::kSrv), Buffer, builder.makeConstant(0U)));

  Type loadType(ScalarType::kU32);
  loadType.addStructMember(ScalarType::kF32, 2U);

  Op load = Op::makeBufferLoad(loadType, Descriptor, builder.makeConstant(3U, 2U), kDword);
  load.setFlags(OpFlag::kSparseFeedback);
  const SsaDef Load = builder.add(load);
  builder.add(Op::makeDrain(Type(), Load));
  endShader(builder);

  PropagateResourceTypesPass(builder, {}).rewritePartialVectorLoads();

  Type fullType(ScalarType::kU32);
  fullType.addStructMember(ScalarType::kF32, kVec4Size);

  const Op& fullLoad = test::findFirst(builder, OpCode::kBufferLoad);
  checker.check(fullLoad.getType()
                  == fullType
                  && builder.getOpForOperand(fullLoad, 1U).isEquivalent(Op::makeConstant(3U)),
                "the whole vector is loaded");

  const Op& result = builder.getOp(Load);
  checker.check(result.getOpCode() == OpCode::kCompositeConstruct && result.getType() == loadType,
                "the result keeps its type");
  checker.check(
    builder.getOpForOperand(result, 0U)
      .isEquivalent(Op::makeCompositeExtract(Uint, fullLoad.getDef(), builder.makeConstant(0U))),
    "the feedback is passed on");

  const Op& data = builder.getOpForOperand(result, 1U);
  checker.check(data.getOperandCount()
                  == 2U
                  && builder.getOpForOperand(data, 0U).isEquivalent(Op::makeCompositeExtract(
                    Type(ScalarType::kF32), fullLoad.getDef(), builder.makeConstant(1U, 2U))),
                "two components are picked");
}

void run(test::Checker& checker) {
  checkConstantBuffer(checker);
  checkDynamicIndex(checker);
  checkScratch(checker);
  checkTypedBuffer(checker);
  checkPartialLoad(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
