/// @file cfg_convert.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Converts scoped control flow to structured blocks
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/cfg_convert.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

ConvertControlFlowPass::ConvertControlFlowPass(Builder& builder)
    : m_builder(&builder) {
}

void ConvertControlFlowPass::run() {
  auto iter = m_builder->getCode().first;

  while (iter != m_builder->end()) {
    switch (iter->getOpCode()) {
      case OpCode::kLabel              : iter = handleLabel(iter); break;

      case OpCode::kFunction           : iter = handleFunction(iter); break;

      case OpCode::kFunctionEnd        : iter = handleFunctionEnd(iter); break;

      case OpCode::kReturn             :
      case OpCode::kUnreachable        : iter = handleReturn(iter); break;

      case OpCode::kScopedIf           : iter = handleIf(iter); break;

      case OpCode::kScopedElse         : iter = handleElse(iter); break;

      case OpCode::kScopedEndIf        : iter = handleEndIf(iter); break;

      case OpCode::kScopedLoop         : iter = handleLoop(iter); break;

      case OpCode::kScopedLoopBreak    : iter = handleLoopBreak(iter); break;

      case OpCode::kScopedLoopContinue : iter = handleLoopContinue(iter); break;

      case OpCode::kScopedEndLoop      : iter = handleEndLoop(iter); break;

      case OpCode::kScopedSwitch       : iter = handleSwitch(iter); break;

      case OpCode::kScopedSwitchCase   : iter = handleCase(iter); break;

      case OpCode::kScopedSwitchDefault: iter = handleDefault(iter); break;

      case OpCode::kScopedSwitchBreak  : iter = handleSwitchBreak(iter); break;

      case OpCode::kScopedEndSwitch    : iter = handleEndSwitch(iter); break;

      default                          : ++iter;
    }
  }
}

void ConvertControlFlowPass::runPass(Builder& builder) {
  ConvertControlFlowPass pass(builder);
  pass.run();
}

auto ConvertControlFlowPass::findConstruct(SsaDef def) -> ConstructInfo& {
  // If the code is valid, there will be a valid construct for the block
  usize index = m_constructs.size() - 1U;

  while (m_constructs[index].def != def) {
    assert(index != 0U);
    index--;
  }

  return m_constructs[index];
}

auto ConvertControlFlowPass::handleFunction(Builder::Iterator op) -> Builder::Iterator {
  // Create a new label immediately after the function declaration, but do not add it
  // to the list of labels to check for removal since it is never directly referenced
  // by any instruction.
  assert(!m_curr_block);
  assert(!m_curr_function);

  m_curr_function  = op->getDef();

  const auto Block = m_builder->addAfter(op->getDef(), Op::makeLabel());
  return m_builder->iter(Block);
}

auto ConvertControlFlowPass::handleFunctionEnd(Builder::Iterator op) -> Builder::Iterator {
  // Add return instruction to terminate the current block, if any
  const Type ReturnType = m_builder->getOp(m_curr_function).getType();

  if (!ReturnType.isVoidType()) {
    m_builder->addBefore(op->getDef(),
                         Op::makeReturn(ReturnType, m_builder->makeUndef(ReturnType)));
  } else {
    m_builder->addBefore(op->getDef(), Op::makeReturn());
  }

  m_curr_block    = SsaDef();
  m_curr_function = SsaDef();
  return ++op;
}

auto ConvertControlFlowPass::handleReturn(Builder::Iterator op) -> Builder::Iterator {
  // Begin new block immediately after the return instruction
  const auto Block = m_builder->addAfter(op->getDef(), Op::makeLabel());
  return m_builder->iter(Block);
}

auto ConvertControlFlowPass::handleIf(Builder::Iterator op) -> Builder::Iterator {
  const auto ConstructEnd = op->getOperand(0U).as<SsaDef>();
  assert(m_builder->getOp(ConstructEnd).getOpCode() == OpCode::kScopedEndIf);

  // Create if construct with no else block yet, we can do that on the fly
  auto& construct                    = m_constructs.emplace_back();
  construct.def                      = op->getDef();
  construct.selection.mergeBlock     = m_builder->addAfter(ConstructEnd, Op::makeLabel());
  construct.selection.condTrueBlock  = m_builder->addAfter(op->getDef(), Op::makeLabel());
  construct.selection.condFalseBlock = construct.selection.mergeBlock;

  // Add structured selection info to current block
  m_builder->rewriteOp(m_curr_block, Op::makeLabelSelection(construct.selection.mergeBlock));
  return m_builder->iter(construct.selection.condTrueBlock);
}

