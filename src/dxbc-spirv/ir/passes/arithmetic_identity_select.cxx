/// @file arithmetic_identity_select.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Simplifies select instructions based on their operands
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// @brief Definitions of the operands of a select
struct SelectArgs {
    SsaDef condition;
    SsaDef trueDef;
    SsaDef falseDef;
};

auto getSelectArgs(const Op& op) -> SelectArgs {
  return {.condition = op.getOperand(0U).as<SsaDef>(),
          .trueDef   = op.getOperand(1U).as<SsaDef>(),
          .falseDef  = op.getOperand(2U).as<SsaDef>()};
}

auto resolveSelectTrivial(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const SelectArgs Args = getSelectArgs(op);
  const Op&        cond = ctx.getOp(Args.condition);

  // select(cond, a, a) -> a
  if (Args.trueDef == Args.falseDef) {
    return ctx.replace(op, Args.trueDef);
  }

  // select(!cond, a, b) -> select(cond, b, a)
  if (cond.getOpCode() == OpCode::kBNot) {
    return ctx.rewrite(op,
                       makeOp(OpCode::kSelect,
                              op.getType(),
                              op.getFlags(),
                              cond.getOperand(0U).as<SsaDef>(),
                              Args.falseDef,
                              Args.trueDef));
  }

  return {};
}

/// @brief Moves a condition that both sides of a boolean select depend on out of the select
///
/// @p index is the operand with the boolean instruction, the other one has to be used by it:
/// - select(cond, x || y, y) -> select(cond, x, false) || y
/// - select(cond, y, x || y) -> select(cond, false, x) || y
/// - select(cond, x && y, y) -> select(cond, x, true) && y
/// - select(cond, y, x && y) -> select(cond, true, x) && y
auto resolveSelectCommon(ArithmeticContext& ctx, const Op& op, uint32t index)
  -> ArithmeticProgress {
  const uint32t OtherIndex = index == 1U ? 2U : 1U;
  const Op&     x          = ctx.operand(op, index);
  const Operand Y          = op.getOperand(OtherIndex);

  if (x.getOpCode() != OpCode::kBOr && x.getOpCode() != OpCode::kBAnd) {
    return {};
  }

  if (x.getOperand(0U) != Y && x.getOperand(1U) != Y) {
    return {};
  }

  // The new select does not change the boolean instruction
  const OpCode  Code      = x.getOpCode();
  const Operand Unique    = x.getOperand(x.getOperand(0U) == Y ? 1U : 0U);
  const SsaDef  Neutral   = ctx.builder().makeConstant(Code == OpCode::kBAnd);

  Op            newSelect = op;
  newSelect.setOperand(index, Unique).setOperand(OtherIndex, Neutral);

  const SsaDef Select = ctx.insert(op, dakt::move(newSelect));
  return ctx.rewrite(
    op, makeOp(Code, Type(ScalarType::kBool), OpFlags(), Select, Y.as<SsaDef>()), Select);
}

auto resolveSelectBool(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (!op.getType().getBaseType(0U).isBoolType()) {
    return {};
  }

  for (uint32t i = 1U; i <= 2U; i++) {
    if (const auto Next = resolveSelectCommon(ctx, op, i)) {
      return Next;
    }
  }

  // select(cond, a, b) -> (cond && a) || (!cond && b)
  const SelectArgs Args = getSelectArgs(op);
  const SsaDef     True = ctx.insert(op, Op::makeBAnd(op.getType(), Args.condition, Args.trueDef));
  const SsaDef     NotCond = ctx.insert(op, Op::makeBNot(op.getType(), Args.condition));
  const SsaDef     False   = ctx.insert(op, Op::makeBAnd(op.getType(), NotCond, Args.falseDef));

  return ctx.rewrite(op, Op::makeBOr(op.getType(), True, False), True);
}

