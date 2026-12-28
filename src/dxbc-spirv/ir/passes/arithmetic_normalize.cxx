/// @file arithmetic_normalize.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Reorders operands, and eliminates casts and packed conversions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <optional>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>
#include <dxbc-spirv/ir/utils.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

constexpr uint32t kWordBits   = 16U;
constexpr uint32t kWordFactor = 1U << kWordBits;

/// Mask that does not change a 32-bit value
constexpr uint32t kNoMask     = 0xFFFFFFFFU;

/// @returns Opcode of the comparison with the same result if the operands are swapped
auto swapCompare(OpCode opCode) -> OpCode {
  switch (opCode) {
    case OpCode::kFLt: return OpCode::kFGt;
    case OpCode::kFLe: return OpCode::kFGe;
    case OpCode::kFGt: return OpCode::kFLt;
    case OpCode::kFGe: return OpCode::kFLe;

    case OpCode::kSLt: return OpCode::kSGt;
    case OpCode::kSLe: return OpCode::kSGe;
    case OpCode::kSGt: return OpCode::kSLt;
    case OpCode::kSGe: return OpCode::kSLe;

    case OpCode::kULt: return OpCode::kUGt;
    case OpCode::kULe: return OpCode::kUGe;
    case OpCode::kUGt: return OpCode::kULt;
    case OpCode::kUGe: return OpCode::kULe;

    default          : return opCode;
  }
}

auto shouldFlipOperands(const ArithmeticContext& ctx, const Op& op) -> bool {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  // Ensure that constant operands are always on the right
  if (a.isConstant() != b.isConstant()) {
    return a.isConstant();
  }

  // Help CSE by further normalizing expressions within the shader. Don't flip float operands since
  // doing so breaks invariance.
  return a.getType().isBasicType()
         && !a.getType().getBaseType(0U).isFloatType()
         && a.getDef()
         > b.getDef();
}

/// @brief Swaps the first two operands if necessary, which also works for multiply-add
auto swapOperands(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (!shouldFlipOperands(ctx, op)) {
    return {};
  }

  Op newOp = op;
  newOp.setOpCode(swapCompare(op.getOpCode()))
    .setOperand(0U, op.getOperand(1U))
    .setOperand(1U, op.getOperand(0U));

  return ctx.rewrite(op, dakt::move(newOp));
}

/// @returns Source of a cast between the signed and unsigned variant of a type, or null if the
///          instruction is not such a cast
auto getSignCastSource(const ArithmeticContext& ctx, const Op& op) -> SsaDef {
  if (op.getOpCode() != OpCode::kCast) {
    return {};
  }

  const Op& source = ctx.operand(op, 0U);
  return checkIntTypeCompatibility(op.getType(), source.getType()) ? source.getDef() : SsaDef();
}

auto resolveSignCompare(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&    b       = ctx.operand(op, 1U);
  const SsaDef SourceA = getSignCastSource(ctx, ctx.operand(op, 0U));

  if (!SourceA) {
    return {};
  }

  const Type& sourceType = ctx.getOp(SourceA).getType();
  SsaDef      sourceB    = getSignCastSource(ctx, b);

  // If the second operand is a constant, simply cast it
  if (b.isConstant()) {
    sourceB = ctx.builder().add(castConstant(b, sourceType.getBaseType(0U)));
  }

  // cast(a) == cast(b) -> a == b if source types are the same
  if (!sourceB || ctx.getOp(sourceB).getType() != sourceType) {
    return {};
  }

  return ctx.rewrite(op, makeOp(op.getOpCode(), op.getType(), OpFlags(), SourceA, sourceB));
}

auto makeSigned(ScalarType type) -> ScalarType {
  switch (type) {
    case ScalarType::kU8 : return ScalarType::kI8;
    case ScalarType::kU16: return ScalarType::kI16;
    case ScalarType::kU32: return ScalarType::kI32;
    case ScalarType::kU64: return ScalarType::kI64;
    default              : return ScalarType::kVoid;
  }
}

auto hasNegativeComponent(const Op& op) -> bool {
  if (!op.isConstant()) {
    return false;
  }

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    if (getConstantAsSint(op, i) < 0) {
      return true;
    }
  }

  return false;
}

