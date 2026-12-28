/// @file lower_min16.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lowers minimum precision types to explicit types
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/lower_min16.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

void LowerMin16Pass::run() {
  auto iter = m_builder->begin();

  while (iter != m_builder->end()) {
    switch (iter->getOpCode()) {
      case OpCode::kConstant: iter = handleConstant(iter); break;
      case OpCode::kUndef   : iter = handleUndef(iter); break;
      default               : iter = handleOp(iter);
    }
  }
}

void LowerMin16Pass::runPass(Builder& builder, const Options& options) {
  LowerMin16Pass(builder, options).run();
}

auto LowerMin16Pass::handleConstant(Builder::Iterator op) -> Builder::Iterator {
  const Type ResolvedType = resolveType(op->getType());

  if (ResolvedType == op->getType()) {
    return ++op;
  }

  Op constant(OpCode::kConstant, ResolvedType);

  // Manually convert scalar operands as necessary
  const uint32t ScalarCount = op->getType().computeFlattenedScalarCount();

  for (uint32t i = 0U; i < ScalarCount; i++) {
    constant.addOperand(
      convertScalarConstant(op->getOperand(i), op->getType().resolveFlattenedType(i)));
  }

  // Replace previous constant with the converted one
  return m_builder->iter(m_builder->rewriteDef(op->getDef(), m_builder->add(dakt::move(constant))));
}

auto LowerMin16Pass::handleUndef(Builder::Iterator op) -> Builder::Iterator {
  const Type ResolvedType = resolveType(op->getType());

  if (ResolvedType == op->getType()) {
    return ++op;
  }

  return m_builder->iter(m_builder->rewriteDef(op->getDef(), m_builder->makeUndef(ResolvedType)));
}

auto LowerMin16Pass::handleOp(Builder::Iterator op) -> Builder::Iterator {
  m_builder->setOpType(op->getDef(), resolveType(op->getType()));
  return ++op;
}

auto LowerMin16Pass::convertScalarConstant(Operand srcValue, ScalarType srcType) const -> Operand {
  // Min precision constants use 32-bit literals
  switch (resolveScalarType(srcType)) {
    case ScalarType::kF16:
      return srcType != ScalarType::kF16 ? Operand(Float16(srcValue.as<float>())) : srcValue;
    case ScalarType::kU16: return Operand(srcValue.as<uint16t>());
    case ScalarType::kI16: return Operand(srcValue.as<int16t>());
    default              : return srcValue;
  }
}

auto LowerMin16Pass::resolveType(const Type& type) const -> Type {
  Type result;

  for (uint32t i = 0U; i < type.getStructMemberCount(); i++) {
    const BasicType Member = type.getBaseType(i);
    result.addStructMember(resolveScalarType(Member.getBaseType()), Member.getVectorSize());
  }

  for (uint32t i = 0U; i < type.getArrayDimensions(); i++) {
    result.addArrayDimension(type.getArraySize(i));
  }

  return result;
}

auto LowerMin16Pass::resolveScalarType(ScalarType type) const -> ScalarType {
  switch (type) {
    case ScalarType::kMinF10:
    case ScalarType::kMinF16: return m_options.enableFloat16 ? ScalarType::kF16 : ScalarType::kF32;
    case ScalarType::kMinI16: return m_options.enableInt16 ? ScalarType::kI16 : ScalarType::kI32;
    case ScalarType::kMinU16: return m_options.enableInt16 ? ScalarType::kU16 : ScalarType::kU32;
    default                 : return type;
  }
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
