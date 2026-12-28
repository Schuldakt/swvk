/// @file cfg_cleanup.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Removes unreachable code and simplifies control flow
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <optional>
#include <span>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/cfg_cleanup.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

/// @returns The construct that a label declares
auto constructOf(const Op& label) -> Construct {
  assert(label.getOpCode() == OpCode::kLabel);
  return label.getOperand(label.getFirstLiteralOperandIndex()).as<Construct>();
}

auto operandDef(const Op& op, uint32t index) -> SsaDef {
  return op.getOperand(index).as<SsaDef>();
}

} // namespace

auto CleanupControlFlowPass::run() -> bool {
  auto iter     = m_builder->getCode().first;
  bool progress = false;

  while (iter != m_builder->end()) {
    StepResult result = {false, iter};

    switch (iter->getOpCode()) {
      case OpCode::kFunction         : result = handleFunction(iter); break;
      case OpCode::kLabel            : result = handleLabel(iter); break;
      case OpCode::kBranchConditional: result = handleBranchConditional(iter); break;
      case OpCode::kSwitch           : result = handleSwitch(iter); break;
      default                        : ++result.second;
    }

    progress |= result.first;
    iter      = result.second;
  }

  // Remove any blocks that have been additionally marked as unreachable during processing. This may
  // also cause more functions to go unused, so do this first.
  progress |= removeUnusedBlocks();
  progress |= removeUnusedFunctions();
  return progress;
}

void CleanupControlFlowPass::removeUnusedFunctions(dakt::span<const SsaDef> candidates) {
  // Remove unused functions in the list first so that the
  // instruction references do not get invalidated
  for (const SsaDef Function : candidates) {
    if (!isFunctionUsed(Function)) {
      removeFunction(Function);
    }
  }

  // Remove any functions that have further gone unused
  removeUnusedFunctions();
}

void CleanupControlFlowPass::resolveConditionalBranch(SsaDef branch) {
  assert(m_builder->getOp(branch).getOpCode() == OpCode::kBranchConditional);

  handleBranchConditional(m_builder->iter(branch));

  removeUnusedBlocks();
  removeUnusedFunctions();
}

auto CleanupControlFlowPass::runPass(Builder& builder) -> bool {
  return CleanupControlFlowPass(builder).run();
}

auto CleanupControlFlowPass::handleSwitch(Builder::Iterator op) -> StepResult {
  const Op& construct = m_builder->getOp(findContainingBlock(*m_builder, op->getDef()));
  assert(constructOf(construct) == Construct::kStructuredSelection);

  if (removeRedundantCase(*op, operandDef(construct, 0U))) {
    return {true, op};
  }

  // Eliminate case labels that point to the default block
  const auto DefaultCase = operandDef(*op, 1U);

  Op         switchOp    = Op::makeSwitch(operandDef(*op, 0U), DefaultCase);
  switchOp.setFlags(op->getFlags());

  for (uint32t i = 2U; i < op->getOperandCount(); i += 2U) {
    if (operandDef(*op, i + 1U) != DefaultCase) {
      switchOp.addCase(operandDef(*op, i), operandDef(*op, i + 1U));
    }
  }

  if (switchOp.isEquivalent(*op)) {
    return {false, ++op};
  }

  if (switchOp.getOperandCount() > 2U) {
    m_builder->rewriteOp(op->getDef(), dakt::move(switchOp));
  } else {
    // Without any other blocks, branch to the default block directly
    m_builder->rewriteOp(op->getDef(), Op::makeBranch(DefaultCase));
    m_builder->rewriteOp(construct.getDef(), Op::makeLabel());
  }

  return {true, op};
}

auto CleanupControlFlowPass::removeRedundantCase(const Op& op, SsaDef mergeBlock) -> bool {
  SsaDef mergeCase;

  for (uint32t i = 1U; i < op.getOperandCount(); i += 2U) {
    const SsaDef Replacement = findEquivalentCase(op, i, mergeBlock, mergeCase);

    if (Replacement) {
      const auto CaseBlock = operandDef(op, i);
      m_builder->remove(m_builder->getNext(CaseBlock));
      m_builder->rewriteDef(CaseBlock, Replacement);
      return true;
    }
  }

  return false;
}

