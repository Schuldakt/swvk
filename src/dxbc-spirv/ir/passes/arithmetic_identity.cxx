/// @file arithmetic_identity.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Simplifies arithmetic instructions based on how their operands are computed
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>
#include <dxbc-spirv/ir/passes/lower_consume.hxx>
#include <dxbc-spirv/ir/utils.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// Literals for operands that consist of two 16-bit values
constexpr uint32t kLowWordMask = 0xFFFFU;
constexpr uint32t kWordBits    = 16U;

auto              isAny(OpCode opCode, OpCode a, OpCode b) -> bool {
  return opCode == a || opCode == b;
}

/// @returns Whether an instruction uses the same two values as another one, in any order
auto hasSameFactors(const Op& a, const Op& b) -> bool {
  return (a.getOperand(0U) == b.getOperand(0U) && a.getOperand(1U) == b.getOperand(1U))
         || (a.getOperand(0U) == b.getOperand(1U) && a.getOperand(1U) == b.getOperand(0U));
}

auto resolveAbs(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&    a      = ctx.operand(op, 0U);
  const bool   bFloat = op.getOpCode() == OpCode::kFAbs;
  const OpCode NegOp  = bFloat ? OpCode::kFNeg : OpCode::kINeg;

  // |a * a| -> a * a
  if (bFloat
      && isAny(a.getOpCode(), OpCode::kFMul, OpCode::kFDot)
      && a.getOperand(0U)
      == a.getOperand(1U)) {
    return ctx.replace(op, a.getDef());
  }

  // |(|a|)| -> |a|
  if (a.getOpCode() == op.getOpCode()) {
    return ctx.replace(op, a.getDef());
  }

  // |-a| -> |a|
  if (a.getOpCode() == NegOp) {
    return ctx.rewrite(
      op, makeOp(op.getOpCode(), op.getType(), op.getFlags(), a.getOperand(0U).as<SsaDef>()));
  }

  return {};
}

auto resolveNeg(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);

  // -(-a) -> a
  if (a.getOpCode() == op.getOpCode()) {
    return ctx.replace(op, a.getOperand(0U).as<SsaDef>());
  }

  // -(a - b) -> b - a
  if (a.getOpCode()
      == OpCode::kISub
      || (a.getOpCode() == OpCode::kFSub && ctx.hasFpFlag(a, OpFlag::kNoSz))) {
    return ctx.rewrite(op,
                       makeOp(a.getOpCode(),
                              op.getType(),
                              op.getFlags() | a.getFlags(),
                              a.getOperand(1U).as<SsaDef>(),
                              a.getOperand(0U).as<SsaDef>()));
  }

  return {};
}

auto resolveRcp(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);

  if (ctx.isPrecise(op) || ctx.isPrecise(a)) {
    return {};
  }

  const auto Inner = a.getOperand(0U).as<SsaDef>();

  // rcp(rcp(a)) -> a. This pattern commonly occurs with SV_Position.w reads in fragment shaders.
  if (a.getOpCode() == OpCode::kFRcp) {
    return ctx.replace(op, Inner);
  }

  if (!ctx.isOnlyUse(a, op) && !op.getFlags().test(OpFlag::kInvariant)) {
    return {};
  }

  // rcp(rsq(a)) -> sqrt(a)
  if (a.getOpCode() == OpCode::kFRsq) {
    return ctx.rewrite(op, makeOp(OpCode::kFSqrt, op.getType(), op.getFlags(), Inner));
  }

  // rcp(sqrt(a)) -> rsq(a)
  if (a.getOpCode() == OpCode::kFSqrt) {
    return ctx.rewrite(op, makeOp(OpCode::kFRsq, op.getType(), op.getFlags(), Inner));
  }

  return {};
}

/// @returns Whether a constant has no component that is zero, denormal, infinite or NaN
auto isNormalConstant(const Op& op) -> bool {
  if (!op.isConstant()) {
    return false;
  }

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    if (!dakt::isnormal(getConstantAsFloat(op, i))) {
      return false;
    }
  }

  return true;
}

/// @brief Turns legacy multiplications into regular ones if there cannot be a difference
auto resolveMulLegacy(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (op.getOperand(0U) != op.getOperand(1U) && !isNormalConstant(ctx.operand(op, 1U))) {
    return {};
  }

  Op newOp = op;
  newOp.setOpCode(op.getOpCode() == OpCode::kFMadLegacy ? OpCode::kFMad : OpCode::kFMul);
  return ctx.rewrite(op, dakt::move(newOp));
}

