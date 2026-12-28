/// @file arithmetic_identity_bool.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Simplifies boolean instructions and comparisons based on their operands
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

auto isEquality(OpCode opCode) -> bool {
  return opCode == OpCode::kIEq || opCode == OpCode::kINe;
}

/// @returns Copy of an instruction with two different operands
auto withOperands(const Op& op, SsaDef a, SsaDef b) -> Op {
  return makeOp(op.getOpCode(), op.getType(), op.getFlags(), a, b);
}

auto replaceWithBool(ArithmeticContext& ctx, const Op& op, bool value) -> ArithmeticProgress {
  return ctx.replace(op, ctx.builder().makeConstant(value));
}

/// @brief Finds a < b || a == b || a > b, which is equivalent to !(isnan(a) || isnan(b))
///
/// b will usually be a constant, so that its part can be constant-folded.
auto resolveIsNanCheck(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const bool bNestedA = ctx.operand(op, 0U).getOpCode() == OpCode::kBOr;
  const bool bNestedB = ctx.operand(op, 1U).getOpCode() == OpCode::kBOr;

  if (bNestedA == bNestedB) {
    return {};
  }

  const Op&         nested   = ctx.operand(op, bNestedA ? 0U : 1U);
  const Op&         first    = ctx.operand(op, bNestedA ? 1U : 0U);
  const Op&         second   = ctx.operand(nested, 0U);
  const Op&         third    = ctx.operand(nested, 1U);

  const dakt::array Codes    = {first.getOpCode(), second.getOpCode(), third.getOpCode()};
  const dakt::array Expected = {OpCode::kFEq, OpCode::kFLt, OpCode::kFGt};

  if (!dakt::ranges::is_permutation(Codes, Expected)) {
    return {};
  }

  for (uint32t i = 0U; i < 2U; i++) {
    if (first.getOperand(i) != second.getOperand(i) || first.getOperand(i) != third.getOperand(i)) {
      return {};
    }
  }

  const auto   A      = first.getOperand(0U).as<SsaDef>();
  const auto   B      = first.getOperand(1U).as<SsaDef>();
  const SsaDef NanA   = ctx.insert(op, Op::makeFIsNan(op.getType(), A));
  const SsaDef NanB   = ctx.insert(op, Op::makeFIsNan(op.getType(), B));
  const SsaDef AnyNan = ctx.insert(op, Op::makeBOr(op.getType(), NanA, NanB));

  return ctx.rewrite(op, Op::makeBNot(op.getType(), AnyNan));
}

auto resolveBoolAndOr(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const bool bAnd = op.getOpCode() == OpCode::kBAnd;
  const Op&  a    = ctx.operand(op, 0U);
  const Op&  b    = ctx.operand(op, 1U);

  // a && a -> a
  // a || a -> a
  if (a.getDef() == b.getDef()) {
    return ctx.replace(op, a.getDef());
  }

  // a && true -> a; a && false -> false
  // a || true -> true; a || false -> a
  if (b.isConstant()) {
    return b.getOperand(0U).as<bool>() == bAnd ? ctx.replace(op, a.getDef())
                                               : replaceWithBool(ctx, op, !bAnd);
  }

  // !a && !b -> !(a || b)
  // !a || !b -> !(a && b)
  if (a.getOpCode() == OpCode::kBNot && b.getOpCode() == OpCode::kBNot) {
    const auto   NotA  = a.getOperand(0U).as<SsaDef>();
    const auto   NotB  = b.getOperand(0U).as<SsaDef>();
    const SsaDef Inner = ctx.insert(
      op, bAnd ? Op::makeBOr(op.getType(), NotA, NotB) : Op::makeBAnd(op.getType(), NotA, NotB));

    return ctx.rewrite(op, Op::makeBNot(op.getType(), Inner));
  }

  return bAnd ? ArithmeticProgress() : resolveIsNanCheck(ctx, op);
}

auto resolveBoolEquality(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const bool   bEqual  = op.getOpCode() == OpCode::kBEq;
  const OpCode Inverse = invertCompare(op.getOpCode());
  const Op&    a       = ctx.operand(op, 0U);
  const Op&    b       = ctx.operand(op, 1U);

  // a == a -> true
  // a != a -> false
  if (a.getDef() == b.getDef()) {
    return replaceWithBool(ctx, op, bEqual);
  }

  // a == true -> a; a == false -> !a
  // a != true -> !a; a != false -> a
  if (b.isConstant()) {
    return b.getOperand(0U).as<bool>() == bEqual
             ? ctx.replace(op, a.getDef())
             : ctx.rewrite(op, Op::makeBNot(op.getType(), a.getDef()));
  }

  // !a == b -> a != b
  // !a != b -> a == b
  if (a.getOpCode() == OpCode::kBNot) {
    return ctx.rewrite(
      op, makeOp(Inverse, op.getType(), OpFlags(), a.getOperand(0U).as<SsaDef>(), b.getDef()));
  }

  // a == !b -> a != b
  // a != !b -> a == b
  if (b.getOpCode() == OpCode::kBNot) {
    return ctx.rewrite(
      op, makeOp(Inverse, op.getType(), OpFlags(), a.getDef(), b.getOperand(0U).as<SsaDef>()));
  }

  return {};
}

