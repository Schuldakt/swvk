/// @file arithmetic_select.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Moves arithmetic instructions into the operands of a select
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <cmath>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>
#include <dxbc-spirv/ir/passes/conditions.hxx>
#include <dxbc-spirv/ir/utils.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

auto foldCompare(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (!op.getType().isScalarType()) {
    return {};
  }

  // Use the second operand if both are a select
  const bool bSecond = ctx.operand(op, 1U).getOpCode() == OpCode::kSelect;
  const Op&  select  = ctx.operand(op, bSecond ? 1U : 0U);
  const auto Other   = op.getOperand(bSecond ? 0U : 1U).as<SsaDef>();

  if (select.getOpCode() != OpCode::kSelect) {
    return {};
  }

  // Only optimize for constant operands that we can easily eliminate, otherwise we end up emitting
  // too many extra instructions. Resolves some SM3 comparison patterns.
  if (!ctx.getOp(Other).isConstant()
      || (!ctx.operand(select, 1U).isConstant() && !ctx.operand(select, 2U).isConstant())) {
    return {};
  }

  // select(cond, a, b) == c -> select(cond, a == c, b == c)
  // select(cond, a, b) != c -> select(cond, a != c, b != c)
  const auto Compare = [&](SsaDef value) -> SsaDef {
    // Preserve operand order for inequalities
    return ctx.insert(op,
                      makeOp(op.getOpCode(),
                             op.getType(),
                             op.getFlags(),
                             bSecond ? Other : value,
                             bSecond ? value : Other));
  };

  const auto   Condition = select.getOperand(0U).as<SsaDef>();
  const SsaDef True      = Compare(select.getOperand(1U).as<SsaDef>());
  const SsaDef False     = Compare(select.getOperand(2U).as<SsaDef>());

  // Avoid looping indefinitely if we create a new instance of the same pattern
  const bool bRevisit    = ctx.operand(ctx.getOp(True), 0U).getOpCode()
                           != OpCode::kSelect
                           && ctx.operand(ctx.getOp(False), 0U).getOpCode()
                           != OpCode::kSelect;

  return ctx.rewrite(
    op, Op::makeSelect(op.getType(), Condition, True, False), bRevisit ? True : op.getDef());
}

/// @brief Applies an instruction to both operands of a select
///
/// The instructions have one operand less than @p op if @p other is null.
/// @param other Second operand of both new instructions
auto splitSelect(ArithmeticContext& ctx, const Op& op, const Op& select, SsaDef other)
  -> ArithmeticProgress {
  const auto Apply = [&](uint32t index) -> SsaDef {
    Op newOp(op.getOpCode(), op.getType());
    newOp.addOperand(select.getOperand(index));

    if (other) {
      newOp.addOperand(other);
    }

    return ctx.insert(op, dakt::move(newOp));
  };

  const SsaDef True  = Apply(1U);
  const SsaDef False = Apply(2U);

  return ctx.rewrite(op,
                     makeOp(OpCode::kSelect,
                            op.getType(),
                            select.getFlags(),
                            select.getOperand(0U).as<SsaDef>(),
                            True,
                            False),
                     True);
}

/// @returns The boolean instruction that does the same to conditions as a bitwise one does to bits
auto getBoolOp(OpCode opCode) -> OpCode {
  switch (opCode) {
    case OpCode::kIAnd: return OpCode::kBAnd;
    case OpCode::kIOr : return OpCode::kBOr;
    case OpCode::kIXor: return OpCode::kBNe;
    default           : break;
  }

  assert(false);
  return OpCode::kUnknown;
}

