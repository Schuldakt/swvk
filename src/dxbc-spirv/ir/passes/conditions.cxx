/// @file conditions.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Optimizes boolean conditions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>
#include <limits>
#include <optional>
#include <span>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/conditions.hxx>
#include <dxbc-spirv/ir/passes/remove_unused.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/util/bit.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

using OpCodePair                   = dakt::pair<OpCode, OpCode>;

/// Comparisons where one is true exactly if the other one is false
constexpr auto kInverseCompares    = dakt::to_array<OpCodePair>({
 {OpCode::kIEq, OpCode::kINe},
 {OpCode::kULt, OpCode::kUGe},
 {OpCode::kULe, OpCode::kUGt},
 {OpCode::kSLt, OpCode::kSGe},
 {OpCode::kSLe, OpCode::kSGt},
 {OpCode::kFEq, OpCode::kFNe},
});

/// Comparisons where the second one must be true if the first one is. If the second one is false,
/// the first one must therefore also be false.
constexpr auto kCompareConclusions = dakt::to_array<OpCodePair>({
 {OpCode::kIEq, OpCode::kUGe},
 {OpCode::kIEq, OpCode::kULe},
 {OpCode::kULt, OpCode::kULe},
 {OpCode::kULt, OpCode::kINe},
 {OpCode::kUGt, OpCode::kUGe},
 {OpCode::kUGt, OpCode::kINe},

 {OpCode::kIEq, OpCode::kSGe},
 {OpCode::kIEq, OpCode::kSLe},
 {OpCode::kSLt, OpCode::kSLe},
 {OpCode::kSLt, OpCode::kINe},
 {OpCode::kSGt, OpCode::kSGe},
 {OpCode::kSGt, OpCode::kINe},

 {OpCode::kFEq, OpCode::kFGe},
 {OpCode::kFEq, OpCode::kFLe},
 {OpCode::kFLt, OpCode::kFLe},
 {OpCode::kFLt, OpCode::kFNe},
 {OpCode::kFGt, OpCode::kFGe},
 {OpCode::kFGt, OpCode::kFNe},
});

auto           isPair(const Op& a, const Op& b, OpCode x, OpCode y) -> bool {
  return (a.getOpCode() == x && b.getOpCode() == y) || (a.getOpCode() == y && b.getOpCode() == x);
}

/// @returns Whether both are comparisons of the same value with different constants
auto areDifferentConstants(const Builder& builder, const Op& a, const Op& b) -> bool {
  const Op& constA = builder.getOpForOperand(a, 1U);
  const Op& constB = builder.getOpForOperand(b, 1U);

  return a.getOperand(0U)
         == b.getOperand(0U)
         && constA.isConstant()
         && constB.isConstant()
         && constA.getDef()
         != constB.getDef();
}

/// @returns Whether two binary instructions have the same operands in any order
auto haveSameOperands(const Op& a, const Op& b) -> bool {
  return (a.getOperand(0U) == b.getOperand(0U) && a.getOperand(1U) == b.getOperand(1U))
         || (a.getOperand(0U) == b.getOperand(1U) && a.getOperand(1U) == b.getOperand(0U));
}

/// @brief Copies a comparison with a different opcode. The copy is not part of the shader.
auto makeCompareLike(const Op& expr, OpCode opCode) -> Op {
  Op op = expr;
  op.setOpCode(opCode).setSsaDef(SsaDef());
  return op;
}

} // namespace

ConditionPass::ConditionPass(Builder& builder)
    : m_builder(&builder) {
}

auto ConditionPass::run() -> bool {
  bool progress = false;
  auto iter     = m_builder->getCode().first;

  while (iter != m_builder->end()) {
    dakt::optional<Builder::Iterator> next;

    switch (iter->getOpCode()) {
      case OpCode::kSelect: next = handleSelect(iter); break;

      case OpCode::kBAnd  :
      case OpCode::kBOr   : next = handleBooleanOp(iter); break;

      default             : break;
    }

    if (next) {
      iter     = *next;
      progress = true;
    } else {
      ++iter;
    }
  }

  if (progress) {
    RemoveUnusedPass::runPass(*m_builder);
  }

  return progress;
}

