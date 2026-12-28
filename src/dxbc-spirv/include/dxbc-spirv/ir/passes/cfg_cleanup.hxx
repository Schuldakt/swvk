/// @file cfg_cleanup.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Removes unreachable code and simplifies control flow
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_CFG_CLEANUP_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_CFG_CLEANUP_HXX

#include <core/config>

#include <optional>
#include <span>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to remove unreachable blocks and do small control flow transforms
///
/// Specifically, this pass will:
/// - Remove all unreachable functions.
/// - Remove all unreachable blocks, except for continue blocks of loops that can be reached.
/// - Replace conditional branches that have a constant condition with an unconditional branch,
///   which allows removing more code.
/// - Merge blocks, and flatten selections that contain no code.
class CleanupControlFlowPass {
  public:
    explicit CleanupControlFlowPass(Builder& builder DAKTLIB_LIFETIMEBOUND)
        : m_builder(&builder) {}

    ~CleanupControlFlowPass()                                                = default;

    CleanupControlFlowPass(const CleanupControlFlowPass&)                    = delete;
    CleanupControlFlowPass(CleanupControlFlowPass&&)                         = delete;
    auto operator=(const CleanupControlFlowPass&) -> CleanupControlFlowPass& = delete;
    auto operator=(CleanupControlFlowPass&&) -> CleanupControlFlowPass&      = delete;

    /// @brief Runs the full clean-up pass
    ///
    /// If the incoming IR was produced by the control flow conversion pass, the resulting IR is
    /// legal.
    /// @returns Whether anything changed
    auto run() -> bool;

    /// @brief Removes the functions of a list that are unused, and the ones only they call
    ///
    /// This does not otherwise touch control flow, and may be run on code with scoped control flow.
    void removeUnusedFunctions(dakt::span<const SsaDef> candidates);

    /// @brief Removes the part of a conditional branch that is not taken, if its condition is
    ///        constant
    void resolveConditionalBranch(SsaDef branch);

    /// @brief Initializes and runs the pass
    /// @returns Whether anything changed
    static auto runPass(Builder& builder) -> bool;

  private:
    /// Whether anything changed, and the instruction to continue with
    using StepResult = dakt::pair<bool, Builder::Iterator>;

    /// @brief A conditional branch with its operands and the construct it belongs to
    struct Selection {
        SsaDef branch;
        SsaDef condition;
        SsaDef trueBlock;
        SsaDef falseBlock;
        /// Block that ends with the branch
        SsaDef block;
        SsaDef mergeBlock;
    };

    /// @brief A selection whose merge block starts another one with the same condition
    struct ParentSelection {
        /// Block that declares the selection
        SsaDef block;
        /// The conditional branch
        SsaDef branch;
        /// Branch from the end of the true block to the merge block
        SsaDef endBranch;
    };

    static constexpr usize kMaxEmbeddedFunctions = 16U;
    static constexpr usize kMaxEmbeddedBlocks    = 256U;

    Builder*               m_builder             = nullptr;

    // Functions and blocks that lost their last use and have yet to be removed
    SmallVector<SsaDef, kMaxEmbeddedFunctions> m_unused_functions;
    SmallVector<SsaDef, kMaxEmbeddedBlocks>    m_unused_blocks;

    auto                                       handleFunction(Builder::Iterator op) -> StepResult;
    auto                                       handleLabel(Builder::Iterator op) -> StepResult;
    auto handleBranchConditional(Builder::Iterator op) -> StepResult;
    auto handleSwitch(Builder::Iterator op) -> StepResult;

    /// @brief Replaces a block that is declared by a construct but never reached with an empty one
    /// @returns The instruction after the block
    auto replaceUnreachableBlock(SsaDef block) -> SsaDef;

    /// @returns The branch that ends the predecessor of a block if both can be merged, otherwise a
    ///          null definition
    [[nodiscard]] auto findMergeableBranch(SsaDef block) const -> SsaDef;

    /// @brief Removes a case block that does the same as another one: branch to the merge block, or
    ///        to a case that follows
    /// @returns Whether there was one
    auto removeRedundantCase(const Op& op, SsaDef mergeBlock) -> bool;

    /// @returns The block that a case block can be replaced with, or a null definition
    /// @param mergeCase First case block that only branches to the merge block. Set by this.
    [[nodiscard]] auto
    findEquivalentCase(const Op& op, uint32t index, SsaDef mergeBlock, SsaDef& mergeCase) const
      -> SsaDef;

    /// @brief Replaces a branch with a constant condition with a plain one
    void resolveConstantCondition(const Selection& selection);

    /// @brief Replaces the phis of a selection without code by selects, and removes the branch
    void flattenSelection(const Selection& selection);

    /// @returns The selection that a selection with the same condition can be merged into
    [[nodiscard]] auto findParentSelection(const Selection& selection) const
      -> dakt::optional<ParentSelection>;

    /// @brief Moves the blocks of a selection to its parent and removes the block in between
    /// @returns The instruction after the removed block
    auto foldIntoParent(const Selection& selection, const ParentSelection& parent) -> SsaDef;

    auto removeUnusedFunctions() -> bool;

    /// @returns The instruction after the function
    auto               removeFunction(SsaDef function) -> SsaDef;
    auto               removeFunctionCall(SsaDef call) -> SsaDef;
    [[nodiscard]] auto isFunctionUsed(SsaDef function) const -> bool;

    auto               removeUnusedBlocks() -> bool;
    void               removeBlockFromUnusedList(SsaDef block);

    /// @returns The instruction after the block
    auto removeBlock(SsaDef block) -> SsaDef;
    auto removeBlockTerminator(SsaDef block) -> SsaDef;
    void removeUnreachableBranches(SsaDef block);

    /// @returns Whether a block does nothing but branch to @p target
    [[nodiscard]] auto isEmptyBlock(SsaDef block, SsaDef target) const -> bool;

    [[nodiscard]] auto isMergeBlock(SsaDef block) const -> bool;
    [[nodiscard]] auto isContinueBlock(SsaDef block) const -> bool;
    [[nodiscard]] auto isBlockReachable(SsaDef block) const -> bool;

    /// @returns Whether a block has to be kept: it is reachable, or part of a construct
    [[nodiscard]] auto isBlockUsed(SsaDef block) const -> bool;
    [[nodiscard]] auto isBlockUsedInPhi(SsaDef block) const -> bool;

    [[nodiscard]] auto getConstructForBlock(SsaDef block) const -> Construct;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_CFG_CLEANUP_HXX