auto CleanupControlFlowPass::findEquivalentCase(const Op& op,
                                                uint32t   index,
                                                SsaDef    mergeBlock,
                                                SsaDef&   mergeCase) const -> SsaDef {
  // Only consider cases that just branch to another block and are not used in any phi
  const auto CaseBlock = operandDef(op, index);

  if (isBlockUsedInPhi(CaseBlock) || CaseBlock == mergeBlock) {
    return {};
  }

  const Op& branch = m_builder->getOp(m_builder->getNext(CaseBlock));

  if (branch.getOpCode() != OpCode::kBranch) {
    return {};
  }

  const auto Target = operandDef(branch, 0U);

  if (Target == mergeBlock) {
    if (!mergeCase) {
      mergeCase = CaseBlock;
    }

    return mergeCase != CaseBlock ? mergeCase : SsaDef();
  }

  for (uint32t i = index + 2U; i < op.getOperandCount(); i += 2U) {
    if (operandDef(op, i) == Target) {
      return Target;
    }
  }

  return {};
}

auto CleanupControlFlowPass::handleFunction(Builder::Iterator op) -> StepResult {
  if (isFunctionUsed(op->getDef())) {
    return {false, ++op};
  }

  return {true, m_builder->iter(removeFunction(op->getDef()))};
}

auto CleanupControlFlowPass::handleLabel(Builder::Iterator op) -> StepResult {
  const SsaDef Block = op->getDef();

  // Remove unused blocks entirely
  if (!isBlockUsed(Block)) {
    return {true, m_builder->iter(removeBlock(Block))};
  }

  // If the block is used but unreachable (which can be the case for merge blocks)
  // and isn't already marked as unreachable, replace it with an unreachable block
  if (!isBlockReachable(Block) && !isContinueBlock(Block)) {
    if (m_builder->getOp(m_builder->getNext(Block)).getOpCode() == OpCode::kUnreachable) {
      return {false, ++op};
    }

    return {true, m_builder->iter(replaceUnreachableBlock(Block))};
  }

  const SsaDef ParentBranch = findMergeableBranch(Block);

  if (!ParentBranch) {
    return {false, ++op};
  }

  // Replace all uses of the block with its predecessor
  const SsaDef ParentBlock = findContainingBlock(*m_builder, ParentBranch);
  m_builder->rewriteOp(ParentBlock, *op);
  m_builder->remove(ParentBranch);

  assert(!isBlockUsed(Block));
  return {true, m_builder->iter(m_builder->rewriteDef(Block, ParentBlock))};
}

auto CleanupControlFlowPass::replaceUnreachableBlock(SsaDef block) -> SsaDef {
  const SsaDef NewBlock = m_builder->addBefore(block, Op::makeLabel());
  m_builder->addBefore(block, Op::makeUnreachable());

  for (const Op& use : m_builder->getUses(block)) {
    if (use.getOpCode() != OpCode::kLabel) {
      continue;
    }

    Op label = use;

    for (uint32t i = 0U; i < label.getFirstLiteralOperandIndex(); i++) {
      if (operandDef(label, i) == block) {
        label.setOperand(i, NewBlock);
      }
    }

    m_builder->rewriteOp(use.getDef(), dakt::move(label));
  }

  assert(!isBlockUsed(block));
  return removeBlock(block);
}