/// @brief Simplifies multiplications by 0, 1 and -1
auto resolveMulConstant(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a  = ctx.operand(op, 0U);
  const Op& b  = ctx.operand(op, 1U);

  // Null if this is not a multiply-add
  const auto C = op.getOperand(2U).as<SsaDef>();

  if (ctx.isPrecise(op) || !b.isConstant() || !op.getType().getBaseType(0U).isScalar()) {
    return {};
  }

  // a * 0 -> 0
  // a * 0 + c -> c
  if (isFloatZero(b)) {
    return ctx.replace(op, C ? C : ctx.builder().makeConstantZero(op.getType()));
  }

  // a * 1 -> a
  // a * 1 + c -> a + c
  if (isConstantValue(b, 1.0)) {
    return C ? ctx.rewrite(op, makeOp(OpCode::kFAdd, op.getType(), op.getFlags(), a.getDef(), C))
             : ctx.replace(op, a.getDef());
  }

  // a * -1 -> -a
  // a * -1 + c -> c - a
  if (isConstantValue(b, -1.0)) {
    return ctx.rewrite(op,
                       C ? makeOp(OpCode::kFSub, op.getType(), op.getFlags(), C, a.getDef())
                         : makeOp(OpCode::kFNeg, op.getType(), a.getFlags(), a.getDef()));
  }

  return {};
}

auto resolveMad(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& c = ctx.operand(op, 2U);

  if (ctx.isPrecise(op)) {
    return {};
  }

  const bool   bNoSz = ctx.hasFpFlag(op, OpFlag::kNoSz);
  const OpCode MulOp = op.getOpCode() == OpCode::kFMadLegacy ? OpCode::kFMulLegacy : OpCode::kFMul;

  // mad(a, b, 0) -> a * b
  if (isConstantValue(c, -0.0) || (isConstantValue(c, 0.0) && bNoSz)) {
    return ctx.rewrite(op,
                       makeOp(MulOp,
                              op.getType(),
                              op.getFlags(),
                              op.getOperand(0U).as<SsaDef>(),
                              op.getOperand(1U).as<SsaDef>()));
  }

  // mad(a, b, -fract(a * b)) -> floor(a * b)
  if (c.getOpCode() != OpCode::kFNeg || !bNoSz || ctx.isPrecise(c)) {
    return {};
  }

  const Op& fract = ctx.operand(c, 0U);

  if (fract.getOpCode() != OpCode::kFFract) {
    return {};
  }

  const Op& mul = ctx.operand(fract, 0U);

  if (mul.getOpCode() != MulOp || ctx.isPrecise(mul) || !hasSameFactors(op, mul)) {
    return {};
  }

  return ctx.rewrite(
    op,
    Op::makeFRound(op.getType(), mul.getDef(), RoundMode::kNegativeInf).setFlags(op.getFlags()));
}

auto resolveMul(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (isAny(op.getOpCode(), OpCode::kFMulLegacy, OpCode::kFMadLegacy)) {
    if (const auto Next = resolveMulLegacy(ctx, op)) {
      return Next;
    }
  }

  if (const auto Next = resolveMulConstant(ctx, op)) {
    return Next;
  }

  return isAny(op.getOpCode(), OpCode::kFMad, OpCode::kFMadLegacy) ? resolveMad(ctx, op)
                                                                   : ArithmeticProgress();
}

auto resolveDiv(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&  a = ctx.operand(op, 0U);
  const auto B = op.getOperand(1U).as<SsaDef>();

  if (ctx.isPrecise(op)) {
    return {};
  }

  // 1 / a -> rcp(a)
  if (isConstantValue(a, 1.0)) {
    return ctx.rewrite(op, makeOp(OpCode::kFRcp, op.getType(), op.getFlags(), B));
  }

  // -1 / a -> -rcp(a)
  if (isConstantValue(a, -1.0)) {
    const SsaDef Rcp = ctx.insert(op, makeOp(OpCode::kFRcp, op.getType(), op.getFlags(), B));
    return ctx.rewrite(op, makeOp(OpCode::kFNeg, op.getType(), op.getFlags(), Rcp));
  }

  return {};
}

auto resolveDot(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const OpCode Code    = op.getOpCode();
  const bool   bDotAdd = isAny(Code, OpCode::kFDotAdd, OpCode::kFDotAddLegacy);

  const auto   A       = op.getOperand(0U).as<SsaDef>();
  const auto   B       = op.getOperand(1U).as<SsaDef>();

  // While the dot product's execution itself is precise, optimize the addition away if the
  // accumulator is zero, unless the entire instruction is precise or cares about signed zero.
  if (bDotAdd
      && !ctx.isPrecise(op)
      && ctx.hasFpFlag(op, OpFlag::kNoSz)
      && isConstantValue(ctx.operand(op, 2U), 0.0)) {
    const OpCode DotOp = Code == OpCode::kFDotAdd ? OpCode::kFDot : OpCode::kFDotLegacy;
    return ctx.rewrite(op, makeOp(DotOp, op.getType(), op.getFlags(), A, B));
  }

  // Replace with non-legacy dot if operands are the same since we're just squaring numbers at that
  // point
  if (Code != OpCode::kFDotAdd && A == B) {
    Op newOp = op;
    newOp.setOpCode(bDotAdd ? OpCode::kFDotAdd : OpCode::kFDot);
    return ctx.rewrite(op, dakt::move(newOp));
  }

  return {};
}