/// @returns Whether the result of a comparison depends on the order of its operands even if one of
///          them is NaN, so that it cannot be inverted
auto isOrderedCompare(OpCode opCode) -> bool {
  switch (opCode) {
    case OpCode::kFLt:
    case OpCode::kFLe:
    case OpCode::kFGt:
    case OpCode::kFGe: return true;
    default          : return false;
  }
}

auto resolveBoolNot(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);

  // !!a -> a
  if (a.getOpCode() == OpCode::kBNot) {
    return ctx.replace(op, a.getOperand(0U).as<SsaDef>());
  }

  // Flip comparison operators, except for floating point ones where the operands can be NaN since
  // ordering actually matters.
  const OpCode Inverse = invertCompare(a.getOpCode());

  if (Inverse == OpCode::kUnknown || !ctx.isOnlyUse(a, op)) {
    return {};
  }

  if (isOrderedCompare(Inverse)
      && (!ctx.hasFpFlag(ctx.operand(a, 0U), OpFlag::kNoNan)
          || !ctx.hasFpFlag(ctx.operand(a, 1U), OpFlag::kNoNan))) {
    return {};
  }

  return ctx.rewrite(op,
                     makeOp(Inverse,
                            op.getType(),
                            op.getFlags(),
                            a.getOperand(0U).as<SsaDef>(),
                            a.getOperand(1U).as<SsaDef>()));
}

/// @brief Evaluates comparisons that are commonly used for bound-checking
auto resolveBoundCheck(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  if (op.getOpCode() != OpCode::kULt || !b.isConstant()) {
    return {};
  }

  const auto Bound = b.getOperand(0U).as<uint64t>();

  // and(a, b) < c -> true if b < c
  // min(a, b) < c -> true if b < c
  if (a.getOpCode() == OpCode::kUMin || a.getOpCode() == OpCode::kIAnd) {
    const Op& limit = ctx.operand(a, 1U);

    if (limit.isConstant() && limit.getOperand(0U).as<uint64t>() < Bound) {
      return replaceWithBool(ctx, op, true);
    }
  }

  // bfe(a, b, c) < d -> true if (1 << c) <= d
  if (a.getOpCode() == OpCode::kUBitExtract) {
    const Op& count = ctx.operand(a, 2U);

    if (count.isConstant() && getBitFieldSize(count) <= Bound) {
      return replaceWithBool(ctx, op, true);
    }
  }

  return {};
}

/// @brief Moves constants to one side of an integer comparison
///
/// This would change the behavior on integer overflow for inequalities.
auto resolveCompareSum(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&  a    = ctx.operand(op, 0U);
  const Op&  b    = ctx.operand(op, 1U);
  const bool bAdd = a.getOpCode() == OpCode::kIAdd;

  if (!isEquality(op.getOpCode())
      || !b.isConstant()
      || (!bAdd && a.getOpCode() != OpCode::kISub)
      || !ctx.isOnlyUse(a, op)) {
    return {};
  }

  const Op& a0 = ctx.operand(a, 0U);
  const Op& a1 = ctx.operand(a, 1U);

  // (a + c0) == c1 -> a == c1 - c0
  // (a - c0) == c1 -> a == c1 + c0
  if (a1.isConstant()) {
    const SsaDef Constant = ctx.insert(op,
                                       bAdd ? Op::makeISub(b.getType(), b.getDef(), a1.getDef())
                                            : Op::makeIAdd(b.getType(), b.getDef(), a1.getDef()));
    return ctx.rewrite(op, withOperands(op, a0.getDef(), Constant), Constant);
  }

  // (c0 - a) == c1 -> a == c0 - c1
  if (a0.isConstant() && !bAdd) {
    const SsaDef Constant = ctx.insert(op, Op::makeISub(b.getType(), a0.getDef(), b.getDef()));
    return ctx.rewrite(op, withOperands(op, a1.getDef(), Constant), Constant);
  }

  return {};
}

