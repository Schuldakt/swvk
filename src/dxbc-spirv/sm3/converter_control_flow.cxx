/// @file converter_control_flow.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Conversion of Direct3D 9 control flow instructions
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/sm3/control_flow.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/log.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

using ir::BasicType;
using ir::Op;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;
using util::ComponentBit;
using util::Swizzle;
using util::WriteMask;

auto Converter::emitComparison(ir::Builder& builder, ComparisonMode mode, SsaDef a, SsaDef b)
  -> SsaDef {
  const Type Bool(ScalarType::kBool);

  switch (mode) {
    case ComparisonMode::kNever       : return builder.makeConstant(false);
    case ComparisonMode::kGreaterThan : return builder.add(Op::makeFGt(Bool, a, b));
    case ComparisonMode::kEqual       : return builder.add(Op::makeFEq(Bool, a, b));
    case ComparisonMode::kGreaterEqual: return builder.add(Op::makeFGe(Bool, a, b));
    case ComparisonMode::kLessThan    : return builder.add(Op::makeFLt(Bool, a, b));
    case ComparisonMode::kNotEqual    : return builder.add(Op::makeFNe(Bool, a, b));
    case ComparisonMode::kLessEqual   : return builder.add(Op::makeFLe(Bool, a, b));
    case ComparisonMode::kAlways      : return builder.makeConstant(true);
  }

  util::logWarn("Invalid comparison mode: '", static_cast<uint32t>(dakt::to_underlying(mode)), "'");
  return builder.makeConstant(true);
}

auto Converter::emitSrcComparison(ir::Builder& builder, const Instruction& op) -> SsaDef {
  const SsaDef A = loadSrc(builder, op, op.getSrc(0U), ComponentBit::kX, ScalarType::kF32);
  const SsaDef B = loadSrc(builder, op, op.getSrc(1U), ComponentBit::kX, ScalarType::kF32);
  return emitComparison(builder, op.getComparisonMode(), A, B);
}

auto Converter::loadCondition(ir::Builder& builder, const Instruction& op, const Operand& operand)
  -> SsaDef {
  const OperandModifier Modifier = operand.getModifier();

  if (Modifier != OperandModifier::kNone && Modifier != OperandModifier::kNot) {
    m_context.logOp(
      op, "Invalid modifier of a condition: ", static_cast<uint32t>(dakt::to_underlying(Modifier)));
    return {};
  }

  const SsaDef Value = loadRegister(
    builder, op, operand, operand.getSwizzle(m_context.info), ComponentBit::kX, ScalarType::kBool);

  return Modifier == OperandModifier::kNot
           ? builder.add(Op::makeBNot(Type(ScalarType::kBool), Value))
           : Value;
}

auto Converter::handleIf(ir::Builder& builder, const Instruction& op) -> bool {
  // DXVK ignores the modifier of a boolean operand, which takes the wrong branch for "if !b0"
  const SsaDef Condition = op.getOpCode() == OpCode::kIf ? loadCondition(builder, op, op.getSrc(0U))
                                                         : emitSrcComparison(builder, op);

  if (!Condition) {
    return false;
  }

  m_control_flow.push(builder.add(Op::makeScopedIf(SsaDef(), Condition)));
  return true;
}

auto Converter::handleElse(ir::Builder& builder, const Instruction& op) -> bool {
  const auto [pConstruct, Kind] = m_control_flow.getConstruct(builder);

  if (Kind != ir::OpCode::kScopedIf) {
    return m_context.logOpError(op, "'Else' occurred outside of 'If'.");
  }

  builder.add(Op::makeScopedElse(pConstruct->def));
  return true;
}

auto Converter::handleEndIf(ir::Builder& builder, const Instruction& op) -> bool {
  const auto [pConstruct, Kind] = m_control_flow.getConstruct(builder);

  if (Kind != ir::OpCode::kScopedIf) {
    return m_context.logOpError(op, "'EndIf' occurred outside of 'If'.");
  }

  endScopedIf(builder, pConstruct->def);
  m_control_flow.pop();
  return true;
}

auto Converter::handleBreak(ir::Builder& builder, const Instruction& op) -> bool {
  const SsaDef Loop = m_control_flow.getInnermostLoop(builder);

  if (!Loop) {
    return m_context.logOpError(op, "'Break' occurred outside of 'Loop' or 'Rep'.");
  }

  if (op.getOpCode() == OpCode::kBreak) {
    builder.add(Op::makeScopedLoopBreak(Loop));
    return true;
  }

  SsaDef condition;

  if (op.getOpCode() == OpCode::kBreakP) {
    // This is an instruction of its own and not a break with a predicate
    assert(op.getSrc(0U).getRegisterType() == RegisterType::kPredicate);
    // DXVK turns the predicate into a float if it is not negated, which is not a valid condition
    condition = loadCondition(builder, op, op.getSrc(0U));
  } else {
    condition = emitSrcComparison(builder, op);
  }

  if (!condition) {
    return false;
  }

  const SsaDef If = builder.add(Op::makeScopedIf(SsaDef(), condition));
  builder.add(Op::makeScopedLoopBreak(Loop));
  endScopedIf(builder, If);
  return true;
}