/// @brief Eliminates umin if the other operand cannot be larger than the constant
auto resolveUMin(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  if (!b.isConstant() || !op.getType().isScalarType()) {
    return {};
  }

  const auto Limit = b.getOperand(0U).as<uint64t>();

  // umin(a & b, c) -> a & b if b <= c
  if (a.getOpCode() == OpCode::kIAnd) {
    const Op& mask = ctx.operand(a, 1U);

    if (mask.isConstant() && mask.getOperand(0U).as<uint64t>() <= Limit) {
      return ctx.replace(op, a.getDef());
    }
  }

  // umin(bfe(b, o, cnt), c) -> bfe(b, o, cnt) if (1 << cnt) - 1 <= c
  if (a.getOpCode() == OpCode::kUBitExtract) {
    const Op& count = ctx.operand(a, 2U);

    if (count.isConstant() && getBitFieldSize(count) - 1U <= Limit) {
      return ctx.replace(op, a.getDef());
    }
  }

  return {};
}

/// @brief Simplifies min and max of a value and its negation
auto resolveMinMaxNeg(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const bool   bFloat = isAny(op.getOpCode(), OpCode::kFMin, OpCode::kFMax);
  const bool   bMax   = isAny(op.getOpCode(), OpCode::kFMax, OpCode::kSMax);
  const OpCode NegOp  = bFloat ? OpCode::kFNeg : OpCode::kINeg;
  const OpCode AbsOp  = bFloat ? OpCode::kFAbs : OpCode::kIAbs;

  const Op&    a      = ctx.operand(op, 0U);
  const Op&    b      = ctx.operand(op, 1U);

  const bool   bNegA  = a.getOpCode() == NegOp;

  if (bNegA
      == (b.getOpCode() == NegOp)
      || (bNegA ? a : b).getOperand(0U)
      != Operand((bNegA ? b : a).getDef())) {
    return {};
  }

  Op absOp = makeOp(AbsOp, op.getType(), op.getFlags(), (bNegA ? b : a).getDef());

  // max(-a, a) -> |a|
  if (bMax) {
    return ctx.rewrite(op, dakt::move(absOp));
  }

  // min(-a, a) -> -|a|
  const SsaDef Abs = ctx.insert(op, dakt::move(absOp));
  return ctx.rewrite(op, makeOp(NegOp, op.getType(), op.getFlags(), Abs), Abs);
}

auto resolveMinMax(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (op.getOpCode() == OpCode::kUMin) {
    if (const auto Next = resolveUMin(ctx, op)) {
      return Next;
    }
  }

  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  // min(a, a) -> a
  // max(a, a) -> a
  if (a.getDef() == b.getDef()) {
    return ctx.replace(op, a.getDef());
  }

  if (!isAny(op.getOpCode(), OpCode::kUMin, OpCode::kUMax)) {
    if (const auto Next = resolveMinMaxNeg(ctx, op)) {
      return Next;
    }
  }

  // min(a, min(a, b)) -> min(a, b)
  // max(a, max(a, b)) -> max(a, b)
  const bool bNestedA = a.getOpCode() == op.getOpCode();

  if (!bNestedA && b.getOpCode() != op.getOpCode()) {
    return {};
  }

  const Op&     nested = bNestedA ? a : b;
  const Operand Other((bNestedA ? b : a).getDef());

  if (Other == nested.getOperand(0U) || Other == nested.getOperand(1U)) {
    return ctx.replace(op, nested.getDef());
  }

  return {};
}

/// @brief Merges constants in a subtraction from a constant
auto resolveSubFromConstant(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  if (!a.isConstant() || !isAny(b.getOpCode(), OpCode::kIAdd, OpCode::kISub)) {
    return {};
  }

  const bool bAdd = b.getOpCode() == OpCode::kIAdd;
  const Op&  b0   = ctx.operand(b, 0U);
  const Op&  b1   = ctx.operand(b, 1U);

  // c0 - (c1 + a) -> (c0 - c1) - a
  // c0 - (c1 - a) -> (c0 - c1) + a
  if (b0.isConstant()) {
    const SsaDef Constant = ctx.insert(op, Op::makeISub(op.getType(), a.getDef(), b0.getDef()));

    return ctx.rewrite(op,
                       bAdd ? Op::makeISub(op.getType(), Constant, b1.getDef())
                            : Op::makeIAdd(op.getType(), Constant, b1.getDef()),
                       Constant);
  }

  // c0 - (a + c1) -> (c0 - c1) - a
  // c0 - (a - c1) -> (c0 + c1) - a
  if (b1.isConstant()) {
    const SsaDef Constant = ctx.insert(op,
                                       bAdd ? Op::makeISub(op.getType(), a.getDef(), b1.getDef())
                                            : Op::makeIAdd(op.getType(), a.getDef(), b1.getDef()));

    return ctx.rewrite(op, Op::makeISub(op.getType(), Constant, b0.getDef()), Constant);
  }

  return {};
}