auto ConditionPass::runPass(Builder& builder) -> bool {
  return ConditionPass(builder).run();
}

auto ConditionPass::evaluateBooleanAnd(const Builder& builder, const Op& a, const Op& b) -> bool {
  if (a.isConstant() && b.isConstant()) {
    return a.getOperand(0U).as<bool>() == b.getOperand(0U).as<bool>();
  }

  // a == c0 && a == c1 where c0 != c1
  if ((isPair(a, b, OpCode::kIEq, OpCode::kIEq) || isPair(a, b, OpCode::kFEq, OpCode::kFEq))
      && areDifferentConstants(builder, a, b)) {
    return false;
  }

  // a == b && a != b
  if ((isPair(a, b, OpCode::kIEq, OpCode::kINe) || isPair(a, b, OpCode::kFEq, OpCode::kFNe))
      && haveSameOperands(a, b)) {
    return false;
  }

  // Unknown, assume both may be true
  return true;
}

auto ConditionPass::evaluateBoolExpression(const Op& expr, Conditions conditions, usize depth)
  -> dakt::optional<bool> {
  if (expr.getType() != ScalarType::kBool) {
    return dakt::nullopt;
  }

  if (expr.isConstant()) {
    return expr.getOperand(0U).as<bool>();
  }

  // Each expression is evaluated with a different set of conditions
  if (depth == 0U) {
    m_bool_ops.clear();
  }

  if (const auto Entry = m_bool_ops.find(expr.getDef()); Entry != m_bool_ops.end()) {
    return Entry->second;
  }

  // Check negation first because that will generally not occur in the list on its own
  auto value = evaluateNegation(expr, conditions, depth);

  if (!value) {
    value = evaluateKnown(expr, conditions);
  }

  if (!value) {
    // All checks below will recurse
    if (depth >= kMaxRecursionDepth) {
      return dakt::nullopt;
    }

    value = evaluateLogicalOp(expr, conditions, depth);
  }

  if (!value) {
    value = evaluateInverseCompare(expr, conditions);
  }

  if (!value) {
    if (depth + 1U >= kMaxRecursionDepth) {
      return dakt::nullopt;
    }

    value = evaluateImpliedCompare(expr, conditions);
  }

  if (expr.getDef()) {
    m_bool_ops.emplace(expr.getDef(), value);
  }

  return value;
}

auto ConditionPass::evaluateNegation(const Op& expr, Conditions conditions, usize depth)
  -> dakt::optional<bool> {
  if (expr.getOpCode() != OpCode::kBNot) {
    return dakt::nullopt;
  }

  const auto Value =
    evaluateBoolExpression(m_builder->getOpForOperand(expr, 0U), conditions, depth + 1U);

  return Value ? dakt::optional(!*Value) : dakt::nullopt;
}

auto ConditionPass::evaluateKnown(const Op& expr, Conditions conditions) const
  -> dakt::optional<bool> {
  // Check whether we know anything about the condition itself
  for (const Condition& condition : conditions) {
    if (condition.def == expr.getDef()) {
      return condition.value;
    }
  }

  // Check whether we can infer that the condition cannot be true at the same time as another
  for (const Condition& condition : conditions) {
    if (condition.value && !evaluateBooleanAnd(*m_builder, expr, m_builder->getOp(condition.def))) {
      return false;
    }
  }

  return dakt::nullopt;
}