/// @returns Whether an instruction is a cast from a signed to an unsigned integer
auto isCastFromSigned(const ArithmeticContext& ctx, const Op& op) -> bool {
  const SsaDef Source = getSignCastSource(ctx, op);
  return Source && ctx.getOp(Source).getType().getBaseType(0U).isSignedIntType();
}

/// @param considerConstants Whether negative constants count as signed operands
auto resolveSignBinary(ArithmeticContext& ctx, const Op& op, bool considerConstants)
  -> ArithmeticProgress {
  const Op&    a       = ctx.operand(op, 0U);
  const Op&    b       = ctx.operand(op, 1U);

  const SsaDef SourceA = getSignCastSource(ctx, a);
  const SsaDef SourceB = getSignCastSource(ctx, b);

  // If both operands are casts from the same type, rewrite the op to operate on the source type of
  // both operands instead.
  if (SourceA && SourceB && ctx.getOp(SourceA).getType() == ctx.getOp(SourceB).getType()) {
    const SsaDef Result = ctx.insert(
      op, makeOp(op.getOpCode(), ctx.getOp(SourceA).getType(), OpFlags(), SourceA, SourceB));

    return ctx.rewrite(op, Op::makeCast(op.getType(), Result), Result);
  }

  // If at least one incoming operand is signed, including constants, promote the entire
  // instruction to a signed type.
  const BasicType  ResultType   = op.getType().getBaseType(0U);
  const ScalarType SignedScalar = makeSigned(ResultType.getBaseType());

  if (SignedScalar == ScalarType::kVoid) {
    return {};
  }

  if (!isCastFromSigned(ctx, a)
      && !isCastFromSigned(ctx, b)
      && (!considerConstants || !hasNegativeComponent(b))) {
    return {};
  }

  const Type   SignedType(SignedScalar, ResultType.getVectorSize());
  const SsaDef CastA  = ctx.insert(op, Op::makeCast(SignedType, a.getDef()));
  const SsaDef CastB  = ctx.insert(op, Op::makeCast(SignedType, b.getDef()));
  const SsaDef Result = ctx.insert(op, makeOp(op.getOpCode(), SignedType, OpFlags(), CastA, CastB));

  return ctx.rewrite(op, Op::makeCast(op.getType(), Result), CastA);
}

/// @brief op(cast(a)) -> cast(op(a))
auto resolveSignUnary(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const SsaDef Source = getSignCastSource(ctx, ctx.operand(op, 0U));

  if (!Source) {
    return {};
  }

  const SsaDef Result =
    ctx.insert(op, makeOp(op.getOpCode(), ctx.getOp(Source).getType(), OpFlags(), Source));

  return ctx.rewrite(op, Op::makeCast(op.getType(), Result), Result);
}

/// @brief op(cast(a)) -> op(a) for instructions whose result type does not depend on the operand
auto resolveSignConsume(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const SsaDef Source = getSignCastSource(ctx, ctx.operand(op, 0U));

  return Source ? ctx.rewrite(op, makeOp(op.getOpCode(), op.getType(), OpFlags(), Source))
                : ArithmeticProgress();
}

auto resolveSignShift(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  // Check shift amount independently, it does not affect the result type so we can simply
  // eliminate the cast.
  if (const SsaDef SourceB = getSignCastSource(ctx, b)) {
    return ctx.rewrite(op, makeOp(op.getOpCode(), op.getType(), OpFlags(), a.getDef(), SourceB));
  }

  // The first operand determines the result type.
  const SsaDef SourceA = getSignCastSource(ctx, a);

  if (!SourceA) {
    return {};
  }

  const SsaDef Result = ctx.insert(
    op, makeOp(op.getOpCode(), ctx.getOp(SourceA).getType(), OpFlags(), SourceA, b.getDef()));

  return ctx.rewrite(op, Op::makeCast(op.getType(), Result), Result);
}

/// @brief The two halves of an integer
struct PackedWords {
    SsaDef lo;
    SsaDef hi;
};