/// @brief Merges constants in an addition or subtraction of a constant
auto resolveAddConstant(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  if (!b.isConstant() || !isAny(a.getOpCode(), OpCode::kIAdd, OpCode::kISub)) {
    return {};
  }

  const Op& a0 = ctx.operand(a, 0U);
  const Op& a1 = ctx.operand(a, 1U);

  if (!a1.isConstant()) {
    return {};
  }

  // (a + const) + b -> a + (const + b)
  // (a + const) - b -> a + (const - b)
  // (a - const) + b -> a - (const - b)
  // (a - const) - b -> a - (const + b)
  const SsaDef Constant = ctx.insert(op,
                                     a.getOpCode() == op.getOpCode()
                                       ? Op::makeIAdd(op.getType(), a1.getDef(), b.getDef())
                                       : Op::makeISub(op.getType(), a1.getDef(), b.getDef()));

  return ctx.rewrite(op,
                     a.getOpCode() == OpCode::kISub
                       ? Op::makeISub(op.getType(), a0.getDef(), Constant)
                       : Op::makeIAdd(op.getType(), a0.getDef(), Constant),
                     Constant);
}

/// @brief Properties of an addition or subtraction of integers or floats
struct AddOp {
    bool isSub       = false;
    /// The addition for a subtraction, and the other way round
    OpCode inverseOp = OpCode::kUnknown;
    OpCode negOp     = OpCode::kUnknown;
};

auto getAddOp(OpCode opCode) -> AddOp {
  switch (opCode) {
    case OpCode::kIAdd: return {.isSub = false, .inverseOp = OpCode::kISub, .negOp = OpCode::kINeg};
    case OpCode::kISub: return {.isSub = true, .inverseOp = OpCode::kIAdd, .negOp = OpCode::kINeg};
    case OpCode::kFAdd: return {.isSub = false, .inverseOp = OpCode::kFSub, .negOp = OpCode::kFNeg};
    case OpCode::kFSub: return {.isSub = true, .inverseOp = OpCode::kFAdd, .negOp = OpCode::kFNeg};
    default           : break;
  }

  assert(false);
  return {};
}

auto resolveAddNeg(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const AddOp Add = getAddOp(op.getOpCode());
  const Op&   a   = ctx.operand(op, 0U);
  const Op&   b   = ctx.operand(op, 1U);

  // a + (-b) -> a - b
  // a - (-b) -> a + b
  if (b.getOpCode() == Add.negOp) {
    return ctx.rewrite(
      op,
      makeOp(
        Add.inverseOp, op.getType(), op.getFlags(), a.getDef(), b.getOperand(0U).as<SsaDef>()));
  }

  if (a.getOpCode() != Add.negOp) {
    return {};
  }

  Op inverseOp =
    makeOp(Add.inverseOp, op.getType(), op.getFlags(), b.getDef(), a.getOperand(0U).as<SsaDef>());

  // -a + b -> b - a
  if (!Add.isSub) {
    return ctx.rewrite(op, dakt::move(inverseOp));
  }

  // -a - b -> -(b + a)
  const SsaDef Inverse = ctx.insert(op, dakt::move(inverseOp));
  return ctx.rewrite(op, makeOp(Add.negOp, op.getType(), op.getFlags(), Inverse), Inverse);
}

/// @brief A constant operand of an addition or subtraction
struct AddConstant {
    /// Whether any component is negative or positive, not counting those that have no effect
    bool isNegative = false;
    bool isPositive = false;
    /// The constant with the opposite sign
    Op negated;
};

void addIntComponent(AddConstant& result, const Op& constant, uint32t index) {
  const ScalarType ComponentType = scalarTypeOf(constant);
  const int64t     Value         = getConstantAsSint(constant, index);
  const Operand    Positive      = makeLiteral(ComponentType, Value);
  const Operand    Negative      = makeLiteral(ComponentType, 0U - static_cast<uint64t>(Value));

  result.negated.addOperand(Negative);

  // Negating the minimum representable value results in a negative number again, ensure that we
  // ignore that case.
  result.isNegative = result.isNegative || Value < 0;
  result.isPositive = result.isPositive || Value > 0 || (Value != 0 && Negative == Positive);
}