auto ConvertControlFlowPass::handleElse(Builder::Iterator op) -> Builder::Iterator {
  auto& construct                    = findConstruct(op->getOperand(0U).as<SsaDef>());

  // Create block for 'else' branch and replace 'else' instruction
  // with a branch from the 'if' block to the merge block.
  construct.selection.condFalseBlock = m_builder->addAfter(op->getDef(), Op::makeLabel());
  m_builder->rewriteOp(op->getDef(), Op::makeBranch(construct.selection.mergeBlock));

  return m_builder->iter(construct.selection.condFalseBlock);
}

auto ConvertControlFlowPass::handleEndIf(Builder::Iterator op) -> Builder::Iterator {
  auto&      construct = findConstruct(op->getOperand(0U).as<SsaDef>());
  const auto Next      = m_builder->iter(construct.selection.mergeBlock);

  // Replace 'endif' instruction with branch to merge block
  m_builder->rewriteOp(op->getDef(), Op::makeBranch(construct.selection.mergeBlock));

  // Replace 'if' instruction with conditional branch
  const auto Cond = m_builder->getOp(construct.def).getOperand(1U).as<SsaDef>();

  m_builder->rewriteOp(construct.def,
                       Op::makeBranchConditional(Cond,
                                                 construct.selection.condTrueBlock,
                                                 construct.selection.condFalseBlock));

  m_constructs.pop_back();
  return Next;
}

auto ConvertControlFlowPass::handleLoop(Builder::Iterator op) -> Builder::Iterator {
  const auto ConstructEnd = op->getOperand(0U).as<SsaDef>();
  assert(m_builder->getOp(ConstructEnd).getOpCode() == OpCode::kScopedEndLoop);

  // Create loop construct and declare merge block after the loop
  auto& construct              = m_constructs.emplace_back();
  construct.def                = op->getDef();
  construct.loop.mergeBlock    = m_builder->addAfter(ConstructEnd, Op::makeLabel());

  // Declare continue block. This will branch back to the loop header
  construct.loop.continueBlock = m_builder->addAfter(ConstructEnd, Op::makeLabel());

  // Declare body block. This is where the actual loop code will go
  construct.loop.bodyBlock     = m_builder->addAfter(op->getDef(), Op::makeLabel());

  // Declare header block with structured loop info. This block only branches to
  // the loop body and receives phi instructions during SSA constructions, and is
  // the branch target of the continue block.
  construct.loop.headerBlock   = m_builder->addAfter(
    op->getDef(), Op::makeLabelLoop(construct.loop.mergeBlock, construct.loop.continueBlock));
  m_builder->addAfter(construct.loop.headerBlock, Op::makeBranch(construct.loop.bodyBlock));

  // Insert branch back to the loop header inside the continue block
  m_builder->addAfter(construct.loop.continueBlock, Op::makeBranch(construct.loop.headerBlock));

  return m_builder->iter(construct.loop.bodyBlock);
}

auto ConvertControlFlowPass::handleLoopBreak(Builder::Iterator op) -> Builder::Iterator {
  auto& construct  = findConstruct(op->getOperand(0U).as<SsaDef>());

  // Declare new block after the branch. This may be unreachable
  const auto Block = m_builder->addAfter(op->getDef(), Op::makeLabel());

  // Replace 'break' instruction with branch to merge Block
  m_builder->rewriteOp(op->getDef(), Op::makeBranch(construct.loop.mergeBlock));

  return m_builder->iter(Block);
}

auto ConvertControlFlowPass::handleLoopContinue(Builder::Iterator op) -> Builder::Iterator {
  auto& construct  = findConstruct(op->getOperand(0U).as<SsaDef>());

  // Declare new block after the branch. This may be unreachable
  const auto Block = m_builder->addAfter(op->getDef(), Op::makeLabel());

  // Replace 'continue' instruction with branch to continue Block
  m_builder->rewriteOp(op->getDef(), Op::makeBranch(construct.loop.continueBlock));

  return m_builder->iter(Block);
}

