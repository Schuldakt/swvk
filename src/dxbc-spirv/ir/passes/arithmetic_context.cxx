/// @file arithmetic_context.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief State and helpers that the parts of the arithmetic pass share
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <optional>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

ArithmeticContext::ArithmeticContext(Builder& builder)
    : m_builder(&builder) {
  for (const Op& op : builder.getDeclarations()) {
    if (op.getOpCode() != OpCode::kSetFpMode) {
      continue;
    }

    switch (scalarTypeOf(op)) {
      case ScalarType::kF16: m_fp16_flags = op.getFlags(); break;
      case ScalarType::kF32: m_fp32_flags = op.getFlags(); break;
      case ScalarType::kF64: m_fp64_flags = op.getFlags(); break;
      default              : break;
    }
  }
}

auto ArithmeticContext::allOperandsConstant(const Op& op) const -> bool {
  for (uint32t i = 0U; i < op.getFirstLiteralOperandIndex(); i++) {
    if (!operand(op, i).isConstant()) {
      return false;
    }
  }

  return true;
}

auto ArithmeticContext::isConstantSelect(const Op& op) const -> bool {
  return op.getOpCode()
         == OpCode::kSelect
         && operand(op, 1U).isConstant()
         && operand(op, 2U).isConstant()
         && op.getOperand(1U)
         != op.getOperand(2U);
}

auto ArithmeticContext::isFloatSelect(const Op& op) const -> bool {
  return op.getOpCode()
         == OpCode::kSelect
         && (isFloatZero(operand(op, 1U)) || isFloatZero(operand(op, 2U)));
}

auto ArithmeticContext::getFpFlags(const Op& op) const -> OpFlags {
  const OpFlags Flags = op.getFlags();

  if (Flags.test(OpFlag::kPrecise)) {
    return Flags;
  }

  switch (scalarTypeOf(op)) {
    case ScalarType::kF16: return Flags | m_fp16_flags;
    case ScalarType::kF32: return Flags | m_fp32_flags;
    case ScalarType::kF64: return Flags | m_fp64_flags;
    default              : return Flags;
  }
}

auto ArithmeticContext::getBuiltInInput(const Op& op) const -> dakt::optional<BuiltIn> {
  if (op.getOpCode() != OpCode::kInputLoad) {
    return dakt::nullopt;
  }

  const Op& decl = operand(op, 0U);

  if (decl.getOpCode() != OpCode::kDclInputBuiltIn) {
    return dakt::nullopt;
  }

  return decl.getOperand(1U).as<BuiltIn>();
}

auto getConstantAsUint(const Op& op, uint32t index) -> uint64t {
  assert(op.isConstant());

  switch (scalarTypeOf(op)) {
    case ScalarType::kU8:
    case ScalarType::kI8 : return op.getOperand(index).as<uint8t>();

    case ScalarType::kU16:
    case ScalarType::kI16: return op.getOperand(index).as<uint16t>();

    case ScalarType::kU32:
    case ScalarType::kI32: return op.getOperand(index).as<uint32t>();

    case ScalarType::kU64:
    case ScalarType::kI64: return op.getOperand(index).as<uint64t>();

    default              : break;
  }

  assert(false);
  return 0U;
}

auto getConstantAsSint(const Op& op, uint32t index) -> int64t {
  assert(op.isConstant());

  switch (scalarTypeOf(op)) {
    case ScalarType::kU8:
    case ScalarType::kI8 : return op.getOperand(index).as<int8t>();

    case ScalarType::kU16:
    case ScalarType::kI16: return op.getOperand(index).as<int16t>();

    case ScalarType::kU32:
    case ScalarType::kI32: return op.getOperand(index).as<int32t>();

    case ScalarType::kU64:
    case ScalarType::kI64: return op.getOperand(index).as<int64t>();

    default              : break;
  }

  assert(false);
  return 0;
}

auto getConstantAsFloat(const Op& op, uint32t index) -> double {
  assert(op.isConstant());

  const Operand Literal = op.getOperand(index);

  switch (scalarTypeOf(op)) {
    case ScalarType::kU8:
    case ScalarType::kU16:
    case ScalarType::kU32:
    case ScalarType::kU64: return static_cast<double>(getConstantAsUint(op, index));

    case ScalarType::kI8 :
    case ScalarType::kI16:
    case ScalarType::kI32:
    case ScalarType::kI64: return static_cast<double>(getConstantAsSint(op, index));

    case ScalarType::kF16: return static_cast<double>(Literal.as<Float16>());
    case ScalarType::kF32: return Literal.as<float>();
    case ScalarType::kF64: return Literal.as<double>();

    default              : break;
  }

  assert(false);
  return 0.0;
}

auto getBitFieldSize(const Op& count) -> uint64t {
  // Direct3D only uses the lowest five bits. A larger count is not optimized, but the shift must be
  // valid.
  constexpr uint64t kMaxShift = 63U;
  return uint64t{1U} << (count.getOperand(0U).as<uint64t>() & kMaxShift);
}

auto checkIntTypeCompatibility(const Type& a, const Type& b) -> bool {
  if (!a.isBasicType() || !b.isBasicType()) {
    return false;
  }

  const BasicType TypeA = a.getBaseType(0U);
  const BasicType TypeB = b.getBaseType(0U);

  return TypeA.isIntType()
         && TypeB.isIntType()
         && !TypeA.isMinPrecisionType()
         && !TypeB.isMinPrecisionType()
         && TypeA.isSignedIntType()
         != TypeB.isSignedIntType()
         && TypeA.byteAlignment()
         == TypeB.byteAlignment()
         && TypeA.getVectorSize()
         == TypeB.getVectorSize();
}

auto invertCompare(OpCode opCode) -> OpCode {
  switch (opCode) {
    case OpCode::kBEq: return OpCode::kBNe;
    case OpCode::kBNe: return OpCode::kBEq;

    case OpCode::kFEq: return OpCode::kFNe;
    case OpCode::kFNe: return OpCode::kFEq;
    case OpCode::kFGt: return OpCode::kFLe;
    case OpCode::kFLe: return OpCode::kFGt;
    case OpCode::kFGe: return OpCode::kFLt;
    case OpCode::kFLt: return OpCode::kFGe;

    case OpCode::kIEq: return OpCode::kINe;
    case OpCode::kINe: return OpCode::kIEq;
    case OpCode::kSGt: return OpCode::kSLe;
    case OpCode::kSLe: return OpCode::kSGt;
    case OpCode::kSGe: return OpCode::kSLt;
    case OpCode::kSLt: return OpCode::kSGe;
    case OpCode::kUGt: return OpCode::kULe;
    case OpCode::kULe: return OpCode::kUGt;
    case OpCode::kUGe: return OpCode::kULt;
    case OpCode::kULt: return OpCode::kUGe;

    default          : return OpCode::kUnknown;
  }
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