/// @param isSub Whether the constant is subtracted
/// @param noSz Whether the sign of a zero result does not matter
void addFloatComponent(
  AddConstant& result, const Op& constant, uint32t index, bool isSub, bool noSz) {
  const uint64t SignBit = uint64t{1U} << (bitWidth(scalarTypeOf(constant)) - 1U);
  const auto    Bits    = constant.getOperand(index).as<uint64t>();

  result.negated.addOperand(Bits ^ SignBit);

  // Adding -0 or subtracting +0 has no effect. If we don't care about signed zeroes anyway, the
  // sign of the constant does not matter.
  uint64t addend = isSub ? Bits : Bits ^ SignBit;

  if (noSz) {
    addend &= ~SignBit;
  }

  if (addend != 0U) {
    result.isNegative = result.isNegative || (Bits & SignBit) != 0U;
    result.isPositive = result.isPositive || (Bits & SignBit) == 0U;
  }
}

auto resolveAddSign(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const AddOp Add = getAddOp(op.getOpCode());
  const Op&   a   = ctx.operand(op, 0U);
  const Op&   b   = ctx.operand(op, 1U);

  if (!b.isConstant()) {
    return {};
  }

  AddConstant constant;
  constant.negated = Op(OpCode::kConstant, b.getType());

  for (uint32t i = 0U; i < b.getOperandCount(); i++) {
    if (b.getType().getBaseType(0U).isIntType()) {
      addIntComponent(constant, b, i);
    } else {
      addFloatComponent(constant, b, i, Add.isSub, ctx.hasFpFlag(op, OpFlag::kNoSz));
    }
  }

  if (constant.isPositive) {
    return {};
  }

  // a + 0 -> a
  if (!constant.isNegative) {
    return ctx.replace(op, a.getDef());
  }

  // a + -constant -> a - constant
  // a - -constant -> a + constant
  const SsaDef Negated = ctx.builder().add(dakt::move(constant.negated));
  return ctx.rewrite(op, makeOp(Add.inverseOp, op.getType(), op.getFlags(), a.getDef(), Negated));
}

/// @brief Finds floor() and ceil() that are computed with fract()
auto resolveAddFract(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&  a       = ctx.operand(op, 0U);
  const Op&  b       = ctx.operand(op, 1U);

  const bool bFractA = a.getOpCode() == OpCode::kFFract;

  if (!bFractA && b.getOpCode() != OpCode::kFFract) {
    return {};
  }

  const OpFlags FlagsA   = ctx.getFpFlags(a);
  const OpFlags FlagsB   = ctx.getFpFlags(b);
  const OpFlags Flags    = ctx.getFpFlags(op);

  const bool    bPrecise = (Flags | FlagsA | FlagsB).test(OpFlag::kPrecise);
  const bool    bNoInfSz = (FlagsA & FlagsB).test(OpFlag::kNoInf) && Flags.test(OpFlag::kNoSz);

  if (bPrecise && !bNoInfSz) {
    return {};
  }

  // a + fract(-a) -> ceil(a)
  if (op.getOpCode() == OpCode::kFAdd) {
    const Op& base  = bFractA ? b : a;
    const Op& inner = ctx.operand(bFractA ? a : b, 0U);

    if (inner.getOpCode() != OpCode::kFNeg || inner.getOperand(0U) != Operand(base.getDef())) {
      return {};
    }

    return ctx.rewrite(
      op,
      Op::makeFRound(op.getType(), base.getDef(), RoundMode::kPositiveInf).setFlags(op.getFlags()));
  }

  const bool bSubtractsA = bFractA && a.getOperand(0U) == Operand(b.getDef());
  const bool bSubtractsFract =
    b.getOpCode() == OpCode::kFFract && b.getOperand(0U) == Operand(a.getDef());

  if (!bSubtractsA && !bSubtractsFract) {
    return {};
  }

  // The first operand decides which one is the original number
  Op floorOp =
    Op::makeFRound(op.getType(), bFractA ? b.getDef() : a.getDef(), RoundMode::kNegativeInf);
  floorOp.setFlags(op.getFlags());

  // a - fract(a) -> floor(a)
  if (!bFractA) {
    return ctx.rewrite(op, dakt::move(floorOp));
  }

  // fract(a) - a -> -floor(a)
  const SsaDef Floor = ctx.insert(op, dakt::move(floorOp));
  return ctx.rewrite(op, makeOp(OpCode::kFNeg, op.getType(), op.getFlags(), Floor));
}

