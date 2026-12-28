/// @file conditions.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Optimizes boolean conditions
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_CONDITIONS_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_CONDITIONS_HXX

#include <core/config>

#include <limits>
#include <optional>
#include <span>
#include <unordered_map>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to optimize boolean conditions in select ops as well as boolean ops
class ConditionPass {
  public:
    explicit ConditionPass(Builder& builder DAKTLIB_LIFETIMEBOUND);
    ~ConditionPass()                                       = default;

    ConditionPass(const ConditionPass&)                    = delete;
    ConditionPass(ConditionPass&&)                         = delete;
    auto operator=(const ConditionPass&) -> ConditionPass& = delete;
    auto operator=(ConditionPass&&) -> ConditionPass&      = delete;

    /// @brief Runs the pass
    /// @returns Whether any progress was made
    auto run() -> bool;

    /// @brief Creates and runs the pass. See @ref run.
    static auto runPass(Builder& builder) -> bool;

    /// @brief Checks whether two conditions can be true at the same time
    ///
    /// This is not exhaustive at all, only meant to check simple patterns such as
    /// a == 1 && a == 2.
    /// @returns False only if the two conditions cannot be true at the same time
    [[nodiscard]] static auto evaluateBooleanAnd(const Builder& builder, const Op& a, const Op& b)
      -> bool;

  private:
    /// @brief Condition that is known to have the given value
    struct Condition {
        SsaDef def;
        bool   value = false;
    };

    using Conditions = dakt::span<const Condition>;

    /// @brief Condition that is true if an unsigned integer is in a range
    ///
    /// If the range is not valid, the definition is an arbitrary condition instead.
    struct CompareRange {
        SsaDef def;
        /// Whether replacing the range gets rid of the instructions it was made from
        bool               isOnlyUse = false;
        uint64t            min       = dakt::numeric_limits<uint64t>::max();
        uint64t            max       = 0U;

        [[nodiscard]] auto isValid() const noexcept -> bool { return min <= max; }

        /// @returns The union of two adjacent ranges of the same value
        [[nodiscard]] auto merge(const CompareRange& other) const noexcept
          -> dakt::optional<CompareRange>;
    };

    static constexpr usize kMaxRecursionDepth     = 64U;
    static constexpr usize kMaxEmbeddedStack      = 64U;
    static constexpr usize kMaxEmbeddedConditions = 256U;

    /// Merging ranges with at least this distance between the bounds always saves instructions
    static constexpr uint64t kMinRangeDistance    = 3U;

    using ConditionList                           = SmallVector<Condition, kMaxEmbeddedConditions>;
    using RangeList    = SmallVector<CompareRange, kMaxEmbeddedConditions>;

    Builder* m_builder = nullptr;

    /// Values of all expressions seen during one evaluation. Avoids redundant evaluation if the
    /// result cannot be determined, or if an expression is used on both sides of a boolean op.
    dakt::unordered_map<SsaDef, dakt::optional<bool>> m_bool_ops;

    /// @brief Evaluates an expression under the assumption that some conditions are known
    /// @param depth Recursion depth. Has to be 0 for a new set of conditions.
    /// @returns The value, if it can be determined
    auto evaluateBoolExpression(const Op& expr, Conditions conditions, usize depth)
      -> dakt::optional<bool>;

    auto evaluateNegation(const Op& expr, Conditions conditions, usize depth)
      -> dakt::optional<bool>;

    /// @brief Checks whether the conditions directly say anything about the expression
    [[nodiscard]] auto evaluateKnown(const Op& expr, Conditions conditions) const
      -> dakt::optional<bool>;

    /// @brief Evaluates boolean and, or, equality and inequality
    auto evaluateLogicalOp(const Op& expr, Conditions conditions, usize depth)
      -> dakt::optional<bool>;

    /// @brief Evaluates a comparison through its inverse
    ///
    /// Relevant to handle trivial a == 1 && a != 0 patterns.
    auto evaluateInverseCompare(const Op& expr, Conditions conditions) -> dakt::optional<bool>;

    /// @brief Evaluates a comparison through others that imply it, or that it implies
    auto evaluateImpliedCompare(const Op& expr, Conditions conditions) -> dakt::optional<bool>;

    // These return the definition of the expression itself if there is nothing to replace it with
    auto evaluateBool(const Op& expr, Conditions conditions) -> SsaDef;
    auto evaluateSelect(const Op& expr, Conditions conditions, usize depth) -> SsaDef;
    auto evaluateBitOr(const Op& expr, Conditions conditions, usize depth) -> SsaDef;
    auto evaluateOp(const Op& expr, Conditions conditions, usize depth) -> SsaDef;

    /// @brief Simplifies an expression and its operands under the assumption that some conditions
    ///        are known
    /// @param base Instruction that uses the expression
    /// @returns The new expression, or the definition of the old one if nothing changed
    auto rewriteOp(const Op& base, const Op& expr, Conditions conditions, usize depth) -> SsaDef;

    // These return the instruction to continue with, or nothing if there was no progress
    auto handleSelect(Builder::Iterator op) -> dakt::optional<Builder::Iterator>;
    auto handleBooleanOp(Builder::Iterator op) -> dakt::optional<Builder::Iterator>;

    /// @brief Resolves integer compare chains
    ///
    /// For example:
    /// - a == 1 || a == 2 || ... || a == n => a >= 1 && a <= n
    /// - a <= 3 || a == 4 => a <= 4
    /// - a >= 6 || a == 5 => a >= 5
    /// - (a >= 1 && a <= 2) || a == 3 => (a >= 1 && a <= 3)
    auto resolveRangeCompare(Builder::Iterator op) -> dakt::optional<Builder::Iterator>;

    /// @brief Finds all conditions that follow from one operand of a boolean op
    /// @param opCode The boolean op, either and or or
    [[nodiscard]] auto gatherConditions(OpCode opCode, SsaDef operand) const -> ConditionList;

    /// @returns All operands of a chain of boolean ors
    [[nodiscard]] auto gatherCompareRanges(SsaDef root) const -> RangeList;

    /// @returns Whether merging any of the sorted ranges saves instructions
    [[nodiscard]] static auto canMergeRanges(dakt::span<const CompareRange> ranges) -> bool;

    /// @brief Adds the instructions that check a range before another instruction
    auto                      emitCompareRange(SsaDef ref, const CompareRange& range) -> SsaDef;

    [[nodiscard]] auto        makeCompareRange(const Op& op) const -> CompareRange;
    [[nodiscard]] auto        intersectCompareRanges(const Op& op) const -> CompareRange;

    [[nodiscard]] static auto makeCondition(const Op& cond, bool value) -> Condition;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_CONDITIONS_HXX
