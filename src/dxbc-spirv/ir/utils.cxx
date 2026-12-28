/// @file utils.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Helpers for control flow, constants and vectors in the intermediate representation
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <concepts>
#include <limits>
#include <span>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/util/bit.hxx>
#include <dxbc-spirv/util/flags.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// Use lists are copied to a vector with this many embedded elements
constexpr usize kMaxEmbeddedUses = 64U;

/// @brief A literal in the two forms that conversions start from
struct NormalizedLiteral {
    uint64t integer = 0U;
    double  number  = 0.0;
};

/// @brief Converts to an integer, rounding towards zero
///
/// Numbers that are out of range, and NaN, give the lowest integer, which is what x86 does.
auto truncateToInteger(double number) -> int64t {
  constexpr double kLimit = 0x1p63;

  return number >= -kLimit && number < kLimit ? static_cast<int64t>(number)
                                              : dakt::numeric_limits<int64t>::min();
}

template <ScalarValue T> auto normalizeLiteralAs(Operand literal) -> NormalizedLiteral {
  const auto Value = literal.as<T>();

  if constexpr (dakt::integral<T>) {
    return {.integer = static_cast<uint64t>(Value), .number = static_cast<double>(Value)};
  } else {
    const auto Number = static_cast<double>(Value);
    return {.integer = static_cast<uint64t>(truncateToInteger(Number)), .number = Number};
  }
}

auto normalizeLiteral(ScalarType type, Operand literal) -> NormalizedLiteral {
  switch (type) {
    case ScalarType::kBool   : return normalizeLiteralAs<bool>(literal);
    case ScalarType::kI8     : return normalizeLiteralAs<int8t>(literal);
    case ScalarType::kI16    : return normalizeLiteralAs<int16t>(literal);
    case ScalarType::kMinI16 :
    case ScalarType::kI32    : return normalizeLiteralAs<int32t>(literal);
    case ScalarType::kI64    : return normalizeLiteralAs<int64t>(literal);
    case ScalarType::kU8     : return normalizeLiteralAs<uint8t>(literal);
    case ScalarType::kU16    : return normalizeLiteralAs<uint16t>(literal);
    case ScalarType::kMinU16 :
    case ScalarType::kUnknown:
    case ScalarType::kU32    : return normalizeLiteralAs<uint32t>(literal);
    case ScalarType::kU64    : return normalizeLiteralAs<uint64t>(literal);
    case ScalarType::kF16    : return normalizeLiteralAs<Float16>(literal);
    case ScalarType::kMinF16 :
    case ScalarType::kF32    : return normalizeLiteralAs<float>(literal);
    case ScalarType::kF64    : return normalizeLiteralAs<double>(literal);
    default                  : break;
  }

  assert(false);
  return {};
}

void rewriteBlockInPhiUse(Builder& builder, SsaDef phi, SsaDef oldBlock, SsaDef newBlock) {
  const Op& oldPhi = builder.getOp(phi);

  assert(oldPhi.getOpCode() == OpCode::kPhi);
  assert(builder.getOp(oldBlock).getOpCode() == OpCode::kLabel);
  assert(!newBlock || builder.getOp(newBlock).getOpCode() == OpCode::kLabel);

  Op newPhi(OpCode::kPhi, oldPhi.getType());
  newPhi.setFlags(oldPhi.getFlags());

  forEachPhiOperand(oldPhi, [&newPhi, oldBlock, newBlock](SsaDef block, SsaDef value) -> void {
    const SsaDef Block = block == oldBlock ? newBlock : block;

    if (Block) {
      newPhi.addPhi(Block, value);
    }
  });

  if (newPhi.getOperandCount() > 2U) {
    builder.rewriteOp(phi, dakt::move(newPhi));
    return;
  }

  // Resolve a trivial phi right away
  const auto Value = newPhi.getOperand(1U).as<SsaDef>();
  builder.rewriteDef(phi, Value != phi ? Value : builder.makeUndef(oldPhi.getType()));
}

/// @returns The phis among the users of a block
auto collectPhiUses(const Builder& builder, SsaDef block) -> SmallVector<SsaDef, kMaxEmbeddedUses> {
  SmallVector<SsaDef, kMaxEmbeddedUses> phis;

  for (const Op& use : builder.getUses(block)) {
    if (use.getOpCode() == OpCode::kPhi) {
      phis.push_back(use.getDef());
    }
  }

  return phis;
}

/// @brief Builds the bits of wide scalars from multiple narrow ones each
void mergeLiterals(Op& result, const Op& op, uint32t srcBits, uint32t dstBits) {
  uint32t index = 0U;

  while (index < op.getOperandCount()) {
    uint64t literal = 0U;

    for (uint32t shift = 0U; shift < dstBits; shift += srcBits) {
      const auto Source  = op.getOperand(index++).as<uint64t>();
      literal           |= util::bextract(Source, 0U, srcBits) << shift;
    }

    result.addOperand(literal);
  }
}