auto resolveAdd(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (op.getOpCode() == OpCode::kISub) {
    if (const auto Next = resolveSubFromConstant(ctx, op)) {
      return Next;
    }
  }

  const bool bFloat = isAny(op.getOpCode(), OpCode::kFAdd, OpCode::kFSub);

  if (!bFloat) {
    if (const auto Next = resolveAddConstant(ctx, op)) {
      return Next;
    }
  }

  if (const auto Next = resolveAddNeg(ctx, op)) {
    return Next;
  }

  if (const auto Next = resolveAddSign(ctx, op)) {
    return Next;
  }

  return bFloat ? resolveAddFract(ctx, op) : ArithmeticProgress();
}

auto resolveRound(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);

  // round(round(a, mode0), mode1) -> round(a, mode0)
  // round(itof(a, mode0), mode1) -> itof(a, mode0)
  // Rounding a known integer value does nothing.
  return isAny(a.getOpCode(), OpCode::kFRound, OpCode::kConvertItoF) ? ctx.replace(op, a.getDef())
                                                                     : ArithmeticProgress();
}

auto resolveConvertFtoI(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);

  // Integer conversion rounds toward zero, so remove any redundant trunc() if it is only used in
  // the conversion.
  if (a.getOpCode()
      != OpCode::kFRound
      || a.getOperand(1U).as<RoundMode>()
      != RoundMode::kZero
      || !ctx.isOnlyUse(a, op)) {
    return {};
  }

  return ctx.rewrite(
    op, makeOp(OpCode::kConvertFtoI, op.getType(), op.getFlags(), a.getOperand(0U).as<SsaDef>()));
}

auto resolveBitwiseIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&  a        = ctx.operand(op, 0U);
  const Op&  b        = ctx.operand(op, 1U);
  const bool bZero    = isConstantValue(b, 0);
  const bool bAllOnes = isConstantValue(b, -1);

  if (!bZero && !bAllOnes) {
    return {};
  }

  // a ^ -1 -> ~a
  if (op.getOpCode() == OpCode::kIXor && bAllOnes) {
    return ctx.rewrite(op, Op::makeINot(op.getType(), a.getDef()));
  }

  // a & 0 -> 0
  // a | -1 -> -1
  const bool bConstant = op.getOpCode() == OpCode::kIAnd ? bZero : bAllOnes;

  // a & -1 -> a
  // a | 0 -> a
  // a ^ 0 -> a
  return ctx.replace(op, bConstant ? b.getDef() : a.getDef());
}

auto resolveIntIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);

  // ~(~a) -> a
  if (op.getOpCode() == OpCode::kINot) {
    return a.getOpCode() == OpCode::kINot ? ctx.replace(op, a.getOperand(0U).as<SsaDef>())
                                          : ArithmeticProgress();
  }

  const Op&  b     = ctx.operand(op, 1U);
  const bool bZero = isConstantValue(b, 0);
  const bool bOne  = isConstantValue(b, 1);

  switch (op.getOpCode()) {
    // a * 1 -> a
    // a / 1 -> a
    case OpCode::kIMul:
    case OpCode::kUDiv: return bOne ? ctx.replace(op, a.getDef()) : ArithmeticProgress();

    // a % 1 -> 0
    case OpCode::kUMod:
      return bOne ? ctx.replace(op, ctx.builder().makeConstantZero(op.getType()))
                  : ArithmeticProgress();

    // a << 0 -> a
    case OpCode::kIShl:
    case OpCode::kSShr:
    case OpCode::kUShr: return bZero ? ctx.replace(op, a.getDef()) : ArithmeticProgress();

    default           : return {};
  }
}

auto usesAreAllCasts(const ArithmeticContext& ctx, const Op& op) -> bool {
  return dakt::ranges::all_of(ctx.builder().getUses(op.getDef()), [](const Op& use) -> bool {
    return use.getOpCode() == OpCode::kCast;
  });
}

/// @returns Whether a cast of the instruction can be folded into it, or into its operands
auto isBitPreservingOp(const Op& op) -> bool {
  switch (op.getOpCode()) {
    case OpCode::kConstant:
    case OpCode::kUndef:
    case OpCode::kCast:
    case OpCode::kSelect:
    case OpCode::kPhi     : return true;
    default               : return false;
  }
}

/// @brief Casts the operands of a select instead of the result
auto resolveCastOfSelect(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& select  = ctx.operand(op, 0U);
  const Op& trueOp  = ctx.operand(select, 1U);
  const Op& falseOp = ctx.operand(select, 2U);

  // Don't fold if there are non-cast uses already since we'd just duplicate the instruction for no
  // good reason. Also only fold if there is something to gain, i.e. if any operand is another cast,
  // constant, or select that can be handled recursively.
  if (!usesAreAllCasts(ctx, select)
      || (!isBitPreservingOp(trueOp) && !isBitPreservingOp(falseOp))) {
    return {};
  }

  // Override the *old* select instruction as one using the new type. This is safe because we know
  // all uses are casts, and we can eliminate any casts that became redundant later.
  const SsaDef True  = ctx.insert(select, Op::makeCast(op.getType(), trueOp.getDef()));
  const SsaDef False = ctx.insert(select, Op::makeCast(op.getType(), falseOp.getDef()));

  return ctx.rewrite(select,
                     makeOp(OpCode::kSelect,
                            op.getType(),
                            select.getFlags(),
                            select.getOperand(0U).as<SsaDef>(),
                            True,
                            False),
                     True);
}