auto ConditionPass::evaluateLogicalOp(const Op& expr, Conditions conditions, usize depth)
  -> dakt::optional<bool> {
  const OpCode Code     = expr.getOpCode();

  const bool   bIsAndOr = Code == OpCode::kBAnd || Code == OpCode::kBOr;
  const bool   bIsEqNe  = Code == OpCode::kBEq || Code == OpCode::kBNe;

  if (!bIsAndOr && !bIsEqNe) {
    return dakt::nullopt;
  }

  const auto A =
    evaluateBoolExpression(m_builder->getOpForOperand(expr, 0U), conditions, depth + 1U);
  const auto B =
    evaluateBoolExpression(m_builder->getOpForOperand(expr, 1U), conditions, depth + 1U);

  if (bIsEqNe) {
    return A && B ? dakt::optional((*A == *B) == (Code == OpCode::kBEq)) : dakt::nullopt;
  }

  // One operand decides the result if it is true for a boolean or, or false for a boolean and
  const dakt::optional<bool> Decisive = Code == OpCode::kBOr;
  return A == Decisive || B == Decisive ? Decisive : dakt::nullopt;
}

auto ConditionPass::evaluateInverseCompare(const Op& expr, Conditions conditions)
  -> dakt::optional<bool> {
  for (const auto& [first, second] : kInverseCompares) {
    if (expr.getOpCode() != first && expr.getOpCode() != second) {
      continue;
    }

    // We know this is an end point of sorts, so avoid recursing any further
    const Op   InverseOp = makeCompareLike(expr, expr.getOpCode() == first ? second : first);
    const auto Inverse   = evaluateBoolExpression(InverseOp, conditions, kMaxRecursionDepth);

    if (Inverse) {
      return !*Inverse;
    }
  }

  return dakt::nullopt;
}

auto ConditionPass::evaluateImpliedCompare(const Op& expr, Conditions conditions)
  -> dakt::optional<bool> {
  for (const auto& [premise, conclusion] : kCompareConclusions) {
    const bool bIsConclusion = expr.getOpCode() == conclusion;

    if (expr.getOpCode() != premise && !bIsConclusion) {
      continue;
    }

    const Op   OtherOp = makeCompareLike(expr, bIsConclusion ? premise : conclusion);
    const auto Other   = evaluateBoolExpression(OtherOp, conditions, kMaxRecursionDepth - 1U);

    if (Other == dakt::optional(bIsConclusion)) {
      return Other;
    }
  }

  return dakt::nullopt;
}

auto ConditionPass::evaluateBool(const Op& expr, Conditions conditions) -> SsaDef {
  const auto Value = evaluateBoolExpression(expr, conditions, 0U);
  return Value ? m_builder->makeConstant(*Value) : expr.getDef();
}

auto ConditionPass::evaluateSelect(const Op& expr, Conditions conditions, usize depth) -> SsaDef {
  const auto Selector =
    evaluateBoolExpression(m_builder->getOpForOperand(expr, 0U), conditions, 0U);

  return Selector ? evaluateOp(
                      m_builder->getOpForOperand(expr, *Selector ? 1U : 2U), conditions, depth + 1U)
                  : expr.getDef();
}

auto ConditionPass::evaluateBitOr(const Op& expr, Conditions conditions, usize depth) -> SsaDef {
  for (uint32t i = 0U; i < expr.getFirstLiteralOperandIndex(); i++) {
    const Op& oldArg = m_builder->getOpForOperand(expr, i);
    const Op& newArg = m_builder->getOp(evaluateOp(oldArg, conditions, depth + 1U));

    if (newArg.isConstant() && newArg.getOperand(0U).as<uint64t>() == 0U) {
      return expr.getOperand(i ^ 1U).as<SsaDef>();
    }
  }

  return expr.getDef();
}

auto ConditionPass::evaluateOp(const Op& expr, Conditions conditions, usize depth) -> SsaDef {
  if (depth > kMaxRecursionDepth) {
    return expr.getDef();
  }

  if (expr.getType() == ScalarType::kBool) {
    const SsaDef Def = evaluateBool(expr, conditions);

    if (Def != expr.getDef()) {
      return Def;
    }
  }

  switch (expr.getOpCode()) {
    case OpCode::kIOr   : return evaluateBitOr(expr, conditions, depth);
    case OpCode::kSelect: return evaluateSelect(expr, conditions, depth);
    default             : return expr.getDef();
  }
}