/// @brief Merges two selects between zero and the same other constant
///
/// - select(c0, a, 0) & select(c1, a, 0) -> select(c0 && c1, a, 0)
/// - select(c0, a, 0) | select(c1, a, 0) -> select(c0 || c1, a, 0)
/// - select(c0, a, 0) ^ select(c1, a, 0) -> select(c0 != c1, a, 0)
auto mergeBitwiseSelects(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  if (!ctx.isConstantSelect(a) || !ctx.isConstantSelect(b)) {
    return {};
  }

  const Operand True  = a.getOperand(1U);
  const Operand False = a.getOperand(2U);

  if ((True != b.getOperand(1U) || False != b.getOperand(2U))
      && (True != b.getOperand(2U) || False != b.getOperand(1U))) {
    return {};
  }

  const bool bZeroFirst = isConstantValue(ctx.operand(a, 1U), 0);

  if (!bZeroFirst && !isConstantValue(ctx.operand(a, 2U), 0)) {
    return {};
  }

  // Arrange and invert conditions as necessary so that the zero constant is last. This is needed
  // for the and pattern to be correct.
  const Type Bool(ScalarType::kBool);
  auto       conditionA = a.getOperand(0U).as<SsaDef>();
  auto       conditionB = b.getOperand(0U).as<SsaDef>();
  SsaDef     next       = op.getDef();

  if (bZeroFirst) {
    conditionA = ctx.builder().addBefore(next, Op::makeBNot(Bool, conditionA));
    next       = conditionA;
  }

  if (isConstantValue(ctx.operand(b, 1U), 0)) {
    conditionB = ctx.builder().addBefore(next, Op::makeBNot(Bool, conditionB));
    next       = conditionB;
  }

  const SsaDef Condition =
    ctx.insert(op, makeOp(getBoolOp(op.getOpCode()), Bool, OpFlags(), conditionA, conditionB));

  return ctx.rewrite(op,
                     Op::makeSelect(op.getType(),
                                    Condition,
                                    (bZeroFirst ? False : True).as<SsaDef>(),
                                    (bZeroFirst ? True : False).as<SsaDef>()),
                     next);
}

/// @returns Whether a bitwise instruction with this operand gives a constant or the other operand
auto isBitwiseIdentity(const Op& op) -> bool {
  return isConstantValue(op, 0) || isConstantValue(op, -1);
}

/// @returns Whether to apply a bitwise instruction to the operands of a select
auto shouldSplitBitwise(const ArithmeticContext& ctx, const Op& op, const Op& arg, const Op& other)
  -> bool {
  if (arg.getOpCode() != OpCode::kSelect || arg.getOperand(1U) == arg.getOperand(2U)) {
    return false;
  }

  const Op&  trueOp     = ctx.operand(arg, 1U);
  const Op&  falseOp    = ctx.operand(arg, 2U);

  const bool bAnyConst  = trueOp.isConstant() || falseOp.isConstant();
  const bool bBothConst = trueOp.isConstant() && falseOp.isConstant();

  if (bBothConst || !ctx.isOnlyUse(arg, op)) {
    return bBothConst;
  }

  // Also allow cases where we can constant-fold one select branch
  return (bAnyConst && other.isConstant())
         || isBitwiseIdentity(trueOp)
         || isBitwiseIdentity(falseOp);
}

auto foldBitwise(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (const auto Next = mergeBitwiseSelects(ctx, op)) {
    return Next;
  }

  // Aggressively fold these specific ops into constant select to resolve cases where a single
  // condition is used to produce multiple non-boolean values.
  for (uint32t i = 0U; i < 2U; i++) {
    const Op& arg   = ctx.operand(op, i);
    const Op& other = ctx.operand(op, i ^ 1U);

    if (shouldSplitBitwise(ctx, op, arg, other)) {
      return splitSelect(ctx, op, arg, other.getDef());
    }
  }

  return {};
}

auto foldInteger(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (!op.getType().isScalarType()) {
    return {};
  }

  switch (op.getOpCode()) {
    case OpCode::kIAnd:
    case OpCode::kIOr:
    case OpCode::kIXor: return foldBitwise(ctx, op);
    default           : break;
  }

  const Op&  a      = ctx.operand(op, 0U);
  const bool bUnary = op.getOperandCount() == 1U;

  if (!ctx.isConstantSelect(a) || (!bUnary && !ctx.operand(op, 1U).isConstant())) {
    return {};
  }

  return splitSelect(ctx, op, a, bUnary ? SsaDef() : op.getOperand(1U).as<SsaDef>());
}

/// @brief The two constants that a phi can have as its value
struct PhiConstants {
    SsaDef trueDef;
    SsaDef falseDef;

    /// @returns Whether the constant is one of the two, or can become one of them
    auto add(SsaDef def) -> bool {
      if (!trueDef || trueDef == def) {
        trueDef = def;
        return true;
      }

      if (!falseDef || falseDef == def) {
        falseDef = def;
        return true;
      }

      return false;
    }
};