auto CleanupControlFlowPass::findMergeableBranch(SsaDef block) const -> SsaDef {
  // If the block does not serve any special function w.r.t. structured control flow, only has a
  // single predecessor, and if that predecessor is not the header of any construct and
  // unconditionally branches to this block without any trivial phi, the two blocks can be merged.
  // This is a common occurence as part of other control flow optimizations.
  SsaDef parentBranch;

  for (const Op& use : m_builder->getUses(block)) {
    switch (use.getOpCode()) {
      case OpCode::kLabel:
      case OpCode::kBranchConditional:
      case OpCode::kSwitch           : return {};

      case OpCode::kBranch:
        if (dakt::exchange(parentBranch, use.getDef())) {
          return {};
        }
        break;

      default: assert(use.isDeclarative() || use.getOpCode() == OpCode::kPhi);
    }
  }

  // The blocks must be adjacent in code
  if (!parentBranch || m_builder->getPrev(block) != parentBranch) {
    return {};
  }

  // The predecessor can't be a construct header of any kind. If it is used in any phi, which must
  // be a trivial one inside the block to eliminate, the blocks can't be merged yet.
  const SsaDef ParentBlock = findContainingBlock(*m_builder, parentBranch);

  if (getConstructForBlock(ParentBlock) != Construct::kNone || isBlockUsedInPhi(ParentBlock)) {
    return {};
  }

  return parentBranch;
}

auto CleanupControlFlowPass::handleBranchConditional(Builder::Iterator op) -> StepResult {
  const Op& block = m_builder->getOp(findContainingBlock(*m_builder, op->getDef()));
  assert(constructOf(block) == Construct::kStructuredSelection);

  const Selection Info = {
   .branch     = op->getDef(),
   .condition  = operandDef(*op, 0U),
   .trueBlock  = operandDef(*op, 1U),
   .falseBlock = operandDef(*op, 2U),
   .block      = block.getDef(),
   .mergeBlock = operandDef(block, 0U),
  };

  assert(Info.trueBlock != Info.falseBlock);
  assert(Info.trueBlock != Info.mergeBlock);

  if (m_builder->getOp(Info.condition).isConstant()) {
    resolveConstantCondition(Info);
    return {true, op};
  }

  // If the 'false' branch targets an empty block that only branches to the merge
  // block of the selection, simply target the merge block itself instead
  if (Info.falseBlock != Info.mergeBlock && isEmptyBlock(Info.falseBlock, Info.mergeBlock)) {
    m_builder->rewriteOp(
      Info.branch, Op::makeBranchConditional(Info.condition, Info.trueBlock, Info.mergeBlock));
    rewriteBlockInPhiUses(*m_builder, Info.falseBlock, Info.block);

    assert(!isBlockUsed(Info.falseBlock));
    removeBlock(Info.falseBlock);
    return {true, op};
  }

  // If the 'true' branch is empty, there are two scenarios: Either the 'false' branch targets a
  // dedicated block, in which case we can simply invert the branch condition and let the empty
  // 'false' branch elimination get rid of the empty block. Alternatively, if the 'false' branch
  // targets the merge block, the conditional branch can be eliminated altogether.
  if (isEmptyBlock(Info.trueBlock, Info.mergeBlock)) {
    if (Info.falseBlock != Info.mergeBlock) {
      const SsaDef Inverted = m_builder->addBefore(
        Info.branch, Op::makeBNot(m_builder->getOp(Info.condition).getType(), Info.condition));
      m_builder->rewriteOp(Info.branch,
                           Op::makeBranchConditional(Inverted, Info.falseBlock, Info.trueBlock));
    } else {
      flattenSelection(Info);
    }

    return {true, op};
  }

  if (const auto Parent = findParentSelection(Info)) {
    return {true, m_builder->iter(foldIntoParent(Info, *Parent))};
  }

  return {false, ++op};
}

void CleanupControlFlowPass::resolveConstantCondition(const Selection& selection) {
  const bool   bCondition = m_builder->getOp(selection.condition).getOperand(0U).as<bool>();
  const SsaDef Taken      = bCondition ? selection.trueBlock : selection.falseBlock;
  const SsaDef NotTaken   = bCondition ? selection.falseBlock : selection.trueBlock;

  m_builder->rewriteOp(selection.branch, Op::makeBranch(Taken));
  m_builder->rewriteOp(selection.block, Op::makeLabel());

  if (NotTaken == selection.mergeBlock) {
    // If the non-taken branch targets the merge block, we obviously cannot remove that block, but
    // we do need to alter all phis in the block to no longer check for the block containing the
    // conditional branch
    rewriteBlockInPhiUsesInBlock(*m_builder, NotTaken, selection.block, SsaDef());
  } else {
    // Otherwise, the block targeted by the non-taken branch will be unreachable
    assert(!isBlockUsed(NotTaken));
    removeBlock(NotTaken);
  }
}