auto ConditionPass::rewriteOp(const Op& base, const Op& expr, Conditions conditions, usize depth)
  -> SsaDef {
  const SsaDef Def = evaluateOp(expr, conditions, depth);

  if (Def != expr.getDef()) {
    return Def;
  }

  if (!isOnlyUse(*m_builder, expr.getDef(), base.getDef()) || depth > kMaxRecursionDepth) {
    return expr.getDef();
  }

  if (expr.isDeclarative() || expr.getOpCode() == OpCode::kPhi) {
    return expr.getDef();
  }

  // Recursively rewrite operands
  bool progress = false;
  Op   newOp    = expr;

  for (uint32t i = 0U; i < expr.getFirstLiteralOperandIndex(); i++) {
    const Op&    arg    = m_builder->getOpForOperand(expr, i);
    const SsaDef NewArg = rewriteOp(expr, arg, conditions, depth);

    if (NewArg != arg.getDef()) {
      newOp.setOperand(i, NewArg);
      progress = true;
    }
  }

  return progress ? m_builder->addAfter(expr.getDef(), dakt::move(newOp)) : expr.getDef();
}

auto ConditionPass::handleSelect(Builder::Iterator op) -> dakt::optional<Builder::Iterator> {
  bool progress      = false;
  Op   newOp         = *op;

  // Rewrite operands with the the assumption that the selector is true on the left side and false
  // on the right side.
  const Op& selector = m_builder->getOpForOperand(*op, 0U);

  for (uint32t i = 1U; i <= 2U; i++) {
    const Condition Selected = makeCondition(selector, i == 1U);
    const Op&       arg      = m_builder->getOpForOperand(*op, i);
    const SsaDef    NewArg   = rewriteOp(*op, arg, dakt::span(&Selected, 1U), 0U);

    if (NewArg != arg.getDef()) {
      newOp.setOperand(i, NewArg);
      progress = true;
    }
  }

  if (!progress) {
    return dakt::nullopt;
  }

  m_builder->rewriteOp(op->getDef(), dakt::move(newOp));
  return ++op;
}

auto ConditionPass::handleBooleanOp(Builder::Iterator op) -> dakt::optional<Builder::Iterator> {
  bool progress = false;
  Op   newOp    = *op;

  for (uint32t i = 0U; i < 2U; i++) {
    // Gather conditions from the other operand as already rewritten in newOp, not from the original
    // instruction. Otherwise both operands get simplified based on each other's original value, and
    // duplicate conditions such as a = (x != 0), b = (x != 0), a && b would be optimized to true.
    const Op&           arg = m_builder->getOpForOperand(newOp, i);
    const ConditionList Conditions =
      gatherConditions(op->getOpCode(), newOp.getOperand(i ^ 1U).as<SsaDef>());

    const SsaDef NewArg = rewriteOp(*op, arg, dakt::span(Conditions), 0U);

    if (NewArg != arg.getDef()) {
      newOp.setOperand(i, NewArg);
      progress = true;
    }
  }

  if (!progress) {
    return resolveRangeCompare(op);
  }

  m_builder->rewriteOp(op->getDef(), dakt::move(newOp));
  return ++op;
}