auto resolveCompareBitIndex(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&    a         = ctx.operand(op, 0U);
  const Op&    b         = ctx.operand(op, 1U);
  const OpCode Code      = a.getOpCode();

  const bool   bUnsigned = Code == OpCode::kUFindMsb || Code == OpCode::kIFindLsb;

  if (!isEquality(op.getOpCode()) || (!bUnsigned && Code != OpCode::kSFindMsb)) {
    return {};
  }

  // ufindmsb(x) == -1 -> x == 0
  if (bUnsigned && isConstantValue(b, -1)) {
    const SsaDef Zero = ctx.builder().makeConstantZero(a.getType());
    return ctx.rewrite(op, withOperands(op, a.getOperand(0U).as<SsaDef>(), Zero));
  }

  // findmsb(x) == 32 -> false. Happens while optimizing findmsb patterns.
  assert(a.getType().isScalarType());

  if (b.isConstant() && getConstantAsSint(b, 0U) >= bitWidth(scalarTypeOf(a))) {
    return replaceWithBool(ctx, op, op.getOpCode() == OpCode::kINe);
  }

  return {};
}

auto resolveCompareIntNeg(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  if (a.getOpCode() != OpCode::kINeg || !b.isConstant()) {
    return {};
  }

  // For inequalities, this is only valid if the type is signed
  if (!a.getType().getBaseType(0U).isSignedIntType() && !isEquality(op.getOpCode())) {
    return {};
  }

  const Op& value = ctx.operand(a, 0U);

  if (ctx.isOnlyUse(value, a)) {
    return {};
  }

  // op(-a, const) -> op(-const, a)
  const SsaDef Constant = ctx.insert(op, Op::makeINeg(b.getType(), b.getDef()));
  return ctx.rewrite(op, withOperands(op, Constant, value.getDef()), Constant);
}

/// Only works for floats since -INT_MIN == INT_MIN.
auto resolveCompareFloatNeg(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&  a     = ctx.operand(op, 0U);
  const Op&  b     = ctx.operand(op, 1U);

  const bool bNegA = a.getOpCode() == OpCode::kFNeg;
  const bool bNegB = b.getOpCode() == OpCode::kFNeg;

  if (!bNegA && !bNegB) {
    return {};
  }

  const SsaDef A = bNegA ? a.getOperand(0U).as<SsaDef>() : a.getDef();
  const SsaDef B = bNegB ? b.getOperand(0U).as<SsaDef>() : b.getDef();

  // op(-a, -b) -> op(b, a)
  if (bNegA && bNegB) {
    return ctx.rewrite(op, withOperands(op, B, A));
  }

  // op(a, -a) -> op(a, 0)
  // op(-a, a) -> op(0, a)
  if (A == B) {
    const SsaDef Zero = ctx.builder().makeConstantZero(a.getType());
    return ctx.rewrite(op, bNegA ? withOperands(op, Zero, A) : withOperands(op, A, Zero));
  }

  // op(-a, const) -> op(-const, a)
  if (bNegA && b.isConstant()) {
    const SsaDef Constant = ctx.insert(op, Op::makeFNeg(b.getType(), b.getDef()));
    return ctx.rewrite(op, withOperands(op, Constant, A));
  }

  return {};
}

/// @brief Splits comparisons of a | b with zero
auto resolveCompareBitOr(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  if (a.getOpCode() != OpCode::kIOr || !isConstantValue(b, 0) || !ctx.isOnlyUse(a, op)) {
    return {};
  }

  const bool bZero    = op.getOpCode() == OpCode::kIEq || op.getOpCode() == OpCode::kULe;
  const bool bNonZero = op.getOpCode() == OpCode::kINe || op.getOpCode() == OpCode::kUGt;

  if (!bZero && !bNonZero) {
    return {};
  }

  // (a | b) == 0 -> a == 0 && b == 0
  // (a | b) != 0 -> a != 0 || b != 0
  const Type   Bool(ScalarType::kBool);
  const OpCode Compare = bZero ? OpCode::kIEq : OpCode::kINe;
  const OpCode Combine = bZero ? OpCode::kBAnd : OpCode::kBOr;

  const auto   A       = a.getOperand(0U).as<SsaDef>();
  const auto   B       = a.getOperand(1U).as<SsaDef>();
  const SsaDef First   = ctx.insert(op, makeOp(Compare, Bool, OpFlags(), A, b.getDef()));
  const SsaDef Second  = ctx.insert(op, makeOp(Compare, Bool, OpFlags(), B, b.getDef()));

  return ctx.rewrite(op, makeOp(Combine, Bool, OpFlags(), First, Second), First);
}