void CleanupControlFlowPass::flattenSelection(const Selection& selection) {
  // Rewrite all phis for this selection as plain selects based on the branch condition. This is a
  // non-aggressive way of flattening control flow, as it will eliminate blocks that only perform
  // assignments, but will preserve any control flow with non-trivial code inside it.
  SsaDef next = m_builder->getNext(selection.mergeBlock);

  while (m_builder->getOp(next).getOpCode() == OpCode::kPhi) {
    const Op& phi = m_builder->getOp(next);

    SsaDef    trueValue;
    SsaDef    falseValue;

    forEachPhiOperand(phi,
                      [&selection, &trueValue, &falseValue](SsaDef from, SsaDef value) -> void {
                        if (from == selection.trueBlock) {
                          trueValue = value;
                        } else {
                          assert(from == selection.block);
                          falseValue = value;
                        }
                      });

    m_builder->rewriteOp(next,
                         Op::makeSelect(phi.getType(), selection.condition, trueValue, falseValue));
    next = m_builder->getNext(next);
  }

  m_builder->rewriteOp(selection.branch, Op::makeBranch(selection.mergeBlock));
  m_builder->rewriteOp(selection.block, Op::makeLabel());

  assert(!isBlockUsed(selection.trueBlock));
  removeBlock(selection.trueBlock);
}

auto CleanupControlFlowPass::findParentSelection(const Selection& selection) const
  -> dakt::optional<ParentSelection> {
  // If the block consists of nothing but a conditional branch, is the merge block of a selection,
  // and that selection uses a conditional branch with the same condition and the merge block as its
  // false branch, we can fold the block into the parent selection and get rid of the redundant
  // branch.
  if (selection.block != m_builder->getPrev(selection.branch)) {
    return dakt::nullopt;
  }

  ParentSelection parent;

  for (const Op& use : m_builder->getUses(selection.block)) {
    // Each kind of use may only exist once
    SsaDef* pMember = nullptr;

    switch (use.getOpCode()) {
      case OpCode::kLabel:
        if (constructOf(use) != Construct::kStructuredSelection) {
          return dakt::nullopt;
        }

        pMember = &parent.block;
        break;

      case OpCode::kBranchConditional:
        // Ensure that conditions match and the 'false' target targets our block
        if (operandDef(use, 0U)
            != selection.condition
            || operandDef(use, 1U)
            == selection.block
            || operandDef(use, 2U)
            != selection.block) {
          return dakt::nullopt;
        }

        pMember = &parent.branch;
        break;

      case OpCode::kBranch: pMember = &parent.endBranch; break;
      default             : continue;
    }

    if (dakt::exchange(*pMember, use.getDef())) {
      return dakt::nullopt;
    }
  }

  if (!parent.block || !parent.branch || !parent.endBranch) {
    return dakt::nullopt;
  }

  return parent;
}

auto CleanupControlFlowPass::foldIntoParent(const Selection&       selection,
                                            const ParentSelection& parent) -> SsaDef {
  // We ensured that phis for this block only exist inside the merge block.
  // Rewrite those phis to use the original selection instead.
  rewriteBlockInPhiUsesInBlock(*m_builder, selection.mergeBlock, selection.block, parent.block);

  // Rewrite unconditional branch inside the parent's if block to target
  // the true branch of the current selection instead
  m_builder->rewriteOp(parent.endBranch, Op::makeBranch(selection.trueBlock));

  // Rewrite conditional branch in parent selection to target the false
  // branch of the current selection rather the merge block
  const Op& branch = m_builder->getOp(parent.branch);
  m_builder->rewriteOp(parent.branch,
                       Op::makeBranchConditional(
                         operandDef(branch, 0U), operandDef(branch, 1U), selection.falseBlock));

  // Rewrite the parent selection to target the new merge block
  m_builder->rewriteOp(parent.block, Op::makeLabelSelection(selection.mergeBlock));

  // Remove the old merge block, which is now unreachable
  return removeBlock(selection.block);
}