/// @brief Merges a select between two other ones that have the same operands
auto resolveSelectOfSelects(ArithmeticContext& ctx, const Op& op, const Op& a, const Op& b)
  -> ArithmeticProgress {
  const SelectArgs ArgsA     = getSelectArgs(a);
  const SelectArgs ArgsB     = getSelectArgs(b);

  const bool       bSame     = ArgsA.trueDef == ArgsB.trueDef && ArgsA.falseDef == ArgsB.falseDef;
  const bool       bInverted = ArgsA.trueDef == ArgsB.falseDef && ArgsA.falseDef == ArgsB.trueDef;

  if (!bSame && !bInverted) {
    return {};
  }

  // select(c0, select(c1, a, b), select(c2, a, b)) -> select(select(c0, c1, c2), a, b)
  // select(c0, select(c1, a, b), select(c2, b, a)) -> select(select(c0, c1, !c2), a, b)
  SsaDef conditionB = ArgsB.condition;

  if (ArgsA.trueDef != ArgsB.trueDef) {
    conditionB = ctx.insert(op, Op::makeBNot(ctx.getOp(conditionB).getType(), conditionB));
  }

  const SsaDef Condition = ctx.insert(op,
                                      Op::makeSelect(ctx.getOp(ArgsA.condition).getType(),
                                                     op.getOperand(0U).as<SsaDef>(),
                                                     ArgsA.condition,
                                                     conditionB));

  return ctx.rewrite(
    op, Op::makeSelect(op.getType(), Condition, ArgsA.trueDef, ArgsA.falseDef), Condition);
}

/// @brief Merges a select with another one that is its first operand
auto resolveSelectNestedTrue(ArithmeticContext& ctx, const Op& op, const Op& a)
  -> ArithmeticProgress {
  const SelectArgs Outer   = getSelectArgs(op);
  const SelectArgs Inner   = getSelectArgs(a);
  const Type       Bool    = ctx.getOp(Outer.condition).getType();
  const bool       bInvert = Inner.trueDef == Outer.falseDef;

  // select(c0, select(c1, a, b), b) -> select(c0 && c1, a, b)
  // select(c0, select(c1, b, a), b) -> select(c0 && !c1, a, b)
  if (bInvert || Inner.falseDef == Outer.falseDef) {
    SsaDef condition = Inner.condition;

    if (bInvert) {
      condition = ctx.insert(op, Op::makeBNot(Bool, condition));
    }

    condition          = ctx.insert(op, Op::makeBAnd(Bool, Outer.condition, condition));

    const SsaDef Value = bInvert ? Inner.falseDef : Inner.trueDef;
    return ctx.rewrite(
      op, Op::makeSelect(op.getType(), condition, Value, Outer.falseDef), condition);
  }

  // select(c0, select(c0, a, _), b) -> select(c0, a, b)
  if (Inner.condition == Outer.condition) {
    return ctx.rewrite(
      op, Op::makeSelect(op.getType(), Outer.condition, Inner.trueDef, Outer.falseDef));
  }

  return {};
}

/// @brief Merges a select with another one that is its second operand
auto resolveSelectNestedFalse(ArithmeticContext& ctx, const Op& op, const Op& b)
  -> ArithmeticProgress {
  const SelectArgs Outer   = getSelectArgs(op);
  const SelectArgs Inner   = getSelectArgs(b);
  const Type       Bool    = ctx.getOp(Outer.condition).getType();
  const bool       bInvert = Inner.falseDef == Outer.trueDef;

  // select(c0, a, select(c1, a, b)) -> select(c0 || c1, a, b)
  // select(c0, a, select(c1, b, a)) -> select(c0 || !c1, a, b)
  if (bInvert || Inner.trueDef == Outer.trueDef) {
    SsaDef condition = Inner.condition;

    if (bInvert) {
      condition = ctx.insert(op, Op::makeBNot(Bool, condition));
    }

    condition          = ctx.insert(op, Op::makeBOr(Bool, Outer.condition, condition));

    const SsaDef Value = bInvert ? Inner.trueDef : Inner.falseDef;
    return ctx.rewrite(
      op, Op::makeSelect(op.getType(), condition, Outer.trueDef, Value), condition);
  }

  // select(c0, a, select(c0, _, b)) -> select(c0, a, b)
  if (Inner.condition == Outer.condition) {
    return ctx.rewrite(
      op, Op::makeSelect(op.getType(), Outer.condition, Outer.trueDef, Inner.falseDef));
  }

  return {};
}