auto ConvertControlFlowPass::handleEndLoop(Builder::Iterator op) -> Builder::Iterator {
  auto&      construct = findConstruct(op->getOperand(0U).as<SsaDef>());
  const auto Next      = m_builder->iter(construct.loop.mergeBlock);

  // Replace 'endloop' instruction with branch to continue block
  m_builder->rewriteOp(op->getDef(), Op::makeBranch(construct.loop.continueBlock));

  // Replace original 'loop' instruction with branch to loop header
  m_builder->rewriteOp(construct.def, Op::makeBranch(construct.loop.headerBlock));

  m_constructs.pop_back();
  return Next;
}

auto ConvertControlFlowPass::handleSwitch(Builder::Iterator op) -> Builder::Iterator {
  const auto ConstructEnd = op->getOperand(0U).as<SsaDef>();
  assert(m_builder->getOp(ConstructEnd).getOpCode() == OpCode::kScopedEndSwitch);

  const auto Value                = op->getOperand(1U).as<SsaDef>();

  // Declare switch construct with a merge block, and assign it as the default
  auto& construct                 = m_constructs.emplace_back();
  construct.def                   = op->getDef();
  construct.switchCase.mergeBlock = m_builder->addAfter(ConstructEnd, Op::makeLabel());
  construct.switchCase.switchOp   = Op::makeSwitch(Value, construct.switchCase.mergeBlock);

  // Add structured selection info to current block
  m_builder->rewriteOp(m_curr_block, Op::makeLabelSelection(construct.switchCase.mergeBlock));

  // Declare dummy block after the switch instruction, this will be unreachable
  const auto Block = m_builder->addAfter(op->getDef(), Op::makeLabel());

  return m_builder->iter(Block);
}

auto ConvertControlFlowPass::handleCase(Builder::Iterator op) -> Builder::Iterator {
  auto&      construct = findConstruct(op->getOperand(0U).as<SsaDef>());
  const auto Cond      = m_builder->getOp(construct.def).getOperand(1U).as<SsaDef>();

  // Case values must be some sort of 32-bit integer
  const auto ValueType = m_builder->getOp(Cond).getType();
  const auto Value =
    m_builder->add(Op(OpCode::kConstant, ValueType).addOperand(op->getOperand(1U)));

  // Create label and add the case to the switch op
  const auto Block = m_builder->addAfter(op->getDef(), Op::makeLabel());
  construct.switchCase.switchOp.addCase(Value, Block);

  // Replace 'case' instruction with branch to the Block
  m_builder->rewriteOp(op->getDef(), Op::makeBranch(Block));

  return m_builder->iter(Block);
}

auto ConvertControlFlowPass::handleDefault(Builder::Iterator op) -> Builder::Iterator {
  auto& construct  = findConstruct(op->getOperand(0U).as<SsaDef>());

  // Create label and assign it as the default block for the switch
  const auto Block = m_builder->addAfter(op->getDef(), Op::makeLabel());
  construct.switchCase.switchOp.setOperand(1U, Block);

  // Replace 'default' instruction with branch to the Block
  m_builder->rewriteOp(op->getDef(), Op::makeBranch(Block));

  return m_builder->iter(Block);
}

auto ConvertControlFlowPass::handleSwitchBreak(Builder::Iterator op) -> Builder::Iterator {
  auto& construct  = findConstruct(op->getOperand(0U).as<SsaDef>());

  // Declare new block after the branch. This may be unreachable
  const auto Block = m_builder->addAfter(op->getDef(), Op::makeLabel());

  // Replace 'break' instruction with branch to merge Block
  m_builder->rewriteOp(op->getDef(), Op::makeBranch(construct.switchCase.mergeBlock));

  return m_builder->iter(Block);
}

auto ConvertControlFlowPass::handleEndSwitch(Builder::Iterator op) -> Builder::Iterator {
  auto&      construct = findConstruct(op->getOperand(0U).as<SsaDef>());
  const auto Next      = m_builder->iter(construct.switchCase.mergeBlock);

  // Replace 'endif' instruction with branch to merge block
  m_builder->rewriteOp(op->getDef(), Op::makeBranch(construct.switchCase.mergeBlock));

  // Replace 'switch' instruction with the built switch op
  m_builder->rewriteOp(construct.def, dakt::move(construct.switchCase.switchOp));

  m_constructs.pop_back();
  return Next;
}

auto ConvertControlFlowPass::handleLabel(Builder::Iterator op) -> Builder::Iterator {
  m_curr_block = op->getDef();
  return ++op;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
