/// @file propagate_types.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resolves the types of phis and selects from their operands
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/lower_consume.hxx>
#include <dxbc-spirv/ir/passes/propagate_types.hxx>
#include <dxbc-spirv/ir/utils.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// @returns Whether an instruction returns a number, as opposed to a label or a condition
auto isNumeric(const Op& op) -> bool {
  return op.getType().isBasicType() && op.getType().getBaseType(0U).isNumericType();
}

/// @returns Whether type inference has found a type
auto isResolved(BasicType type) -> bool {
  return !type.isVoidType() && !type.isUnknownType();
}

auto makeIntTypeSigned(BasicType type) -> BasicType {
  const auto Signed = [type]() -> ScalarType {
    switch (type.getBaseType()) {
      case ScalarType::kU8    : return ScalarType::kI8;
      case ScalarType::kU16   : return ScalarType::kI16;
      case ScalarType::kU32   : return ScalarType::kI32;
      case ScalarType::kU64   : return ScalarType::kI64;
      case ScalarType::kMinU16: return ScalarType::kMinI16;
      default                 : return type.getBaseType();
    }
  };

  return BasicType(Signed(), type.getVectorSize());
}

} // namespace

void PropagateTypesPass::runPass(Builder& builder) {
  PropagateTypesPass(builder).run();
}

void PropagateTypesPass::run() {
  // Gather phi and select instructions that produce an unknown result. The only other instructions
  // that may produce these are loads, and only stores may consume unknown values without returning
  // one, and we handle both those cases separately when determining resouce types.
  for (const Op& op : m_builder->getCode()) {
    if (op.getType().isBasicType()
        && op.getType().getBaseType(0U).isUnknownType()
        && (op.getOpCode() == OpCode::kPhi || op.getOpCode() == OpCode::kSelect)) {
      m_ops_to_resolve.push_back(op.getDef());
    }
  }

  // Resolve instructions until we can't infer any types anymore. This
  // will generally be the case for ops that only move memory around.
  bool progress = true;

  while (progress) {
    progress    = false;

    usize index = 0U;

    while (index < m_ops_to_resolve.size()) {
      if (resolveUnknownPhiSelect(m_builder->getOp(m_ops_to_resolve[index]))) {
        progress                = true;

        m_ops_to_resolve[index] = m_ops_to_resolve.back();
        m_ops_to_resolve.pop_back();
      } else {
        index++;
      }
    }
  }

  // For any unknown ops that remain, fall back to plain u32
  for (const SsaDef Def : m_ops_to_resolve) {
    const Op& op = m_builder->getOp(Def);
    rewriteResolvedOp(op,
                      BasicType(ScalarType::kU32, op.getType().getBaseType(0U).getVectorSize()));
  }

  // Get rid of the consume chains that we inevitably created
  LowerConsumePass::runResolveCastChainsPass(*m_builder);
}

auto PropagateTypesPass::resolveUnknownPhiSelect(const Op& op) -> bool {
  BasicType type = inferTypeFromOperands(op);

  // If we couldn't resolve the type based on its operands, back-propagate the one of its consumers
  if (!isResolved(type)) {
    type = inferTypeFromUses(op);
  }

  if (!isResolved(type)) {
    return false;
  }

  rewriteResolvedOp(op, type);
  return true;
}

auto PropagateTypesPass::inferTypeFromOperands(const Op& op) const -> BasicType {
  BasicType type;

  for (uint32t i = 0U; i < op.getFirstLiteralOperandIndex(); i++) {
    const Op& operand = m_builder->getOpForOperand(op, i);

    if (!operand.isDeclarative() && isNumeric(operand)) {
      type = resolveTypeForUnknownOp(type, inferOpType(operand.getDef()));
    }
  }

  return type;
}

auto PropagateTypesPass::inferTypeFromUses(const Op& op) const -> BasicType {
  BasicType type;

  for (const Op& use : m_builder->getUses(op.getDef())) {
    if (use.getOpCode() == OpCode::kConsumeAs) {
      type = resolveTypeForUnknownOp(type, inferOpType(use.getDef()));
    }
  }

  return type;
}