auto ConditionPass::gatherConditions(OpCode opCode, SsaDef operand) const -> ConditionList {
  ConditionList                          conditions;
  SmallVector<SsaDef, kMaxEmbeddedStack> stack;
  stack.push_back(operand);

  while (!stack.empty()) {
    const Op& next = m_builder->getOp(stack.back());
    stack.pop_back();

    // For BAnd, if the condition is false, the entire expression evaluates to false, so we can fold
    // it to true in all other subexpressions. Similarly, for BOr, if any given condition is true,
    // the expression evaluates to true, and any other subexpression will only affect the result if
    // the condition itself is false.
    conditions.push_back(makeCondition(next, opCode == OpCode::kBAnd));

    if (next.getOpCode() == opCode) {
      stack.push_back(next.getOperand(0U).as<SsaDef>());
      stack.push_back(next.getOperand(1U).as<SsaDef>());
    }
  }

  return conditions;
}

auto ConditionPass::resolveRangeCompare(Builder::Iterator op) -> dakt::optional<Builder::Iterator> {
  if (op->getOpCode() != OpCode::kBOr) {
    return dakt::nullopt;
  }

  RangeList ranges = gatherCompareRanges(op->getDef());

  // Sort ranges in such a way that we can trivially merge them
  dakt::ranges::sort(ranges, [](const CompareRange& a, const CompareRange& b) -> bool {
    return a.def != b.def ? a.def < b.def : a.min < b.min;
  });

  // If there is nothing to merge, exit immediately to not incorrectly report progress
  if (!canMergeRanges(ranges)) {
    return dakt::nullopt;
  }

  // Compact adjacent ranges and emit range checks
  SsaDef result;

  while (!ranges.empty()) {
    CompareRange range = ranges.back();
    ranges.pop_back();

    while (!ranges.empty()) {
      const auto Merged = range.merge(ranges.back());

      if (!Merged) {
        break;
      }

      range = *Merged;
      ranges.pop_back();
    }

    const SsaDef Cond = emitCompareRange(op->getDef(), range);

    result = result ? m_builder->addBefore(op->getDef(),
                                           Op::makeBOr(Type(ScalarType::kBool), result, Cond))
                    : Cond;
  }

  return m_builder->iter(m_builder->rewriteDef(op->getDef(), result));
}

auto ConditionPass::gatherCompareRanges(SsaDef root) const -> RangeList {
  RangeList                              ranges;
  SmallVector<SsaDef, kMaxEmbeddedStack> stack;
  stack.push_back(root);

  while (!stack.empty()) {
    const Op& next = m_builder->getOp(stack.back());
    stack.pop_back();

    if (next.getOpCode() != OpCode::kBOr) {
      CompareRange& range = ranges.emplace_back(makeCompareRange(next));
      range.isOnlyUse     = m_builder->getUseCount(next.getDef()) == 1U;
      continue;
    }

    for (uint32t i = 0U; i < next.getFirstLiteralOperandIndex(); i++) {
      const Op& arg = m_builder->getOpForOperand(next, i);

      if (isOnlyUse(*m_builder, arg.getDef(), next.getDef())) {
        stack.push_back(arg.getDef());
      } else {
        ranges.push_back(makeCompareRange(arg));
      }
    }
  }

  return ranges;
}

auto ConditionPass::canMergeRanges(dakt::span<const CompareRange> ranges) -> bool {
  for (usize i = 1U; i < ranges.size(); i++) {
    const auto Range = ranges[i].merge(ranges[i - 1U]);

    // Only merge if we can actually save some instructions. Boolean or is most likely cheap anyway,
    // so reuse that if possible.
    if (Range
        && Range->isValid()
        && (Range->max - Range->min >= kMinRangeDistance || Range->isOnlyUse)) {
      return true;
    }
  }

  return false;
}