/// @brief Splits the bits of wide scalars into multiple narrow ones each
void splitLiterals(Op& result, const Op& op, uint32t srcBits, uint32t dstBits) {
  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    const auto Source = op.getOperand(i).as<uint64t>();

    for (uint32t shift = 0U; shift < srcBits; shift += dstBits) {
      result.addOperand(util::bextract(Source, shift, dstBits));
    }
  }
}

} // namespace

auto findContainingBlock(const Builder& builder, SsaDef def) -> SsaDef {
  for (def = builder.getPrev(def); def; def = builder.getPrev(def)) {
    const OpCode Code = builder.getOp(def).getOpCode();

    if (Code == OpCode::kLabel) {
      return def;
    }

    if (Code == OpCode::kFunction || isBlockTerminator(Code)) {
      break;
    }
  }

  return {};
}

auto removeIfUnused(Builder& builder, SsaDef def) -> dakt::pair<bool, SsaDef> {
  if (builder.getUseCount(def) == 0U) {
    return {true, builder.remove(def)};
  }

  return {false, def};
}

auto isOnlyUse(const Builder& builder, SsaDef def, SsaDef use) -> bool {
  return dakt::ranges::all_of(builder.getUses(def), [use](const Op& user) -> bool {
    return user.getDef() == use || user.isDeclarative();
  });
}

void rewriteBlockInPhiUses(Builder& builder, SsaDef oldBlock, SsaDef newBlock) {
  for (const SsaDef Phi : collectPhiUses(builder, oldBlock)) {
    rewriteBlockInPhiUse(builder, Phi, oldBlock, newBlock);
  }
}

void rewriteBlockInPhiUsesInBlock(Builder& builder,
                                  SsaDef   targetBlock,
                                  SsaDef   oldBlock,
                                  SsaDef   newBlock) {
  for (const SsaDef Phi : collectPhiUses(builder, oldBlock)) {
    if (findContainingBlock(builder, Phi) == targetBlock) {
      rewriteBlockInPhiUse(builder, Phi, oldBlock, newBlock);
    }
  }
}

auto normalizeTypeForConsume(ScalarType type) -> ScalarType {
  switch (type) {
    case ScalarType::kF16:
    case ScalarType::kF32:
    case ScalarType::kMinF16 : return ScalarType::kF32;

    case ScalarType::kI8     :
    case ScalarType::kI16    :
    case ScalarType::kI32    :
    case ScalarType::kMinI16 : return ScalarType::kI32;

    case ScalarType::kUnknown:
    case ScalarType::kU8     :
    case ScalarType::kU16    :
    case ScalarType::kU32    :
    case ScalarType::kMinU16 : return ScalarType::kU32;

    case ScalarType::kF64    :
    case ScalarType::kI64    :
    case ScalarType::kU64    : return type;

    default                  : break;
  }

  assert(false);
  return ScalarType::kUnknown;
}

auto normalizeTypeForConsume(BasicType type) -> BasicType {
  return BasicType(normalizeTypeForConsume(type.getBaseType()), type.getVectorSize());
}

auto convertConstant(const Op& op, BasicType dstType) -> Op {
  assert(op.getType().isBasicType());

  const BasicType SrcType = op.getType().getBaseType(0U);
  assert(SrcType.getVectorSize() == dstType.getVectorSize());

  if (SrcType == dstType) {
    return op;
  }

  Op result(OpCode::kConstant, Type(dstType));

  for (uint32t i = 0U; i < dstType.getVectorSize(); i++) {
    const NormalizedLiteral Literal = normalizeLiteral(SrcType.getBaseType(), op.getOperand(i));

    result.addOperand(dstType.isFloatType() ? makeLiteral(dstType.getBaseType(), Literal.number)
                                            : makeLiteral(dstType.getBaseType(), Literal.integer));
  }

  return result;
}

auto castConstant(const Op& op, BasicType dstType) -> Op {
  assert(op.getType().isBasicType());

  const BasicType SrcType = op.getType().getBaseType(0U);
  assert(dstType.byteSize() == SrcType.byteSize() && dstType.byteSize() != 0U);

  if (SrcType == dstType) {
    return op;
  }

  const uint32t SrcBits = bitWidth(SrcType.getBaseType());
  const uint32t DstBits = bitWidth(dstType.getBaseType());

  Op            result(OpCode::kConstant, Type(dstType));

  if (SrcBits < DstBits) {
    mergeLiterals(result, op, SrcBits, DstBits);
  } else {
    splitLiterals(result, op, SrcBits, DstBits);
  }

  // Signed literals are stored with their sign extended to 64 bits
  if (dstType.isSignedIntType()) {
    for (uint32t i = 0U; i < result.getOperandCount(); i++) {
      const auto Literal = result.getOperand(i).as<uint64t>();
      result.setOperand(i, util::bextractSigned<int64t>(Literal, 0U, DstBits));
    }
  }

  return result;
}