/// @brief Finds the constants that an operand of a phi can have as its value
/// @returns Whether these are the only two constants
auto addPhiConstants(const ArithmeticContext& ctx, const Op& arg, PhiConstants& constants) -> bool {
  if (arg.isConstant()) {
    return constants.add(arg.getDef());
  }

  if (arg.getOpCode() != OpCode::kSelect || !ctx.operand(arg, 0U).getType().isScalarType()) {
    return false;
  }

  return ctx.operand(arg, 1U).isConstant()
         && constants.add(arg.getOperand(1U).as<SsaDef>())
         && ctx.operand(arg, 2U).isConstant()
         && constants.add(arg.getOperand(2U).as<SsaDef>());
}

/// @returns Condition that is true if an operand of a phi has the first one of the two constants
auto makePhiCondition(ArithmeticContext& ctx, SsaDef value, const PhiConstants& constants)
  -> SsaDef {
  const Op& arg = ctx.getOp(value);

  if (arg.isConstant()) {
    return ctx.builder().makeConstant(value == constants.trueDef);
  }

  const auto Condition = arg.getOperand(0U).as<SsaDef>();

  if (arg.getOperand(1U) == Operand(constants.trueDef)) {
    return Condition;
  }

  // Need to invert the condition
  assert(arg.getOperand(2U) == Operand(constants.trueDef));
  return ctx.builder().addAfter(value, Op::makeBNot(Type(ScalarType::kBool), Condition));
}

/// @brief Turns a phi that can only return one of two different constant values into a boolean one
///
/// This is common for simple conditional boolean assignments in DXBC.
auto foldPhi(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  // Boolean phis already are in the format that we want
  if (!op.getType().isBasicType() || op.getType().getBaseType(0U).isBoolType()) {
    return {};
  }

  PhiConstants constants;

  for (uint32t i = 1U; i < op.getOperandCount(); i += 2U) {
    if (!addPhiConstants(ctx, ctx.operand(op, i), constants)) {
      return {};
    }
  }

  if (!constants.falseDef) {
    return {};
  }

  Op newPhi(OpCode::kPhi, Type(ScalarType::kBool));

  forEachPhiOperand(op, [&](SsaDef block, SsaDef value) -> void {
    newPhi.addPhi(block, makePhiCondition(ctx, value, constants));
  });

  const SsaDef Condition = ctx.builder().addAfter(op.getDef(), dakt::move(newPhi));

  // Insert select at the end of the phi block
  SsaDef ref             = Condition;

  while (ctx.getOp(ref).getOpCode() == OpCode::kPhi) {
    ref = ctx.builder().getNext(ref);
  }

  const SsaDef Select = ctx.builder().addBefore(
    ref, Op::makeSelect(op.getType(), Condition, constants.trueDef, constants.falseDef));

  return ctx.replace(op, Select);
}

/// @returns Whether an instruction is a vector whose components are all selected or zero
auto isSelectVector(const ArithmeticContext& ctx, const Op& op) -> bool {
  if (op.getOpCode() != OpCode::kCompositeConstruct) {
    return false;
  }

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    if (!ctx.isFloatSelect(ctx.operand(op, i))) {
      return false;
    }
  }

  return true;
}

/// @brief Splits dot products of which one operand is selected per component
///
/// A common pattern in DXBC shaders is dot(v, vec4(i == 0, i == 1, i == 2, i == 3)), where the
/// latter is the result of an immediate constant buffer optimization. Jump Space relies on us
/// further optimizing this pattern in order to avoid an inf * 0 = nan situation.
auto foldDot(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const bool bLegacy = op.getOpCode() == OpCode::kFDotLegacy;

  if (!bLegacy && ctx.isPrecise(op)) {
    return {};
  }

  const bool bFirst = isSelectVector(ctx, ctx.operand(op, 0U));

  if (!bFirst && !isSelectVector(ctx, ctx.operand(op, 1U))) {
    return {};
  }

  // Rewrite dot product as a plain sequence of multiply and add operations that we can then
  // optimize individually.
  const Op&    select = ctx.operand(op, bFirst ? 0U : 1U);
  const auto   Values = op.getOperand(bFirst ? 1U : 0U).as<SsaDef>();
  const OpCode MulOp  = bLegacy ? OpCode::kFMulLegacy : OpCode::kFMul;

  SsaDef       first;
  SsaDef       result;

  for (uint32t i = 0U; i < select.getOperandCount(); i++) {
    const SsaDef Index   = ctx.builder().makeConstant(i);
    const SsaDef A       = ctx.insert(op, Op::makeCompositeExtract(op.getType(), Values, Index));
    const auto   B       = select.getOperand(i).as<SsaDef>();
    const SsaDef Product = ctx.insert(op, makeOp(MulOp, op.getType(), op.getFlags(), A, B));

    if (result) {
      result = ctx.insert(op, makeOp(OpCode::kFAdd, op.getType(), op.getFlags(), result, Product));
    } else {
      result = Product;
      first  = Product;
    }
  }

  ctx.replace(op, result);
  return first;
}