auto CleanupControlFlowPass::removeUnusedFunctions() -> bool {
  bool progress = false;

  while (!m_unused_functions.empty()) {
    const SsaDef Function = m_unused_functions.back();
    m_unused_functions.pop_back();

    if (m_builder->getOp(Function)) {
      removeFunction(Function);
      progress = true;
    }
  }

  return progress;
}

auto CleanupControlFlowPass::removeFunction(SsaDef function) -> SsaDef {
  assert(m_builder->getOp(function).getOpCode() == OpCode::kFunction);

  // Remove any debug instructions targeting this function as well
  while (m_builder->getUseCount(function) != 0U) {
    m_builder->remove(m_builder->getUses(function).first->getDef());
  }

  // Remove the function itself. If we run into any function call
  // instructions, add the called function to be re-checked.
  SsaDef def = function;

  while (m_builder->getOp(def).getOpCode() != OpCode::kFunctionEnd) {
    def = m_builder->getOp(def).getOpCode() == OpCode::kFunctionCall ? removeFunctionCall(def)
                                                                     : m_builder->remove(def);
  }

  // Remove function end as well and return next instruction
  return m_builder->remove(def);
}

auto CleanupControlFlowPass::isFunctionUsed(SsaDef function) const -> bool {
  assert(m_builder->getOp(function).getOpCode() == OpCode::kFunction);

  // Recursion isn't possible, so ignore that case
  return dakt::ranges::any_of(m_builder->getUses(function), [](const Op& use) -> bool {
    return use.getOpCode() == OpCode::kEntryPoint || use.getOpCode() == OpCode::kFunctionCall;
  });
}

auto CleanupControlFlowPass::removeFunctionCall(SsaDef call) -> SsaDef {
  const auto   Target = operandDef(m_builder->getOp(call), 0U);
  const SsaDef Next   = m_builder->remove(call);

  if (!isFunctionUsed(Target)) {
    m_unused_functions.push_back(Target);
  }

  return Next;
}

auto CleanupControlFlowPass::removeUnusedBlocks() -> bool {
  if (m_unused_blocks.empty()) {
    return false;
  }

  while (!m_unused_blocks.empty()) {
    const SsaDef Block = m_unused_blocks.back();
    m_unused_blocks.pop_back();

    removeBlock(Block);
  }

  return true;
}

auto CleanupControlFlowPass::removeBlock(SsaDef block) -> SsaDef {
  assert(m_builder->getOp(block).getOpCode() == OpCode::kLabel);

  removeUnreachableBranches(block);
  removeBlockFromUnusedList(block);
  rewriteBlockInPhiUses(*m_builder, block, SsaDef());

  SsaDef def = block;

  while (!isBlockTerminator(m_builder->getOp(def).getOpCode())) {
    const Op& op = m_builder->getOp(def);

    if (op.getOpCode() == OpCode::kFunctionCall) {
      def = removeFunctionCall(def);
    } else if (op.getType().isVoidType()) {
      def = m_builder->remove(def);
    } else {
      def = m_builder->rewriteDef(def, m_builder->makeUndef(op.getType()));
    }
  }

  return removeBlockTerminator(def);
}

void CleanupControlFlowPass::removeBlockFromUnusedList(SsaDef block) {
  usize index = 0U;

  while (index < m_unused_blocks.size()) {
    if (m_unused_blocks[index] == block) {
      m_unused_blocks[index] = m_unused_blocks.back();
      m_unused_blocks.pop_back();
    } else {
      index++;
    }
  }
}

auto CleanupControlFlowPass::removeBlockTerminator(SsaDef block) -> SsaDef {
  constexpr usize                          kMaxEmbeddedTargets = 16U;
  SmallVector<SsaDef, kMaxEmbeddedTargets> branchTargets;

  forEachBranchTarget(m_builder->getOp(block),
                      [&branchTargets](SsaDef target) -> void { branchTargets.push_back(target); });

  // Remove branch and add any now unused blocks to the list
  const SsaDef Next = m_builder->remove(block);

  for (const SsaDef Target : branchTargets) {
    if (!isBlockUsed(Target)) {
      m_unused_blocks.push_back(Target);
    }
  }

  return Next;
}