/// @brief Casts the operands of a phi instead of the result, if all of them are bit-preserving
///
/// Only folds into blocks that were already visited to avoid feedback loops.
auto resolveCastOfPhi(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& phi     = ctx.operand(op, 0U);
  bool      canFold = usesAreAllCasts(ctx, phi);

  forEachPhiOperand(phi, [&ctx, &canFold](SsaDef block, SsaDef value) -> void {
    canFold = canFold && isBitPreservingOp(ctx.getOp(value)) && ctx.isVisited(block);
  });

  if (!canFold) {
    return {};
  }

  Op newPhi(OpCode::kPhi, op.getType());

  forEachPhiOperand(phi, [&ctx, &op, &newPhi](SsaDef block, SsaDef value) -> void {
    SsaDef terminator = block;

    while (!isBlockTerminator(ctx.getOp(terminator).getOpCode())) {
      terminator = ctx.builder().getNext(terminator);
    }

    newPhi.addPhi(block, ctx.builder().addBefore(terminator, Op::makeCast(op.getType(), value)));
  });

  ctx.builder().rewriteOp(phi.getDef(), dakt::move(newPhi));
  return op.getDef();
}

auto resolveCast(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const auto [bStatus, Next] = LowerConsumePass(ctx.builder()).resolveCastChain(op.getDef());

  if (bStatus) {
    return Next;
  }

  // Skip any further processing if there are any casts using this cast, resolve those first.
  if (dakt::ranges::any_of(ctx.builder().getUses(op.getDef()), [](const Op& use) -> bool {
        return use.getOpCode() == OpCode::kCast;
      })) {
    return {};
  }

  switch (ctx.operand(op, 0U).getOpCode()) {
    case OpCode::kSelect: return resolveCastOfSelect(ctx, op);
    case OpCode::kPhi   : return resolveCastOfPhi(ctx, op);
    default             : return {};
  }
}

/// @brief Moves the extraction of 16 bits from before a conversion to after it
auto resolveF16ToF32(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a          = ctx.operand(op, 0U);

  bool      extractsLo = false;
  bool      extractsHi = false;

  if (a.getOpCode() == OpCode::kIAnd) {
    extractsLo = isConstantValue(ctx.operand(a, 1U), kLowWordMask);
  } else if (a.getOpCode() == OpCode::kUShr) {
    extractsHi = isConstantValue(ctx.operand(a, 1U), kWordBits);
  } else if (a.getOpCode()
             == OpCode::kUBitExtract
             && isConstantValue(ctx.operand(a, 2U), kWordBits)) {
    extractsLo = isConstantValue(ctx.operand(a, 1U), 0U);
    extractsHi = isConstantValue(ctx.operand(a, 1U), kWordBits);
  }

  if (!extractsLo && !extractsHi) {
    return {};
  }

  // f16tof32(iand(x, 0xffff)) -> vec2(f16tof32(x).x, 0)
  // f16tof32(ubfe(x, 0, 16)) -> vec2(f16tof32(x).x, 0)
  // f16tof32(ushr(x, 16)) -> vec2(f16tof32(x).y, 0)
  // f16tof32(ubfe(x, 16, 16)) -> vec2(f16tof32(x).y, 0)
  const SsaDef Conversion = ctx.insert(
    op, makeOp(op.getOpCode(), op.getType(), op.getFlags(), a.getOperand(0U).as<SsaDef>()));
  const Type   ComponentType = op.getType().getSubType(0U);
  const SsaDef Index         = ctx.builder().makeConstant(extractsHi ? 1U : 0U);
  const SsaDef Component =
    ctx.insert(op, Op::makeCompositeExtract(ComponentType, Conversion, Index));
  const SsaDef Zero = ctx.builder().makeConstantZero(ComponentType);

  return ctx.rewrite(op, Op::makeCompositeConstruct(op.getType(), Component, Zero));
}