auto consumeConstant(const Op& op, BasicType dstType) -> Op {
  assert(op.getType().isBasicType());

  const BasicType SrcType = op.getType().getBaseType(0U);
  assert(SrcType.getVectorSize() == dstType.getVectorSize());

  const Op Extended = convertConstant(op, normalizeTypeForConsume(SrcType));
  return convertConstant(castConstant(Extended, normalizeTypeForConsume(dstType)), dstType);
}

auto broadcastScalar(Builder& builder, SsaDef def, util::WriteMask mask) -> SsaDef {
  const BasicType SourceType = builder.getOp(def).getType().getBaseType(0U);
  const BasicType VectorType = makeVectorType(SourceType.getBaseType(), mask);

  if (util::componentCount(mask) <= 1U || VectorType.isScalar()) {
    return def;
  }

  assert(SourceType.isScalar());

  Op op(OpCode::kCompositeConstruct, Type(VectorType));

  for (uint32t i = 0U; i < VectorType.getVectorSize(); i++) {
    op.addOperand(def);
  }

  return builder.add(dakt::move(op));
}

auto swizzleVector(Builder& builder, SsaDef value, util::Swizzle swizzle, util::WriteMask writeMask)
  -> SsaDef {
  assert(builder.getOp(value).getType().isBasicType());

  const BasicType VectorType = builder.getOp(value).getType().getBaseType(0U);

  if (VectorType.isScalar()) {
    return broadcastScalar(builder, value, writeMask);
  }

  // Extract components one by one and then assemble the vector again
  SmallVector<SsaDef, util::kMaxComponents> components;

  for (const util::ComponentBit Bit : util::eachFlag(writeMask)) {
    const SsaDef Index = builder.makeConstant(uint32t{dakt::to_underlying(swizzle.map(Bit))});
    components.push_back(
      builder.add(Op::makeCompositeExtract(Type(VectorType.getBaseType()), value, Index)));
  }

  return buildVector(builder, VectorType.getBaseType(), components);
}

auto composite(Builder&                 builder,
               BasicType                type,
               dakt::span<const SsaDef> components,
               util::Swizzle            swizzle,
               util::WriteMask          mask) -> SsaDef {
  // Apply the swizzle and mask to get the components in the right order
  SmallVector<SsaDef, util::kMaxComponents> scalars;

  for (const util::ComponentBit Bit : util::eachFlag(mask)) {
    scalars.push_back(components[dakt::to_underlying(swizzle.map(Bit))]);
    assert(scalars.back());
  }

  // The component count must match, or be exactly 1 so that the component can be broadcast
  assert(scalars.size() == type.getVectorSize() || scalars.size() == 1U);

  if (type.isScalar()) {
    return scalars.front();
  }

  Op op(OpCode::kCompositeConstruct, Type(type));

  for (usize i = 0U; i < type.getVectorSize(); i++) {
    op.addOperand(scalars[dakt::min(i, scalars.size() - 1U)]);
  }

  return builder.add(dakt::move(op));
}

auto buildVector(Builder& builder, ScalarType scalarType, dakt::span<const SsaDef> scalars)
  -> SsaDef {
  if (scalars.empty()) {
    return {};
  }

  if (scalars.size() == 1U) {
    return scalars.front();
  }

  Op op(OpCode::kCompositeConstruct, Type(scalarType, static_cast<uint32t>(scalars.size())));

  for (const SsaDef Scalar : scalars) {
    op.addOperand(Scalar);
  }

  return builder.add(dakt::move(op));
}

auto extractFromVector(Builder& builder, SsaDef def, uint32t component) -> SsaDef {
  const Op& op = builder.getOp(def);

  if (op.getType().isScalarType()) {
    return def;
  }

  if (op.getOpCode() == OpCode::kCompositeConstruct) {
    return op.getOperand(component).as<SsaDef>();
  }

  return builder.add(Op::makeCompositeExtract(
    op.getType().getSubType(component), def, builder.makeConstant(component)));
}

auto insertIntoVector(Builder& builder, SsaDef def, uint32t component, SsaDef value) -> SsaDef {
  const Op& op = builder.getOp(def);
  assert(op.getType().isBasicType());

  if (op.getType().isScalarType()) {
    return value;
  }

  const BasicType VectorType = op.getType().getBaseType(0U);
  assert(component < VectorType.getVectorSize());
  assert(builder.getOp(value).getType() == VectorType.getBaseType());

  Op result(OpCode::kCompositeConstruct, op.getType());

  for (uint32t i = 0U; i < VectorType.getVectorSize(); i++) {
    result.addOperand(i == component ? value : extractFromVector(builder, def, i));
  }

  return builder.add(dakt::move(result));
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