void CleanupControlFlowPass::removeUnreachableBranches(SsaDef block) {
  // Branches targeting an unreachable block are unreachable themselves. This can only happen with
  // back edges of unreachable loops. To avoid dangling references to the loop header, replace the
  // branch with Unreachable.
  for (const Op& use : m_builder->getUses(block)) {
    if (!isBranchInstruction(use.getOpCode())) {
      continue;
    }

    assert(getConstructForBlock(block) == Construct::kStructuredLoop);

    const auto ContinueBlock = operandDef(m_builder->getOp(block), 1U);
    assert(ContinueBlock == findContainingBlock(*m_builder, use.getDef()));

    rewriteBlockInPhiUses(*m_builder, ContinueBlock, SsaDef());

    m_builder->addBefore(removeBlockTerminator(use.getDef()), Op::makeUnreachable());
    break;
  }
}

auto CleanupControlFlowPass::isEmptyBlock(SsaDef block, SsaDef target) const -> bool {
  return m_builder->getOp(m_builder->getNext(block)).isEquivalent(Op::makeBranch(target));
}

auto CleanupControlFlowPass::isMergeBlock(SsaDef block) const -> bool {
  assert(m_builder->getOp(block).getOpCode() == OpCode::kLabel);

  return dakt::ranges::any_of(m_builder->getUses(block), [block](const Op& use) -> bool {
    return use.getOpCode()
           == OpCode::kLabel
           && constructOf(use)
           != Construct::kNone
           && operandDef(use, 0U)
           == block;
  });
}

auto CleanupControlFlowPass::isContinueBlock(SsaDef block) const -> bool {
  assert(m_builder->getOp(block).getOpCode() == OpCode::kLabel);

  return dakt::ranges::any_of(m_builder->getUses(block), [block](const Op& use) -> bool {
    return use.getOpCode()
           == OpCode::kLabel
           && constructOf(use)
           == Construct::kStructuredLoop
           && operandDef(use, 1U)
           == block;
  });
}

auto CleanupControlFlowPass::isBlockReachable(SsaDef block) const -> bool {
  // For loops, we need to ignore the back-edge from the continue block since the continue block
  // itself cannot be reachable if the loop header block isn't reached through other means
  const bool bLoop         = getConstructForBlock(block) == Construct::kStructuredLoop;
  const auto ContinueBlock = bLoop ? operandDef(m_builder->getOp(block), 1U) : SsaDef();

  const bool bReachable    = dakt::ranges::any_of(
    m_builder->getUses(block), [this, bLoop, ContinueBlock](const Op& use) -> bool {
      return isBranchInstruction(use.getOpCode())
             && (!bLoop || findContainingBlock(*m_builder, use.getDef()) != ContinueBlock);
    });

  // If the block has no direct uses, it can only be reachable
  // if it is the first block inside a function
  return bReachable || m_builder->getOp(m_builder->getPrev(block)).getOpCode() == OpCode::kFunction;
}

auto CleanupControlFlowPass::isBlockUsed(SsaDef block) const -> bool {
  // If the block itself is part of a construct, we need to keep it intact, otherwise only consider
  // blocks that are directly reachable. If the block is an unreachable merge block, it will be
  // removed if the construct itself is unreachable and gets removed.
  return isBlockReachable(block) || isContinueBlock(block) || isMergeBlock(block);
}

auto CleanupControlFlowPass::isBlockUsedInPhi(SsaDef block) const -> bool {
  return dakt::ranges::any_of(m_builder->getUses(block), [](const Op& use) -> bool {
    return use.getOpCode() == OpCode::kPhi;
  });
}

auto CleanupControlFlowPass::getConstructForBlock(SsaDef block) const -> Construct {
  return constructOf(m_builder->getOp(block));
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