auto ConditionPass::emitCompareRange(SsaDef ref, const CompareRange& range) -> SsaDef {
  if (!range.isValid()) {
    return range.def;
  }

  const Type      Bool(ScalarType::kBool);
  const BasicType ValueType = m_builder->getOp(range.def).getType().getBaseType(0U);

  if (range.min == range.max) {
    return m_builder->addBefore(
      ref, Op::makeIEq(Bool, range.def, makeTypedConstant(*m_builder, ValueType, range.min)));
  }

  const auto   MaxValue = util::lowBits<uint64t>(bitWidth(ValueType.getBaseType()));

  const SsaDef LowerCheck =
    range.min > 0U
      ? m_builder->addBefore(
          ref, Op::makeUGe(Bool, range.def, makeTypedConstant(*m_builder, ValueType, range.min)))
      : m_builder->makeConstant(true);

  const SsaDef UpperCheck =
    range.max < MaxValue
      ? m_builder->addBefore(
          ref,
          Op::makeULt(Bool, range.def, makeTypedConstant(*m_builder, ValueType, range.max + 1U)))
      : m_builder->makeConstant(true);

  return m_builder->addBefore(ref, Op::makeBAnd(Bool, LowerCheck, UpperCheck));
}

auto ConditionPass::makeCompareRange(const Op& op) const -> CompareRange {
  const OpCode Code = op.getOpCode();

  switch (Code) {
    case OpCode::kBAnd: return intersectCompareRanges(op);

    case OpCode::kIEq :
    case OpCode::kULt :
    case OpCode::kULe :
    case OpCode::kUGt :
    case OpCode::kUGe : break;

    default           : return {.def = op.getDef()};
  }

  const Op&       bound     = m_builder->getOpForOperand(op, 1U);
  const BasicType ValueType = bound.getType().getBaseType(0U);

  if (!bound.isConstant() || !ValueType.isUnsignedIntType()) {
    return {.def = op.getDef()};
  }

  const auto Value    = bound.getOperand(0U).as<uint64t>();
  const auto MaxValue = util::lowBits<uint64t>(bitWidth(ValueType.getBaseType()));

  // These are never true, and have no range
  if ((Code == OpCode::kULt && Value == 0U) || (Code == OpCode::kUGt && Value == MaxValue)) {
    return {.def = op.getDef()};
  }

  CompareRange range = {
   .def = op.getOperand(0U).as<SsaDef>(), .min = 0U, .max = dakt::numeric_limits<uint64t>::max()};

  if (Code == OpCode::kIEq || Code == OpCode::kUGe || Code == OpCode::kUGt) {
    range.min = Code == OpCode::kUGt ? Value + 1U : Value;
  }

  if (Code == OpCode::kIEq || Code == OpCode::kULe || Code == OpCode::kULt) {
    range.max = Code == OpCode::kULt ? Value - 1U : Value;
  }

  return range;
}

auto ConditionPass::intersectCompareRanges(const Op& op) const -> CompareRange {
  const CompareRange A   = makeCompareRange(m_builder->getOpForOperand(op, 0U));
  const CompareRange B   = makeCompareRange(m_builder->getOpForOperand(op, 1U));

  const uint64t      Min = dakt::max(A.min, B.min);
  const uint64t      Max = dakt::min(A.max, B.max);

  if (A.def != B.def || Min > Max) {
    return {.def = op.getDef()};
  }

  return {.def = A.def, .min = Min, .max = Max};
}

auto ConditionPass::makeCondition(const Op& cond, bool value) -> Condition {
  if (cond.getOpCode() == OpCode::kBNot) {
    return {.def = cond.getOperand(0U).as<SsaDef>(), .value = !value};
  }

  return {.def = cond.getDef(), .value = value};
}

auto ConditionPass::CompareRange::merge(const CompareRange& other) const noexcept
  -> dakt::optional<CompareRange> {
  // Need to be careful to avoid overflows here
  const bool bIsBelow = other.min > max && other.min == max + 1U;
  const bool bIsAbove = min > other.max && min == other.max + 1U;

  if (def != other.def || (!bIsBelow && !bIsAbove)) {
    return dakt::nullopt;
  }

  return CompareRange{.def       = def,
                      .isOnlyUse = isOnlyUse || other.isOnlyUse,
                      .min       = dakt::min(min, other.min),
                      .max       = dakt::max(max, other.max)};
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