auto resolveSelectNested(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&  a        = ctx.operand(op, 1U);
  const Op&  b        = ctx.operand(op, 2U);

  const bool bSelectA = a.getOpCode() == OpCode::kSelect;
  const bool bSelectB = b.getOpCode() == OpCode::kSelect;

  if (bSelectA && bSelectB) {
    return resolveSelectOfSelects(ctx, op, a, b);
  }

  if (bSelectA) {
    return resolveSelectNestedTrue(ctx, op, a);
  }

  return bSelectB ? resolveSelectNestedFalse(ctx, op, b) : ArithmeticProgress();
}

/// @brief Eliminates a select between two values that are compared
///
/// Ignores floats because of signed zeroes.
auto resolveSelectOfCompared(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& cond = ctx.operand(op, 0U);

  if (cond.getOpCode() != OpCode::kIEq && cond.getOpCode() != OpCode::kINe) {
    return {};
  }

  const Operand A = op.getOperand(1U);
  const Operand B = op.getOperand(2U);

  if ((cond.getOperand(0U) != A || cond.getOperand(1U) != B)
      && (cond.getOperand(0U) != B || cond.getOperand(1U) != A)) {
    return {};
  }

  // select(a == b, a, b) -> b
  // select(a != b, a, b) -> a
  return ctx.replace(op, (cond.getOpCode() == OpCode::kIEq ? B : A).as<SsaDef>());
}

/// @brief Eliminates a check for zero around ufindmsb
auto resolveSelectFindMsb(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&  cond   = ctx.operand(op, 0U);
  const bool bFirst = isConstantValue(ctx.operand(op, 1U), -1);

  if (!bFirst && !isConstantValue(ctx.operand(op, 2U), -1)) {
    return {};
  }

  // select(x != 0, ufindmsb(x), -1) -> ufindmsb(x)
  // select(x == 0, -1, ufindmsb(x)) -> ufindmsb(x)
  const Op& value = ctx.operand(op, bFirst ? 2U : 1U);
  const Op& msb   = value.getOpCode() == OpCode::kCast ? ctx.operand(value, 0U) : value;

  if (msb.getOpCode()
      != OpCode::kUFindMsb
      || cond.getOpCode()
      != (bFirst ? OpCode::kIEq : OpCode::kINe)
      || cond.getOperand(0U)
      != msb.getOperand(0U)
      || !isConstantValue(ctx.operand(cond, 1U), 0)) {
    return {};
  }

  return ctx.replace(op, value.getDef());
}

/// @brief Inverts a comparison for inequality
///
/// Only does so if all uses of the comparison are selects or negations that can be optimized out
/// anyway. Allows conditions to be optimized more easily.
auto resolveSelectNotEqual(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& cond = ctx.operand(op, 0U);

  if (cond.getOpCode() != OpCode::kINe && cond.getOpCode() != OpCode::kFNe) {
    return {};
  }

  if (!dakt::ranges::all_of(ctx.builder().getUses(cond.getDef()), [](const Op& use) -> bool {
        return use.getOpCode() == OpCode::kSelect || use.getOpCode() == OpCode::kBNot;
      })) {
    return {};
  }

  // select(a != b, x, y) -> select(a == b, y, x)
  Op inverseOp = cond;
  inverseOp.setOpCode(invertCompare(cond.getOpCode()));

  const SsaDef Inverse = ctx.builder().addAfter(cond.getDef(), dakt::move(inverseOp));
  return ctx.rewrite(op,
                     makeOp(OpCode::kSelect,
                            op.getType(),
                            op.getFlags(),
                            Inverse,
                            op.getOperand(2U).as<SsaDef>(),
                            op.getOperand(1U).as<SsaDef>()));
}

