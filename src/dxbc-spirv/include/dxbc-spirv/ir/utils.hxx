/// @file utils.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Helpers for control flow, constants and vectors in the intermediate representation
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_UTILS_HXX
#define SWVK_DXBC_SPIRV_IR_UTILS_HXX

#include <core/config>

#include <cassert>
#include <span>
#include <type_traits>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @returns Whether an instruction is a branch
[[nodiscard]] constexpr auto isBranchInstruction(OpCode opCode) noexcept -> bool {
  return opCode
         == OpCode::kBranch
         || opCode
         == OpCode::kBranchConditional
         || opCode
         == OpCode::kSwitch;
}

/// @returns Whether an instruction terminates a block
[[nodiscard]] constexpr auto isBlockTerminator(OpCode opCode) noexcept -> bool {
  return isBranchInstruction(opCode) || opCode == OpCode::kReturn || opCode == OpCode::kUnreachable;
}

/// @brief Calls a function with every target block of an instruction
///
/// Does nothing for an instruction that is not a branch.
template <typename Proc> void forEachBranchTarget(const Op& op, const Proc& proc) {
  switch (op.getOpCode()) {
    case OpCode::kBranch: proc(op.getOperand(0U).as<SsaDef>()); break;

    case OpCode::kBranchConditional:
      proc(op.getOperand(1U).as<SsaDef>());
      proc(op.getOperand(2U).as<SsaDef>());
      break;

    case OpCode::kSwitch:
      // The default block, then pairs of value and block
      for (uint32t i = 1U; i < op.getOperandCount(); i += 2U) {
        proc(op.getOperand(i).as<SsaDef>());
      }
      break;

    default: break;
  }
}

/// @brief Calls a function with every pair of block and value of a phi
template <typename Proc> void forEachPhiOperand(const Op& op, const Proc& proc) {
  assert(op.getOpCode() == OpCode::kPhi);

  for (uint32t i = 0U; i < op.getOperandCount(); i += 2U) {
    proc(op.getOperand(i).as<SsaDef>(), op.getOperand(i + 1U).as<SsaDef>());
  }
}

/// @returns Label of the block that contains an instruction, or a null definition
[[nodiscard]] auto findContainingBlock(const Builder& builder, SsaDef def) -> SsaDef;

/// @brief Removes an instruction if it has no users
/// @returns Whether it was removed. If so, the definition is the one of the next instruction,
///          otherwise it is @p def.
auto removeIfUnused(Builder& builder, SsaDef def) -> dakt::pair<bool, SsaDef>;

/// @returns Whether @p use is the only user of an instruction, not counting declarations such as
///          debug names
[[nodiscard]] auto isOnlyUse(const Builder& builder, SsaDef def, SsaDef use) -> bool;

/// @brief Replaces a block in all phis
/// @param newBlock The replacement. If null, the block is removed from the phis.
void rewriteBlockInPhiUses(Builder& builder, SsaDef oldBlock, SsaDef newBlock);

/// @brief Replaces a block in the phis of one block
/// @param targetBlock Block that contains the phis
/// @param newBlock The replacement. If null, the block is removed from the phis.
void rewriteBlockInPhiUsesInBlock(Builder& builder,
                                  SsaDef   targetBlock,
                                  SsaDef   oldBlock,
                                  SsaDef   newBlock);

/// @returns The type that a type is extended to in consume operations: 32 bits for everything that
///          is smaller
[[nodiscard]] auto normalizeTypeForConsume(ScalarType type) -> ScalarType;
[[nodiscard]] auto normalizeTypeForConsume(BasicType type) -> BasicType;

/// @brief Converts a constant with the semantics of the @c Convert instructions
[[nodiscard]] auto convertConstant(const Op& op, BasicType dstType) -> Op;

/// @brief Converts a constant with the semantics of the @c Cast instruction
[[nodiscard]] auto castConstant(const Op& op, BasicType dstType) -> Op;

/// @brief Converts a constant with the semantics of the @c ConsumeAs instruction
[[nodiscard]] auto consumeConstant(const Op& op, BasicType dstType) -> Op;