auto Converter::emitCountedLoop(ir::Builder& builder, SsaDef count) const -> SsaDef {
  const Type Uint(ScalarType::kU32);

  // The shader cannot see this counter, so it can change at any point of the loop
  const SsaDef Counter = builder.add(Op::makeDclTmp(Uint, m_context.entryPoint));
  builder.add(Op::makeTmpStore(Counter, count));

  const SsaDef Loop      = builder.add(Op::makeScopedLoop(SsaDef()));
  const SsaDef Remaining = builder.add(Op::makeTmpLoad(Uint, Counter));
  const SsaDef IsDone =
    builder.add(Op::makeIEq(Type(ScalarType::kBool), Remaining, builder.makeConstant(0U)));

  const SsaDef If = builder.add(Op::makeScopedIf(SsaDef(), IsDone));
  builder.add(Op::makeScopedLoopBreak(Loop));
  endScopedIf(builder, If);

  const SsaDef Next = builder.add(Op::makeISub(Uint, Remaining, builder.makeConstant(1U)));
  builder.add(Op::makeTmpStore(Counter, Next));
  return Loop;
}

void Converter::handleLoop(ir::Builder& builder, const Instruction& op) {
  const Operand& src = op.getSrc(0U);
  const Type     Int(ScalarType::kI32);

  assert(src.getModifier() == OperandModifier::kNone);

  const SsaDef Params = loadRegister(builder,
                                     op,
                                     src,
                                     src.getSwizzle(m_context.info),
                                     util::makeWriteMaskForComponents(3U),
                                     ScalarType::kI32);

  // The number of iterations is unsigned
  const SsaDef Count  = builder.add(
    Op::makeConsumeAs(Type(ScalarType::kU32), ir::extractFromVector(builder, Params, 0U)));
  const SsaDef Start   = ir::extractFromVector(builder, Params, 1U);
  const SsaDef Step    = ir::extractFromVector(builder, Params, 2U);

  // The loop counter cannot tell when the loop ends, since the step can be zero
  const SsaDef Counter = builder.add(Op::makeDclTmp(Int, m_context.entryPoint));
  builder.add(Op::makeTmpStore(Counter, Start));

  m_control_flow.push(
    {.def = emitCountedLoop(builder, Count), .loopCounter = Counter, .loopStep = Step});
}

auto Converter::handleEndLoop(ir::Builder& builder, const Instruction& op) -> bool {
  const auto [pConstruct, Kind] = m_control_flow.getConstruct(builder);

  if (Kind != ir::OpCode::kScopedLoop || !pConstruct->loopCounter) {
    return m_context.logOpError(
      op, "'EndLoop' occurred outside of 'Loop' or 'Loop' is straddling 'If'.");
  }

  const Type   Int(ScalarType::kI32);
  const SsaDef Counter = builder.add(Op::makeTmpLoad(Int, pConstruct->loopCounter));
  const SsaDef Next    = builder.add(Op::makeIAdd(Int, Counter, pConstruct->loopStep));
  builder.add(Op::makeTmpStore(pConstruct->loopCounter, Next));

  endScopedLoop(builder, pConstruct->def);
  m_control_flow.pop();
  return true;
}

void Converter::handleRep(ir::Builder& builder, const Instruction& op) {
  const Operand& src = op.getSrc(0U);

  assert(src.getModifier() == OperandModifier::kNone);

  const SsaDef Count = loadRegister(
    builder, op, src, src.getSwizzle(m_context.info), ComponentBit::kX, ScalarType::kU32);
  m_control_flow.push(emitCountedLoop(builder, Count));
}

auto Converter::handleEndRep(ir::Builder& builder, const Instruction& op) -> bool {
  const auto [pConstruct, Kind] = m_control_flow.getConstruct(builder);

  if (Kind != ir::OpCode::kScopedLoop) {
    return m_context.logOpError(op,
                                "'EndRep' occurred outside of 'Rep' or 'Rep' is straddling 'If'.");
  }

  endScopedLoop(builder, pConstruct->def);
  m_control_flow.pop();
  return true;
}

auto Converter::handleLabel(ir::Builder& builder, const Instruction& op) -> bool {
  if (op.getDst().getRegisterType() != RegisterType::kLabel) {
    return m_context.logOpError(op, "'Label' operand is not a label.");
  }

  builder.setCursor(m_registers.getOrDeclareLabel(builder, op.getDst()));
  return true;
}

auto Converter::handleCall(ir::Builder& builder, const Instruction& op) -> bool {
  if (op.getSrc(0U).getRegisterType() != RegisterType::kLabel) {
    return m_context.logOpError(op, "'Call' operand is not a label.");
  }

  const SsaDef Function = m_registers.getOrDeclareLabel(builder, op.getSrc(0U));
  const Op     Call     = Op::makeFunctionCall(Type(), Function);

  if (op.getOpCode() == OpCode::kCall) {
    builder.add(Call);
    return true;
  }

  const SsaDef Condition = loadCondition(builder, op, op.getSrc(1U));

  if (!Condition) {
    return false;
  }

  const SsaDef If = builder.add(Op::makeScopedIf(SsaDef(), Condition));
  builder.add(Call);
  endScopedIf(builder, If);
  return true;
}

void Converter::handleRet(ir::Builder& builder) {
  m_needs_wrapper = true;
  builder.add(Op::makeReturn());
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
