/// @file pass_buffer_kind_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the conversion between kinds of buffers
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/buffer_kind.hxx>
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

constexpr uint32t kDword = sizeof(uint32t);

/// @brief A read-write buffer and its descriptor
struct Buffer {
    SsaDef declaration;
    SsaDef descriptor;
};

auto addBuffer(Builder& builder, SsaDef entry, const Type& type, ResourceKind kind, UavFlags flags)
  -> Buffer {
  Buffer result;
  result.declaration = builder.add(Op::makeDclUav(type, entry, 0U, 0U, 1U, kind, flags));
  result.descriptor  = builder.add(
    Op::makeDescriptorLoad(Type(ScalarType::kUav), result.declaration, builder.makeConstant(0U)));
  return result;
}

auto isDeclaredAs(const Builder& builder, SsaDef def, ResourceKind kind, UavFlags flags) -> bool {
  const Op&     op    = builder.getOp(def);
  const uint32t First = op.getFirstLiteralOperandIndex();
  return op.getOperand(First + 3U).as<ResourceKind>()
         == kind
         && op.getOperand(First + 4U).as<UavFlags>()
         == flags;
}

void checkRawToTyped(test::Checker& checker) {
  Builder      builder;
  const Type   Uint(ScalarType::kU32);
  const Type   Vector(ScalarType::kF32, 2U);
  const SsaDef Entry = beginShader(builder);
  const Buffer Raw   = addBuffer(builder,
                                 Entry,
                                 Type(ScalarType::kU32).addArrayDimension(0U),
                                 ResourceKind::kBufferRaw,
                                 UavFlags());

  const SsaDef Load =
    builder.add(Op::makeBufferLoad(Vector, Raw.descriptor, builder.makeConstant(4U), kDword));
  const SsaDef Drain = builder.add(Op::makeDrain(Type(), Load));
  builder.add(Op::makeBufferStore(
    Raw.descriptor, builder.makeConstant(0U), builder.makeConstant(1.0F), kDword));
  endShader(builder);

  ConvertBufferKindPass::runPass(builder, {});
  checker.check(static_cast<bool>(builder.getOp(Load)), "nothing changes by default");

  ConvertBufferKindPass::runPass(builder, {.useTypedForRaw = true});

  checker.check(
    builder.getOp(Raw.declaration).getType()
      == ScalarType::kU32
      && isDeclaredAs(builder, Raw.declaration, ResourceKind::kBufferTyped, UavFlag::kFixedFormat),
    "the buffer is typed");

  const auto Loads = test::findAll(builder, OpCode::kBufferLoad);
  checker.check(
    Loads.size() == 2U && builder.getOp(Loads.front()).getType() == BasicType(ScalarType::kU32, 4U),
    "one load for each component");

  const Op& result = builder.getOpForOperand(Drain, 0U);
  checker.check(result.getOpCode() == OpCode::kCompositeConstruct && result.getType() == Vector,
                "the vector is put together again");

  const auto Stores = test::findAll(builder, OpCode::kBufferStore);
  checker.check(Stores.size()
                  == 1U
                  && builder.getOpForOperand(Stores.front(), 2U).getType()
                  == BasicType(ScalarType::kU32, 4U),
                "the store writes a vector");
  checker.check(
    builder.getOp(builder.getNext(Raw.descriptor))
      .isEquivalent(Op::makeIAdd(Uint, builder.makeConstant(4U), builder.makeConstant(0U))),
    "address of the first component");
}

void checkStructureAlignment(test::Checker& checker) {
  constexpr uint32t kAlignment = 16U;

  const auto        Convert    = [](uint32t dwords) -> bool {
    Builder      builder;
    const SsaDef Entry     = beginShader(builder);
    const Type   Structure = Type(ScalarType::kU32).addArrayDimension(dwords).addArrayDimension(0U);
    const Buffer Structured =
      addBuffer(builder, Entry, Structure, ResourceKind::kBufferStructured, UavFlags());
    const SsaDef Size = builder.add(Op::makeBufferQuerySize(Structured.descriptor));
    builder.add(Op::makeDrain(Type(), Size));
    endShader(builder);

    ConvertBufferKindPass::runPass(
      builder, {.useTypedForStructured = true, .minStructureAlignment = kAlignment});

    // The size of a typed buffer is a number of dwords
    return isDeclaredAs(
             builder, Structured.declaration, ResourceKind::kBufferTyped, UavFlag::kFixedFormat)
           && builder.getOp(Size).getOpCode()
           == OpCode::kUDiv
           && builder.getOpForOperand(Size, 1U).isEquivalent(Op::makeConstant(dwords));
  };

  checker.check(Convert(3U), "a structure of 12 bytes is not aligned");
  checker.check(!Convert(4U), "a structure of 16 bytes is aligned");
}

void checkTypedToRaw(test::Checker& checker) {
  Builder      builder;
  const Type   Uint(ScalarType::kU32);
  const Type   Vector(ScalarType::kU32, 4U);
  const SsaDef Entry = beginShader(builder);
  const Buffer Typed =
    addBuffer(builder, Entry, Uint, ResourceKind::kBufferTyped, UavFlag::kFixedFormat);
  const SsaDef Zero = builder.makeConstant(0U);
  const SsaDef Load = builder.add(Op::makeBufferLoad(Vector, Typed.descriptor, Zero, 0U));
  builder.add(Op::makeDrain(Type(), Load));
  endShader(builder);

  ConvertBufferKindPass::runPass(builder, {.useRawForTypedAtomic = true});

  checker.check(isDeclaredAs(builder, Typed.declaration, ResourceKind::kBufferRaw, UavFlags())
                  && builder.getOp(Typed.declaration).getType()
                  == Type(ScalarType::kU32).addArrayDimension(0U),
                "the buffer is raw");

  const Op& load = test::findFirst(builder, OpCode::kBufferLoad);
  checker.check(load.isEquivalent(Op::makeBufferLoad(Uint, Typed.descriptor, Zero, kDword)),
                "the load is scalar");
  checker.check(builder.getOp(Load).isEquivalent(
                  Op::makeCompositeConstruct(Vector, load.getDef(), Zero, Zero, Zero)),
                "other components are zero");
}

void checkFixedFormat(test::Checker& checker) {
  Builder      builder;
  const Type   Vector(ScalarType::kF32, 4U);
  const Type   Float(ScalarType::kF32);
  const SsaDef Entry  = beginShader(builder);
  const Buffer Read   = addBuffer(builder, Entry, Float, ResourceKind::kBufferTyped, UavFlags());
  const Buffer Unread = addBuffer(builder, Entry, Float, ResourceKind::kBufferTyped, UavFlags());
  const SsaDef Load =
    builder.add(Op::makeBufferLoad(Vector, Read.descriptor, builder.makeConstant(0U), 0U));
  builder.add(Op::makeDrain(Type(), Load));
  endShader(builder);

  ConvertBufferKindPass::runPass(builder, {.forceFormatForTypedUavRead = true});

  checker.check(
    isDeclaredAs(builder, Read.declaration, ResourceKind::kBufferTyped, UavFlag::kFixedFormat),
    "a buffer that is read needs a format");
  checker.check(isDeclaredAs(builder, Unread.declaration, ResourceKind::kBufferTyped, UavFlags()),
                "a buffer that is not read does not");
}

void run(test::Checker& checker) {
  checkRawToTyped(checker);
  checkStructureAlignment(checker);
  checkTypedToRaw(checker);
  checkFixedFormat(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