/// @brief Eliminates round-trips and conversions that involve a larger type in between
///
/// Keeps smaller conversions since those should still quantize and affect the result.
auto resolveConvertFtoF(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);

  if (a.getOpCode() == OpCode::kConvertFtoF) {
    const Op& src = ctx.operand(a, 0U);

    if (a.getType().byteSize() <= op.getType().byteSize()) {
      return {};
    }

    return src.getType() == op.getType()
             ? ctx.replace(op, src.getDef())
             : ctx.rewrite(op,
                           makeOp(OpCode::kConvertFtoF, op.getType(), op.getFlags(), src.getDef()));
  }

  if (a.getOpCode() != OpCode::kCompositeExtract) {
    return {};
  }

  // Similarly, eliminate useless round-trips involving f16tof32
  const Op& src = ctx.operand(a, 0U);

  if (src.getOpCode()
      != OpCode::kConvertPackedF16toF32
      || src.getType()
      != BasicType(ScalarType::kF32, 2U)
      || op.getType()
      != ScalarType::kF16) {
    return {};
  }

  const auto   Index      = a.getOperand(1U).as<SsaDef>();
  const SsaDef Conversion = ctx.insert(
    op, Op::makeConvertPackedF16toF32(Type(ScalarType::kF16, 2U), src.getOperand(0U).as<SsaDef>()));

  return ctx.rewrite(op, Op::makeCompositeExtract(op.getType(), Conversion, Index), Conversion);
}

auto resolveCompositeExtract(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  // Only handle composite constructs that we may generate during passes.
  const Op& composite = ctx.operand(op, 0U);
  const Op& component = ctx.operand(op, 1U);

  if (composite.getOpCode() != OpCode::kCompositeConstruct || !component.getType().isScalarType()) {
    return {};
  }

  const auto Index = static_cast<uint32t>(getConstantAsUint(component, 0U));
  return ctx.replace(op, composite.getOperand(Index).as<SsaDef>());
}

} // namespace

auto resolveArithmeticIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  switch (op.getOpCode()) {
    case OpCode::kFAbs:
    case OpCode::kIAbs         : return resolveAbs(ctx, op);

    case OpCode::kFNeg         :
    case OpCode::kINeg         : return resolveNeg(ctx, op);

    case OpCode::kFRcp         : return resolveRcp(ctx, op);

    case OpCode::kFMul         :
    case OpCode::kFMulLegacy   :
    case OpCode::kFMad         :
    case OpCode::kFMadLegacy   : return resolveMul(ctx, op);

    case OpCode::kFDiv         : return resolveDiv(ctx, op);

    case OpCode::kFDotLegacy   :
    case OpCode::kFDotAdd      :
    case OpCode::kFDotAddLegacy: return resolveDot(ctx, op);

    case OpCode::kFMin         :
    case OpCode::kFMax         :
    case OpCode::kSMin         :
    case OpCode::kSMax         :
    case OpCode::kUMin         :
    case OpCode::kUMax         : return resolveMinMax(ctx, op);

    case OpCode::kFAdd         :
    case OpCode::kFSub         :
    case OpCode::kIAdd         :
    case OpCode::kISub         : return resolveAdd(ctx, op);

    case OpCode::kFRound       : return resolveRound(ctx, op);
    case OpCode::kConvertFtoI  : return resolveConvertFtoI(ctx, op);

    case OpCode::kIAnd         :
    case OpCode::kIOr          :
    case OpCode::kIXor         : return resolveBitwiseIdentity(ctx, op);

    case OpCode::kIMul         :
    case OpCode::kUDiv         :
    case OpCode::kUMod         :
    case OpCode::kINot         :
    case OpCode::kIShl         :
    case OpCode::kSShr         :
    case OpCode::kUShr         : return resolveIntIdentity(ctx, op);

    default                    : return {};
  }
}

auto resolveIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  switch (op.getOpCode()) {
    case OpCode::kCast                 : return resolveCast(ctx, op);

    case OpCode::kFEq                  :
    case OpCode::kFNe                  :
    case OpCode::kFLt                  :
    case OpCode::kFLe                  :
    case OpCode::kFGt                  :
    case OpCode::kFGe                  :
    case OpCode::kFIsNan               :
    case OpCode::kIEq                  :
    case OpCode::kINe                  :
    case OpCode::kSLt                  :
    case OpCode::kSLe                  :
    case OpCode::kSGt                  :
    case OpCode::kSGe                  :
    case OpCode::kULt                  :
    case OpCode::kULe                  :
    case OpCode::kUGt                  :
    case OpCode::kUGe                  : return resolveCompareIdentity(ctx, op);

    case OpCode::kBAnd                 :
    case OpCode::kBOr                  :
    case OpCode::kBEq                  :
    case OpCode::kBNe                  :
    case OpCode::kBNot                 : return resolveBoolIdentity(ctx, op);

    case OpCode::kSelect               : return resolveSelectIdentity(ctx, op);
    case OpCode::kConvertPackedF16toF32: return resolveF16ToF32(ctx, op);
    case OpCode::kConvertFtoF          : return resolveConvertFtoF(ctx, op);
    case OpCode::kCompositeExtract     : return resolveCompositeExtract(ctx, op);

    default                            : return resolveArithmeticIdentity(ctx, op);
  }
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