void PropagateTypesPass::rewriteResolvedOp(const Op& op, BasicType type) {
  // All ops that we support here expect all numeric operands to be of the same type. Blocks for phi
  // or conditions for select are implicitly ignored.
  Op newOp(op.getOpCode(), Type(type));
  newOp.setFlags(op.getFlags());

  for (uint32t i = 0U; i < op.getFirstLiteralOperandIndex(); i++) {
    const Op& operand = m_builder->getOpForOperand(op, i);
    newOp.addOperand(isNumeric(operand) ? consumeAs(operand.getDef(), type) : operand.getDef());
  }

  for (uint32t i = op.getFirstLiteralOperandIndex(); i < op.getOperandCount(); i++) {
    newOp.addOperand(op.getOperand(i));
  }

  // Insert rewritten op and consume it as the original type to maintain compatibility.
  // We will eliminate any newly created consume chains separately.
  const SsaDef NewDef = m_builder->addAfter(op.getDef(), dakt::move(newOp));
  m_builder->rewriteDef(op.getDef(), consumeAs(NewDef, op.getType().getBaseType(0U)));
}

auto PropagateTypesPass::consumeAs(SsaDef def, BasicType type) -> SsaDef {
  assert(def);

  const Op& op = m_builder->getOp(def);

  if (op.getType() == type) {
    return def;
  }

  if (op.isUndef()) {
    return m_builder->makeUndef(Type(type));
  }

  if (op.isConstant()) {
    return m_builder->add(consumeConstant(op, type));
  }

  // Insert the instruction after phis and any consume instructions we may have already inserted
  SsaDef ref = m_builder->getNext(def);

  while (m_builder->getOp(ref).getOpCode() == OpCode::kPhi) {
    ref = m_builder->getNext(ref);
  }

  while (m_builder->getOp(ref).getOpCode() == OpCode::kConsumeAs) {
    ref = m_builder->getNext(ref);
  }

  return m_builder->addBefore(ref, Op::makeConsumeAs(Type(type), def));
}

auto PropagateTypesPass::inferOpType(SsaDef def) const -> BasicType {
  const BasicType DefType = m_builder->getOp(def).getType().getBaseType(0U);

  // Follow consume chain all the way to the top
  while (m_builder->getOp(def).getOpCode() == OpCode::kConsumeAs) {
    def = m_builder->getOp(def).getOperand(0U).as<SsaDef>();
  }

  const BasicType ConsumedType = m_builder->getOp(def).getType().getBaseType(0U);
  return ConsumedType.isUnknownType() ? DefType : ConsumedType;
}

auto PropagateTypesPass::resolveTypeForUnknownOp(BasicType resolvedType, BasicType operandType)
  -> BasicType {
  // If the types are the same, or if the 'operand' type is void (e.g. a store), there's nothing to
  // do
  if (resolvedType == operandType || operandType.isVoidType()) {
    return resolvedType;
  }

  // Void is used as a starting point, so override it with the operand type immediately
  if (resolvedType.isVoidType()) {
    return operandType;
  }

  // Give up if vector sizes are weird. If any operand is unknown, propagate unknown so we don't
  // make any bad assumptions about the operand bit size.
  if (resolvedType.getVectorSize()
      != operandType.getVectorSize()
      || resolvedType.isUnknownType()
      || operandType.isUnknownType()) {
    return BasicType(ScalarType::kUnknown, resolvedType.getVectorSize());
  }

  // Use U32 fallback when mixing float and int types
  if (resolvedType.isFloatType() != operandType.isFloatType()) {
    return BasicType(ScalarType::kU32, resolvedType.getVectorSize());
  }

  // Prefer signed integer types for mixed-sign inputs
  if (resolvedType.isIntType() && resolvedType.isSignedIntType() != operandType.isSignedIntType()) {
    resolvedType = makeIntTypeSigned(resolvedType);
    operandType  = makeIntTypeSigned(operandType);
  }

  // Use the larger of the two types. Since we're only following consume
  // chains here, all types involved will be no larger than 32 bits.
  return resolvedType.byteSize() >= operandType.byteSize() ? resolvedType : operandType;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