/// @brief Multiplies both operands of a select if one of them is zero
///
/// - a * select(cond, b, 0) -> select(cond, a * b, 0 * b)
/// - a * select(cond, 0, b) -> select(cond, 0 * b, a * b)
///
/// This transform avoids generating new NaNs if a is infinite.
auto foldMul(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  if (ctx.isPrecise(op)) {
    return {};
  }

  const bool bFirst = ctx.isFloatSelect(ctx.operand(op, 0U));

  if (!bFirst && !ctx.isFloatSelect(ctx.operand(op, 1U))) {
    return {};
  }

  const Op&  select = ctx.operand(op, bFirst ? 0U : 1U);
  const auto Value  = op.getOperand(bFirst ? 1U : 0U).as<SsaDef>();

  Op         trueOp = op;
  trueOp.setOperand(0U, Value).setOperand(1U, select.getOperand(1U));

  Op falseOp = op;
  falseOp.setOperand(0U, Value).setOperand(1U, select.getOperand(2U));

  const auto   Condition = select.getOperand(0U).as<SsaDef>();
  const SsaDef True      = ctx.insert(op, dakt::move(trueOp));
  const SsaDef False     = ctx.insert(op, dakt::move(falseOp));

  return ctx.rewrite(op,
                     makeOp(OpCode::kSelect, op.getType(), op.getFlags(), Condition, True, False));
}

/// @brief Merges the addition of two selects that are never both different from zero
///
/// Note that this optimization may eliminate a denorm flush.
auto foldAddExclusive(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  if (a.getOpCode()
      != OpCode::kSelect
      || b.getOpCode()
      != OpCode::kSelect
      || ConditionPass::evaluateBooleanAnd(ctx.builder(), ctx.operand(a, 0U), ctx.operand(b, 0U))) {
    return {};
  }

  // select(c0, a, b) + select(c1, c, 0) -> select(c1, c, select(c0, a, b))
  // select(c0, a, 0) + select(c1, b, c) -> select(c0, a, select(c1, b, c))
  const bool bZeroB = isFloatZero(ctx.operand(b, 2U));

  if (!bZeroB && !isFloatZero(ctx.operand(a, 2U))) {
    return {};
  }

  const Op& outer = bZeroB ? b : a;
  const Op& inner = bZeroB ? a : b;

  return ctx.rewrite(op,
                     makeOp(OpCode::kSelect,
                            op.getType(),
                            op.getFlags(),
                            outer.getOperand(0U).as<SsaDef>(),
                            outer.getOperand(1U).as<SsaDef>(),
                            inner.getDef()));
}

auto foldAdd(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const OpFlags Flags = ctx.getFpFlags(op);

  if (Flags.test(OpFlag::kPrecise) || !Flags.test(OpFlag::kNoSz)) {
    return {};
  }

  if (const auto Next = foldAddExclusive(ctx, op)) {
    return Next;
  }

  const bool bFirst = ctx.operand(op, 0U).getOpCode() == OpCode::kSelect;
  const Op&  select = ctx.operand(op, bFirst ? 0U : 1U);
  const auto Value  = op.getOperand(bFirst ? 1U : 0U).as<SsaDef>();

  // Add with constant 0 will be optimized away separately
  if (!ctx.isFloatSelect(select)
      || (!ctx.isOnlyUse(select, op) && !Flags.test(OpFlag::kInvariant))) {
    return {};
  }

  // select(a, b, 0) + c -> select(a, b + c, c)
  // select(a, 0, b) + c -> select(a, c, b + c)
  const auto   Condition  = select.getOperand(0U).as<SsaDef>();
  const auto   ValueTrue  = select.getOperand(1U).as<SsaDef>();
  const auto   ValueFalse = select.getOperand(2U).as<SsaDef>();
  const SsaDef False      = ctx.insert(op, Op::makeFAdd(op.getType(), ValueFalse, Value));
  const SsaDef True       = ctx.insert(op, Op::makeFAdd(op.getType(), ValueTrue, Value));

  return ctx.rewrite(op,
                     makeOp(OpCode::kSelect, op.getType(), op.getFlags(), Condition, True, False));
}