/// @brief Creates a vector with the same scalar in every component of a write mask
auto broadcastScalar(Builder& builder, SsaDef def, util::WriteMask mask) -> SsaDef;

/// @brief Applies a swizzle to a vector, or broadcasts a scalar
/// @param writeMask Components of the swizzle that the result has
auto swizzleVector(Builder& builder, SsaDef value, util::Swizzle swizzle, util::WriteMask writeMask)
  -> SsaDef;

/// @brief Creates a vector from the swizzled components of another one
/// @param type Result type
/// @param components Components that the swizzle refers to
/// @param mask Components of the swizzle that the result has. If there is only one, it is
///             broadcast to all components of the result.
auto composite(Builder&                 builder,
               BasicType                type,
               dakt::span<const SsaDef> components,
               util::Swizzle            swizzle,
               util::WriteMask          mask) -> SsaDef;

/// @brief Creates a vector from scalars
/// @returns The vector, the scalar if there is only one, or a null definition if there are none
auto buildVector(Builder& builder, ScalarType scalarType, dakt::span<const SsaDef> scalars)
  -> SsaDef;

/// @brief Reads a component of a vector. A scalar is returned as it is.
auto extractFromVector(Builder& builder, SsaDef def, uint32t component) -> SsaDef;

/// @brief Replaces a component of a vector. A scalar is replaced as a whole.
auto insertIntoVector(Builder& builder, SsaDef def, uint32t component, SsaDef value) -> SsaDef;

/// @returns Whether the components of a type have 64 bits
[[nodiscard]] constexpr auto is64BitType(BasicType type) noexcept -> bool {
  return type.getBaseType()
         == ScalarType::kF64
         || type.getBaseType()
         == ScalarType::kU64
         || type.getBaseType()
         == ScalarType::kI64;
}

/// @returns Vector type for a write mask. A 64-bit component takes two components of the mask.
[[nodiscard]] constexpr auto makeVectorType(ScalarType type, util::WriteMask mask) noexcept
  -> BasicType {
  const uint32t Count = util::componentCount(mask);
  return BasicType(type, is64BitType(BasicType(type)) ? Count / 2U : Count);
}

/// @returns Literal operand of a given type for a number
template <typename T>
  requires dakt::is_arithmetic_v<T>
[[nodiscard]] constexpr auto makeLiteral(ScalarType type, T value) noexcept -> Operand {
  switch (type) {
    case ScalarType::kBool   : return Operand(static_cast<bool>(value));
    case ScalarType::kU8     : return Operand(static_cast<uint8t>(value));
    case ScalarType::kU16    : return Operand(static_cast<uint16t>(value));
    case ScalarType::kUnknown:
    case ScalarType::kMinU16 :
    case ScalarType::kU32    : return Operand(static_cast<uint32t>(value));
    case ScalarType::kU64    : return Operand(static_cast<uint64t>(value));
    case ScalarType::kI8     : return Operand(static_cast<int8t>(value));
    case ScalarType::kI16    : return Operand(static_cast<int16t>(value));
    case ScalarType::kMinI16 :
    case ScalarType::kI32    : return Operand(static_cast<int32t>(value));
    case ScalarType::kI64    : return Operand(static_cast<int64t>(value));
    case ScalarType::kF16    : return Operand(Float16(static_cast<float>(value)));
    case ScalarType::kMinF16 :
    case ScalarType::kF32    : return Operand(static_cast<float>(value));
    case ScalarType::kF64    : return Operand(static_cast<double>(value));
    default                  : break;
  }

  assert(false);
  return {};
}

/// @brief Adds a constant that has the same value in every component
template <typename T>
  requires dakt::is_arithmetic_v<T>
auto makeTypedConstant(Builder& builder, BasicType type, T value) -> SsaDef {
  Op            op(OpCode::kConstant, Type(type));
  const Operand Scalar = makeLiteral(type.getBaseType(), value);

  for (uint32t i = 0U; i < type.getVectorSize(); i++) {
    op.addOperand(Scalar);
  }

  return builder.add(dakt::move(op));
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_UTILS_HXX