/// @brief Finds the operands of an instruction that combines two 16-bit values
auto getPackedWords(const ArithmeticContext& ctx, const Op& op) -> PackedWords {
  PackedWords result;

  // bfi(a, b, 16, 16)
  if (op.getOpCode() == OpCode::kIBitInsert) {
    if (isConstantValue(ctx.operand(op, 2U), kWordBits)
        && isConstantValue(ctx.operand(op, 3U), kWordBits)) {
      result.lo = op.getOperand(0U).as<SsaDef>();
      result.hi = op.getOperand(1U).as<SsaDef>();
    }

    return result;
  }

  // a | (b << 16), a + (b * 65536), or any combination thereof
  for (uint32t i = 0U; i < 2U; i++) {
    const Op&  arg    = ctx.operand(op, i);
    const bool bShift = arg.getOpCode() == OpCode::kIShl;

    if (!bShift && arg.getOpCode() != OpCode::kIMul) {
      result.lo = arg.getDef();
    } else if (isConstantValue(ctx.operand(arg, 1U), bShift ? kWordBits : kWordFactor)) {
      result.hi = arg.getOperand(0U).as<SsaDef>();
    }
  }

  return result;
}

/// @brief Skips a constant mask
/// @param def Value that may be masked. Receives the value without the mask.
/// @returns The mask, or null if there is none
auto stripMask(const ArithmeticContext& ctx, SsaDef& def) -> SsaDef {
  const Op& op = ctx.getOp(def);

  if (op.getOpCode() != OpCode::kIAnd || !ctx.operand(op, 1U).isConstant()) {
    return {};
  }

  def = op.getOperand(0U).as<SsaDef>();
  return op.getOperand(1U).as<SsaDef>();
}

} // namespace

auto reorderOperands(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  switch (op.getOpCode()) {
    case OpCode::kFEq:
    case OpCode::kFNe:
    case OpCode::kFLt:
    case OpCode::kFLe:
    case OpCode::kFGt:
    case OpCode::kFGe:
    case OpCode::kIEq:
    case OpCode::kINe:
    case OpCode::kSLt:
    case OpCode::kSLe:
    case OpCode::kSGt:
    case OpCode::kSGe:
    case OpCode::kULt:
    case OpCode::kULe:
    case OpCode::kUGt:
    case OpCode::kUGe:
    case OpCode::kBAnd:
    case OpCode::kBOr:
    case OpCode::kBEq:
    case OpCode::kBNe:
    case OpCode::kFAdd:
    case OpCode::kFMul:
    case OpCode::kFMulLegacy:
    case OpCode::kFMad:
    case OpCode::kFMadLegacy:
    case OpCode::kFMin:
    case OpCode::kFMax:
    case OpCode::kFDot:
    case OpCode::kFDotLegacy:
    case OpCode::kIAnd:
    case OpCode::kIOr:
    case OpCode::kIXor:
    case OpCode::kIAdd:
    case OpCode::kIAddCarry:
    case OpCode::kIMul:
    case OpCode::kSMulExtended:
    case OpCode::kUMulExtended:
    case OpCode::kSMin:
    case OpCode::kSMax:
    case OpCode::kUMin:
    case OpCode::kUMax        : return swapOperands(ctx, op);

    default                   : return {};
  }
}

auto resolveBuiltInCompare(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const OpCode Code       = op.getOpCode();
  const bool   bIsLess    = Code == OpCode::kULt || Code == OpCode::kULe;
  const bool   bIsGreater = Code == OpCode::kUGt || Code == OpCode::kUGe;

  if (!bIsLess && !bIsGreater && Code != OpCode::kIEq && Code != OpCode::kINe) {
    return {};
  }

  const Op&  b        = ctx.operand(op, 1U);
  const auto BuiltInA = ctx.getBuiltInInput(ctx.operand(op, 0U));
  const auto BuiltInB = ctx.getBuiltInInput(b);

  // Whether the first operand is known to be the smaller or larger one
  bool less           = false;
  bool greater        = false;

  if (BuiltInA == BuiltIn::kTessControlPointId) {
    less = BuiltInB == BuiltIn::kTessControlPointCountIn;
  } else if (BuiltInA == BuiltIn::kTessControlPointCountIn) {
    greater = BuiltInB == BuiltIn::kTessControlPointId || isConstantValue(b, 0);
  } else if (BuiltInA == BuiltIn::kGsVertexCountIn) {
    greater = isConstantValue(b, 0);
  }

  if (!less && !greater) {
    return {};
  }

  const bool bResult = Code == OpCode::kINe || (less ? bIsLess : bIsGreater);
  return ctx.replace(op, ctx.builder().makeConstant(bResult));
}