/// @brief Simplifies comparisons of |a| with zero
auto resolveCompareAbs(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  if (a.getOpCode() != OpCode::kFAbs || !isConstantValue(b, 0.0)) {
    return {};
  }

  const Op&  value = ctx.operand(a, 0U);
  const auto Equal = [&](OpCode code, SsaDef other) -> Op {
    return makeOp(code, op.getType(), op.getFlags(), value.getDef(), other);
  };

  switch (op.getOpCode()) {
    // |a| == 0 -> a == 0
    // |a| <= 0 -> a == 0
    case OpCode::kFEq:
    case OpCode::kFLe: return ctx.rewrite(op, Equal(OpCode::kFEq, b.getDef()));

    // |a| != 0 -> a != 0
    case OpCode::kFNe: return ctx.rewrite(op, Equal(OpCode::kFNe, b.getDef()));

    // |a| < 0 -> false
    case OpCode::kFLt: return replaceWithBool(ctx, op, false);

    // |a| >= 0 -> a == a
    case OpCode::kFGe: return ctx.rewrite(op, Equal(OpCode::kFEq, value.getDef()));

    // |a| > 0 is equivalent to a < 0 || a > 0, which in turn is only equivalent to a != 0 if a
    // cannot be NaN.
    case OpCode::kFGt:
      return ctx.hasFpFlag(value, OpFlag::kNoNan) ? ctx.rewrite(op, Equal(OpCode::kFNe, b.getDef()))
                                                  : ArithmeticProgress();

    default: break;
  }

  assert(false);
  return {};
}

/// @brief Evaluates comparisons of a value with itself
auto resolveCompareSame(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const auto A = op.getOperand(0U).as<SsaDef>();

  if (op.getOperand(0U) != op.getOperand(1U)) {
    return {};
  }

  switch (op.getOpCode()) {
    case OpCode::kFEq:
    case OpCode::kFGe:
    case OpCode::kFLe:
      {
        const SsaDef IsNan =
          ctx.insert(op, makeOp(OpCode::kFIsNan, op.getType(), op.getFlags(), A));
        return ctx.rewrite(op, Op::makeBNot(op.getType(), IsNan));
      }

    case OpCode::kFNe:
      return ctx.rewrite(op, makeOp(OpCode::kFIsNan, op.getType(), op.getFlags(), A));

    case OpCode::kIEq:
    case OpCode::kSGe:
    case OpCode::kSLe:
    case OpCode::kUGe:
    case OpCode::kULe: return replaceWithBool(ctx, op, true);

    case OpCode::kFLt:
    case OpCode::kFGt:
    case OpCode::kINe:
    case OpCode::kSLt:
    case OpCode::kSGt:
    case OpCode::kULt:
    case OpCode::kUGt: return replaceWithBool(ctx, op, false);

    default          : break;
  }

  assert(false);
  return {};
}

/// @brief Replaces -0 with 0. Signed zero always compares the same as regular zero.
auto resolveCompareSignedZero(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& b = ctx.operand(op, 1U);

  if (!b.getType().getBaseType(0U).isFloatType() || !isConstantValue(b, -0.0)) {
    return {};
  }

  const SsaDef Zero = ctx.builder().makeConstantZero(b.getType());
  return ctx.rewrite(op, withOperands(op, op.getOperand(0U).as<SsaDef>(), Zero));
}

} // namespace

auto resolveBoolIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (!op.getType().isScalarType()) {
    return {};
  }

  switch (op.getOpCode()) {
    case OpCode::kBAnd:
    case OpCode::kBOr : return resolveBoolAndOr(ctx, op);

    case OpCode::kBEq :
    case OpCode::kBNe : return resolveBoolEquality(ctx, op);

    case OpCode::kBNot: return resolveBoolNot(ctx, op);

    default           : break;
  }

  assert(false);
  return {};
}

auto resolveCompareIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (!op.getType().isScalarType()) {
    return {};
  }

  // This is the only one with a single operand
  if (op.getOpCode() == OpCode::kFIsNan) {
    return ctx.hasFpFlag(ctx.operand(op, 0U), OpFlag::kNoNan) ? replaceWithBool(ctx, op, false)
                                                              : ArithmeticProgress();
  }

  using Transform = ArithmeticProgress (*)(ArithmeticContext&, const Op&);

  constexpr auto                       kTransforms = dakt::to_array<Transform>({
   resolveBoundCheck,
   resolveCompareSum,
   resolveCompareBitIndex,
   resolveCompareIntNeg,
   resolveCompareFloatNeg,
   resolveCompareSignedZero,
   resolveCompareBitOr,
   resolveCompareAbs,
   resolveCompareSame,
  });

  for (const Transform& transform : kTransforms) {
    if (const auto Next = transform(ctx, op)) {
      return Next;
    }
  }

  return {};
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