/// @brief Merges the conditions of two selects between the same two constants
///
/// Given two constants a and b where a < b, we can optimize:
/// - min(select(c0, a, b), select(c1, a, b)) -> select(c0 || c1, a, b)
/// - max(select(c0, a, b), select(c1, a, b)) -> select(c0 && c1, a, b)
auto foldMinMax(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  const Op& a = ctx.operand(op, 0U);
  const Op& b = ctx.operand(op, 1U);

  if (!ctx.isConstantSelect(a) || !ctx.isConstantSelect(b) || !op.getType().isScalarType()) {
    return {};
  }

  // Ensure that the constants involved are actually identical
  const Operand True  = a.getOperand(1U);
  const Operand False = a.getOperand(2U);

  if ((True != b.getOperand(1U) || False != b.getOperand(2U))
      && (True != b.getOperand(2U) || False != b.getOperand(1U))) {
    return {};
  }

  // Ensure that none of the values are NaN. Infinity or denorm is fine since we will preserve bit
  // patterns.
  const double dTrue  = getConstantAsFloat(ctx.operand(a, 1U), 0U);
  const double dFalse = getConstantAsFloat(ctx.operand(a, 2U), 0U);

  if (dakt::isnan(dTrue) || dakt::isnan(dFalse) || dTrue == dFalse) {
    return {};
  }

  // Determine low and high operands and flip conditions as necessary
  const Operand Low  = dTrue < dFalse ? True : False;
  const Operand High = dTrue < dFalse ? False : True;

  const Type    Bool(ScalarType::kBool);
  auto          conditionA = a.getOperand(0U).as<SsaDef>();
  auto          conditionB = b.getOperand(0U).as<SsaDef>();

  if (Low != a.getOperand(1U)) {
    conditionA = ctx.insert(op, Op::makeBNot(Bool, conditionA));
  }

  if (Low != b.getOperand(1U)) {
    conditionB = ctx.insert(op, Op::makeBNot(Bool, conditionB));
  }

  const OpCode Combine   = op.getOpCode() == OpCode::kFMin ? OpCode::kBOr : OpCode::kBAnd;
  const SsaDef Condition = ctx.insert(op, makeOp(Combine, Bool, OpFlags(), conditionA, conditionB));

  return ctx.rewrite(op,
                     makeOp(OpCode::kSelect,
                            op.getType(),
                            op.getFlags(),
                            Condition,
                            Low.as<SsaDef>(),
                            High.as<SsaDef>()));
}

auto areOperandsConstant(const ArithmeticContext& ctx, const Op& op) -> bool {
  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    if (!ctx.getOp(op.getOperand(i).as<SsaDef>()).isConstant()) {
      return false;
    }
  }

  return true;
}

/// @returns Whether merging a select that an instruction uses saves instructions
auto canEliminateSelect(const ArithmeticContext& ctx, const Op& op, uint32t index) -> bool {
  // Ignore if operands are the same as that would only increase the instruction count, e.g. when a
  // number is being squared or doubled.
  for (uint32t i = 0U; i < index; i++) {
    if (op.getOperand(i) == op.getOperand(index)) {
      return false;
    }
  }

  // Don't skip the pattern for invariant float ops
  return ctx.isOnlyUse(ctx.operand(op, index), op)
         || (op.getType().getBaseType(0U).isFloatType() && ctx.hasFpFlag(op, OpFlag::kInvariant));
}