auto resolveIntSign(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  switch (op.getOpCode()) {
    case OpCode::kIEq:
    case OpCode::kINe        : return resolveSignCompare(ctx, op);

    case OpCode::kIAdd       :
    case OpCode::kISub       :
    case OpCode::kIMul       : return resolveSignBinary(ctx, op, true);

    case OpCode::kIAnd       :
    case OpCode::kIOr        :
    case OpCode::kIXor       : return resolveSignBinary(ctx, op, false);

    case OpCode::kINot       :
    case OpCode::kIBitReverse: return resolveSignUnary(ctx, op);

    case OpCode::kIBitCount  :
    case OpCode::kIFindLsb   : return resolveSignConsume(ctx, op);

    case OpCode::kIShl       : return resolveSignShift(ctx, op);

    default                  : return {};
  }
}

auto vectorizeF32ToF16(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const OpCode Code = op.getOpCode();

  if (!op.getType().isScalarType()
      || (Code != OpCode::kIAdd && Code != OpCode::kIOr && Code != OpCode::kIBitInsert)) {
    return {};
  }

  PackedWords words = getPackedWords(ctx, op);

  if (!words.lo || !words.hi) {
    return {};
  }

  // Some games are a little bit special and apply masking to the intermediate results before
  // merging
  const SsaDef NoMask = ctx.builder().makeConstant(kNoMask);
  const SsaDef MaskLo = stripMask(ctx, words.lo);
  const SsaDef MaskHi = stripMask(ctx, words.hi);

  // Ensure that both operands are actually valid in this context
  const Op& lo        = ctx.getOp(words.lo);
  const Op& hi        = ctx.getOp(words.hi);

  if (lo.getOpCode()
      != OpCode::kConvertF32toPackedF16
      || hi.getOpCode()
      != OpCode::kConvertF32toPackedF16) {
    return {};
  }

  const Op&  argLo      = ctx.operand(lo, 0U);
  const Op&  argHi      = ctx.operand(hi, 0U);
  const Type VectorType = argLo.getType();

  // Statically prove that the low part is actually a 16-bit result
  if (VectorType
      != argHi.getType()
      || argLo.getOpCode()
      != OpCode::kCompositeConstruct
      || !isConstantValue(ctx.operand(argLo, 1U), 0U)) {
    return {};
  }

  // Build input vector and perform conversion
  const Type   ComponentType = VectorType.getSubType(0U);
  const SsaDef Zero          = ctx.builder().makeConstant(0U);
  const SsaDef ValueLo =
    ctx.insert(op, Op::makeCompositeExtract(ComponentType, argLo.getDef(), Zero));
  const SsaDef ValueHi =
    ctx.insert(op, Op::makeCompositeExtract(ComponentType, argHi.getDef(), Zero));
  const SsaDef Vector   = ctx.insert(op, Op::makeCompositeConstruct(VectorType, ValueLo, ValueHi));
  const SsaDef Result   = ctx.insert(op, Op::makeConvertF32toPackedF16(op.getType(), Vector));

  // Build and apply mask, constant-fold later if possible
  const SsaDef WordBits = ctx.builder().makeConstant(kWordBits);
  const SsaDef Mask     = ctx.insert(
    op,
    Op::makeIBitInsert(
      op.getType(), MaskLo ? MaskLo : NoMask, MaskHi ? MaskHi : NoMask, WordBits, WordBits));

  return ctx.rewrite(op, makeOp(OpCode::kIAnd, op.getType(), op.getFlags(), Result, Mask), ValueLo);
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
