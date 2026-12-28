/// @file arithmetic_context.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief State and helpers that the parts of the arithmetic pass share
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_ARITHMETIC_CONTEXT_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_ARITHMETIC_CONTEXT_HXX

#include <core/config>

#include <concepts>
#include <optional>
#include <type_traits>
#include <unordered_set>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Instruction to continue with after a transform, or nothing if it did not apply
///
/// A null definition stands for the end of the code.
using ArithmeticProgress = dakt::optional<SsaDef>;

/// @brief Edits the instructions of a shader for the arithmetic pass
///
/// Every transform is a function that takes the context and an instruction. The instruction must
/// not be used after it was replaced.
class ArithmeticContext {
  public:
    explicit ArithmeticContext(Builder& builder DAKTLIB_LIFETIMEBOUND);

    [[nodiscard]] auto builder() const noexcept -> Builder& { return *m_builder; }

    [[nodiscard]] auto getOp(SsaDef def) const -> const Op& { return m_builder->getOp(def); }

    /// @returns Instruction that an operand refers to
    [[nodiscard]] auto operand(const Op& op, uint32t index) const -> const Op& {
      return m_builder->getOpForOperand(op, index);
    }

    /// @returns Whether all operands that are not literals are constants
    [[nodiscard]] auto allOperandsConstant(const Op& op) const -> bool;

    /// @returns Whether an instruction selects between two different constants
    [[nodiscard]] auto isConstantSelect(const Op& op) const -> bool;

    /// @returns Whether an instruction selects between a value and a floating-point zero
    [[nodiscard]] auto isFloatSelect(const Op& op) const -> bool;

    /// @returns Whether @p user is the only user of an instruction
    [[nodiscard]] auto isOnlyUse(const Op& op, const Op& user) const -> bool {
      return ir::isOnlyUse(*m_builder, op.getDef(), user.getDef());
    }

    /// @returns Flags of an instruction, together with those of the float mode for its type
    [[nodiscard]] auto getFpFlags(const Op& op) const -> OpFlags;

    [[nodiscard]] auto hasFpFlag(const Op& op, OpFlag flag) const -> bool {
      return getFpFlags(op).test(flag);
    }

    [[nodiscard]] auto isPrecise(const Op& op) const -> bool {
      return hasFpFlag(op, OpFlag::kPrecise);
    }

    /// @returns The built-in that an instruction loads, if it does
    [[nodiscard]] auto getBuiltInInput(const Op& op) const -> dakt::optional<BuiltIn>;

    /// @brief Adds an instruction before another one
    auto insert(const Op& ref, Op op) -> SsaDef {
      return m_builder->addBefore(ref.getDef(), dakt::move(op));
    }

    /// @brief Replaces an instruction with an existing one
    auto replace(const Op& op, SsaDef def) -> ArithmeticProgress {
      return m_builder->rewriteDef(op.getDef(), def);
    }

    /// @brief Rewrites an instruction, and looks at it again
    auto rewrite(const Op& op, Op newOp) -> ArithmeticProgress {
      const SsaDef Def = op.getDef();
      m_builder->rewriteOp(Def, dakt::move(newOp));
      return Def;
    }

    /// @brief Rewrites an instruction, and continues with an earlier one
    auto rewrite(const Op& op, Op newOp, SsaDef next) -> ArithmeticProgress {
      m_builder->rewriteOp(op.getDef(), dakt::move(newOp));
      return next;
    }

    void markVisited(SsaDef block) { m_visited_blocks.insert(block); }

    /// @returns Whether the pass has already processed a block
    [[nodiscard]] auto isVisited(SsaDef block) const -> bool {
      return m_visited_blocks.contains(block);
    }

  private:
    Builder*                    m_builder = nullptr;

    OpFlags                     m_fp16_flags;
    OpFlags                     m_fp32_flags;
    OpFlags                     m_fp64_flags;

    dakt::unordered_set<SsaDef> m_visited_blocks;
};

/// @returns An instruction whose operands are all definitions
template <dakt::same_as<SsaDef>... Args>
[[nodiscard]] auto makeOp(OpCode opCode, const Type& type, OpFlags flags, Args... args) -> Op {
  Op op(opCode, type);
  op.setFlags(flags).addOperands(args...);
  return op;
}

/// @returns Scalar component type of an instruction
[[nodiscard]] inline auto scalarTypeOf(const Op& op) -> ScalarType {
  return op.getType().getBaseType(0U).getBaseType();
}

/// @returns Whether an instruction is a constant with the given value in every component
template <typename T>
  requires dakt::is_arithmetic_v<T>
[[nodiscard]] auto isConstantValue(const Op& op, T value) -> bool {
  if (!op.isConstant()) {
    return false;
  }

  const Operand Literal = makeLiteral(scalarTypeOf(op), value);

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    if (op.getOperand(i) != Literal) {
      return false;
    }
  }

  return true;
}

/// @returns Whether an instruction is a floating-point zero with any sign
[[nodiscard]] inline auto isFloatZero(const Op& op) -> bool {
  return isConstantValue(op, 0.0) || isConstantValue(op, -0.0);
}

// Component of a constant. Integers are extended to 64 bits based on the size of their type;
// whether the type is signed does not matter.
[[nodiscard]] auto getConstantAsUint(const Op& op, uint32t index) -> uint64t;
[[nodiscard]] auto getConstantAsSint(const Op& op, uint32t index) -> int64t;
[[nodiscard]] auto getConstantAsFloat(const Op& op, uint32t index) -> double;

/// @returns Number of values that a bit field with a constant size can have
[[nodiscard]] auto getBitFieldSize(const Op& count) -> uint64t;

/// @returns Whether two types are the signed and unsigned variant of the same integer type
[[nodiscard]] auto checkIntTypeCompatibility(const Type& a, const Type& b) -> bool;

/// @returns Opcode of the comparison that is true exactly if the given one is false, not
/// considering
///          NaN, or an unknown opcode if the given one is not a comparison
[[nodiscard]] auto invertCompare(OpCode opCode) -> OpCode;

// Transforms. These are in the order in which the pass tries them.

/// @brief Evaluates instructions whose operands are constant
auto foldConstants(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;

/// @brief Moves constant operands to the right, and orders other ones to help eliminate duplicates
auto reorderOperands(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;

/// @brief Simplifies instructions based on how their operands are computed
auto resolveIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;

// Parts of resolveIdentity
auto resolveArithmeticIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;
auto resolveBoolIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;
auto resolveCompareIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;
auto resolveSelectIdentity(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;

/// @brief Evaluates comparisons of built-ins that have a known range
auto resolveBuiltInCompare(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;

/// @brief Moves instructions into the operands of a select that they use
auto foldIntoSelect(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;

/// @brief Merges select instructions with the same condition that an instruction uses
auto mergeSelects(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;

/// @brief Eliminates casts between signed and unsigned integers
auto resolveIntSign(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;

/// @brief Merges two conversions to 16-bit floats that are packed into one integer
auto vectorizeF32ToF16(ArithmeticContext& ctx, const Op& op) -> ArithmeticProgress;

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_ARITHMETIC_CONTEXT_HXX