/// @brief Implements @ref mergeSelects for a supported instruction
///
/// Only optimizes this pattern if there is only one use of either select op, or if at least one
/// side of the selection can be constant-folded.
auto mergeSelectOperands(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  Op      trueOp  = makeOp(op.getOpCode(), op.getType(), op.getFlags());
  Op      falseOp = makeOp(op.getOpCode(), op.getType(), op.getFlags());

  Operand condition;
  bool    savesSelects = true;

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    const Op& arg = ctx.operand(op, i);

    if (i == 0U) {
      condition = arg.getOperand(0U);
    }

    // The condition must be the same for all selects
    if (arg.getOpCode() != OpCode::kSelect || arg.getOperand(0U) != condition) {
      return {};
    }

    savesSelects = savesSelects && canEliminateSelect(ctx, op, i);

    trueOp.addOperand(arg.getOperand(1U));
    falseOp.addOperand(arg.getOperand(2U));
  }

  if (!savesSelects && !areOperandsConstant(ctx, trueOp) && !areOperandsConstant(ctx, falseOp)) {
    return {};
  }

  // op(select(cond, a0, a1), select(cond, b0, b1)) -> select(cond, op(a0, b0), op(a1, b1)))
  const SsaDef True  = ctx.insert(op, dakt::move(trueOp));
  const SsaDef False = ctx.insert(op, dakt::move(falseOp));

  return ctx.rewrite(
    op, makeOp(OpCode::kSelect, op.getType(), op.getFlags(), condition.as<SsaDef>(), True, False));
}

} // namespace

auto foldIntoSelect(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  switch (op.getOpCode()) {
    case OpCode::kIAbs:
    case OpCode::kINeg:
    case OpCode::kINot:
    case OpCode::kIAnd:
    case OpCode::kIOr:
    case OpCode::kIXor:
    case OpCode::kIAdd:
    case OpCode::kISub:
    case OpCode::kIMul:
    case OpCode::kUDiv:
    case OpCode::kUMod:
    case OpCode::kSMax:
    case OpCode::kSMin:
    case OpCode::kUMax:
    case OpCode::kUMin:
    case OpCode::kIShl:
    case OpCode::kUShr:
    case OpCode::kSShr      : return foldInteger(ctx, op);

    case OpCode::kIEq       :
    case OpCode::kINe       :
    case OpCode::kULt       :
    case OpCode::kULe       :
    case OpCode::kUGt       :
    case OpCode::kUGe       :
    case OpCode::kSLt       :
    case OpCode::kSLe       :
    case OpCode::kSGt       :
    case OpCode::kSGe       :
    case OpCode::kFEq       :
    case OpCode::kFNe       :
    case OpCode::kFLt       :
    case OpCode::kFLe       :
    case OpCode::kFGt       :
    case OpCode::kFGe       : return foldCompare(ctx, op);

    case OpCode::kPhi       : return foldPhi(ctx, op);

    case OpCode::kFDot      :
    case OpCode::kFDotLegacy: return foldDot(ctx, op);

    case OpCode::kFMul      :
    case OpCode::kFMulLegacy:
    case OpCode::kFMad      :
    case OpCode::kFMadLegacy: return foldMul(ctx, op);

    case OpCode::kFAdd      : return foldAdd(ctx, op);

    case OpCode::kFMin      :
    case OpCode::kFMax      : return foldMinMax(ctx, op);

    default                 : return {};
  }
}

auto mergeSelects(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress {
  switch (op.getOpCode()) {
    case OpCode::kBAnd:
    case OpCode::kBOr:
    case OpCode::kBEq:
    case OpCode::kBNe:
    case OpCode::kIAnd:
    case OpCode::kIOr:
    case OpCode::kIXor:
    case OpCode::kIAdd:
    case OpCode::kISub:
    case OpCode::kIMul:
    case OpCode::kUDiv:
    case OpCode::kUMod:
    case OpCode::kSMax:
    case OpCode::kSMin:
    case OpCode::kSClamp:
    case OpCode::kUMax:
    case OpCode::kUMin:
    case OpCode::kUClamp:
    case OpCode::kIShl:
    case OpCode::kUShr:
    case OpCode::kSShr:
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
    case OpCode::kFEq:
    case OpCode::kFNe:
    case OpCode::kFGt:
    case OpCode::kFGe:
    case OpCode::kFLt:
    case OpCode::kFLe:
    case OpCode::kFAdd:
    case OpCode::kFSub:
    case OpCode::kFMul:
    case OpCode::kFMulLegacy:
    case OpCode::kFMad:
    case OpCode::kFMadLegacy:
    case OpCode::kFPow:
    case OpCode::kFPowLegacy:
    case OpCode::kFMin:
    case OpCode::kFMax:
    case OpCode::kFClamp    : return mergeSelectOperands(ctx, op);

    default                 : return {};
  }
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