/// @returns Whether an instruction is a comparison of a value with zero
auto isCompareWithZero(const ArithmeticContext& ctx, const Op& op, OpCode opCode) -> bool {
  return op.getOpCode() == opCode && isFloatZero(ctx.operand(op, 1U));
}

/// @brief Checks the condition of a select between floor(x) and floor(x) + 1
///
/// Only looks at the first half of the condition, as upstream does. The second half often compares
/// a copy of x that has not been deduplicated yet, and a strict check would then miss a trunc() for
/// good. The price is that an unrelated second half is not noticed.
/// @returns Whether the first operand compares fract(x) or x with zero
auto isTruncCondition(const ArithmeticContext& ctx, const Op& cond, SsaDef value) -> bool {
  const bool   bOr          = cond.getOpCode() == OpCode::kBOr;
  const OpCode FractCompare = bOr ? OpCode::kFLe : OpCode::kFGt;
  const OpCode ValueCompare = bOr ? OpCode::kFGe : OpCode::kFLt;

  const Op&    compare      = ctx.operand(cond, 0U);

  if (isCompareWithZero(ctx, compare, FractCompare)) {
    const Op& fract = ctx.operand(compare, 0U);
    return fract.getOpCode() == OpCode::kFFract && fract.getOperand(0U) == Operand(value);
  }

  return isCompareWithZero(ctx, compare, ValueCompare) && compare.getOperand(0U) == Operand(value);
}

/// @brief Finds a trunc() that is computed with floor()
///
/// We can ignore NaN behavior because the addition would return NaN anyway.
auto resolveSelectTrunc(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op&  cond    = ctx.operand(op, 0U);
  const bool bFloorA = ctx.operand(op, 1U).getOpCode() == OpCode::kFRound;

  // select(fract(x) <= 0 || x >= 0, floor(x), floor(x) + 1) -> trunc(x)
  // select(fract(x) > 0 && x < 0, floor(x) + 1, floor(x)) -> trunc(x)
  if (cond.getOpCode() != (bFloorA ? OpCode::kBOr : OpCode::kBAnd)) {
    return {};
  }

  const Op& floor = ctx.operand(op, bFloorA ? 1U : 2U);
  const Op& add   = ctx.operand(op, bFloorA ? 2U : 1U);

  if (floor.getOpCode()
      != OpCode::kFRound
      || floor.getOperand(1U).as<RoundMode>()
      != RoundMode::kNegativeInf
      || ctx.isPrecise(floor)) {
    return {};
  }

  if (add.getOpCode()
      != OpCode::kFAdd
      || ctx.isPrecise(add)
      || add.getOperand(0U)
      != Operand(floor.getDef())
      || !isConstantValue(ctx.operand(add, 1U), 1.0)) {
    return {};
  }

  const auto Value = floor.getOperand(0U).as<SsaDef>();

  if (!isTruncCondition(ctx, cond, Value)) {
    return {};
  }

  return ctx.rewrite(op,
                     Op::makeFRound(op.getType(), Value, RoundMode::kZero).setFlags(op.getFlags()));
}

} // namespace

auto resolveSelectIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  using Transform            = ArithmeticProgress (*)(ArithmeticContext&, const Op&);

  // The last one is the most complex one
  constexpr auto kTransforms = dakt::to_array<Transform>({
   resolveSelectTrivial,
   resolveSelectBool,
   resolveSelectNested,
   resolveSelectOfCompared,
   resolveSelectFindMsb,
   resolveSelectNotEqual,
   resolveSelectTrunc,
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
