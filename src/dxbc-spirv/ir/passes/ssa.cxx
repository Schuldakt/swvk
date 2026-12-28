/// @file ssa.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resolves temporary variables into SSA form
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/container.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/ssa.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

void SsaConstructionPass::run() {
  resolveTempLoadStore();
  removeTempDecls();
  resolveTrivialPhi();
}

auto SsaConstructionPass::resolveTrivialPhi() -> bool {
  dakt::vector<SsaDef> queue;

  // Gather trivial phi
  for (const Op& op : m_builder->getCode()) {
    if (op.getOpCode() == OpCode::kPhi && getOnlyUniquePhiOperand(op.getDef())) {
      queue.push_back(op.getDef());
    }
  }

  // Recursively check and eliminate phi
  bool progress = false;

  while (!queue.empty()) {
    const SsaDef Phi = queue.back();
    queue.pop_back();

    // Might already have eliminated phi?
    if (!m_builder->getOp(Phi)) {
      continue;
    }

    const SsaDef Replacement = getOnlyUniquePhiOperand(Phi);

    if (!Replacement) {
      continue;
    }

    // Add all phis affected by the rewrite to the queue
    for (const Op& use : m_builder->getUses(Phi)) {
      if (use.getOpCode() == OpCode::kPhi && use.getDef() != Phi) {
        queue.push_back(use.getDef());
      }
    }

    m_builder->rewriteDef(Phi, Replacement);
    progress = true;
  }

  return progress;
}

void SsaConstructionPass::insertExitPhi() {
  Container<ExitPhiState> states;
  states.ensure(m_builder->getMaxValidDef());

  LoopStack loops;

  for (const Op& op : m_builder->getCode()) {
    if (op.getOpCode() == OpCode::kLabel) {
      // If this is the merge block of the innermost loop, we can
      // no longer encounter code belonging to that loop
      if (!loops.empty() && loops.back().mergeBlock == op.getDef()) {
        loops.pop_back();
      }

      // Add any loop header and its merge block to the loop stack
      if (op.getOperand(op.getFirstLiteralOperandIndex()).as<Construct>()
          == Construct::kStructuredLoop) {
        loops.push_back({.header = op.getDef(), .mergeBlock = op.getOperand(0U).as<SsaDef>()});
      }

      m_block = op.getDef();
    } else if (isBlockTerminator(op.getOpCode())) {
      m_block = SsaDef();
    } else if (m_block) {
      // If we are inside a loop, add metadata for the current op
      if (!loops.empty() && !op.getType().isVoidType()) {
        states.at(op.getDef()).loop = loops.back();
      }

      rewriteExitPhiUses(op, loops, states);
    }
  }
}

void SsaConstructionPass::runPass(Builder& builder) {
  SsaConstructionPass(builder).run();
}

auto SsaConstructionPass::runResolveTrivialPhiPass(Builder& builder) -> bool {
  return SsaConstructionPass(builder).resolveTrivialPhi();
}

void SsaConstructionPass::runInsertExitPhiPass(Builder& builder) {
  SsaConstructionPass(builder).insertExitPhi();
}

void SsaConstructionPass::resolveTempLoadStore() {
  auto iter = m_builder->getCode().first;

  while (iter != m_builder->end()) {
    switch (iter->getOpCode()) {
      case OpCode::kLabel            : iter = handleLabel(iter); break;

      case OpCode::kBranch           :
      case OpCode::kBranchConditional:
      case OpCode::kSwitch           :
      case OpCode::kReturn           :
      case OpCode::kUnreachable      : iter = handleBlockTerminator(iter); break;

      case OpCode::kPhi              : iter = handlePhi(iter); break;
      case OpCode::kTmpLoad          : iter = handleTmpLoad(iter); break;
      case OpCode::kTmpStore         : iter = handleTmpStore(iter); break;
      default                        : ++iter;
    }
  }

  while (!m_phis.empty()) {
    const auto [Block, Phi] = m_phis.back();
    m_phis.pop_back();

    evaluatePhi(Block, Phi);
  }
}

void SsaConstructionPass::removeTempDecls() {
  constexpr usize kMaxEmbeddedUses = 4U;

  auto            iter             = m_builder->getDeclarations().first;

  while (iter != m_builder->getDeclarations().last) {
    if (iter->getOpCode() != OpCode::kDclTmp) {
      ++iter;
      continue;
    }

    // Remove all uses, which should all be debug instructions
    SmallVector<SsaDef, kMaxEmbeddedUses> uses;
    m_builder->getUses(iter->getDef(), uses);

    for (const SsaDef Use : uses) {
      assert(m_builder->getOp(Use).isDeclarative());
      m_builder->remove(Use);
    }

    iter = m_builder->iter(m_builder->removeOp(*iter));
  }
}

auto SsaConstructionPass::handleLabel(Builder::Iterator op) -> Builder::Iterator {
  m_block = op->getDef();
  return ++op;
}

auto SsaConstructionPass::handleBlockTerminator(Builder::Iterator op) -> Builder::Iterator {
  // Reset local block tracking and make it easier to look up the block for a given branch
  m_metadata[op->getDef()] = dakt::exchange(m_block, SsaDef());
  return ++op;
}

auto SsaConstructionPass::handlePhi(Builder::Iterator op) -> Builder::Iterator {
  insertDef(m_block, m_metadata[op->getDef()], op->getDef());
  return ++op;
}

auto SsaConstructionPass::handleTmpLoad(Builder::Iterator op) -> Builder::Iterator {
  const SsaDef Value = lookupVariableInBlock(m_block, op->getOperand(0U).as<SsaDef>());
  assert(Value);

  return m_builder->iter(m_builder->rewriteDef(op->getDef(), Value));
}

auto SsaConstructionPass::handleTmpStore(Builder::Iterator op) -> Builder::Iterator {
  insertDef(m_block, op->getOperand(0U).as<SsaDef>(), op->getOperand(1U).as<SsaDef>());
  return m_builder->iter(m_builder->removeOp(*op));
}

auto SsaConstructionPass::lookupVariableInBlock(SsaDef block, SsaDef var) -> SsaDef {
  constexpr usize kMaxEmbeddedBlocks = 16U;

  /// Blocks that get the definition from their only predecessor
  SmallVector<SsaDef, kMaxEmbeddedBlocks> blocks;
  SsaDef                                  def;

  while (block) {
    const auto Entry = m_global_defs.find({.block = block, .var = var});

    if (Entry != m_global_defs.end() && Entry->second) {
      def = Entry->second;
      break;
    }

    const SsaDef Predecessor = findOnlyPredecessor(block);

    if (!Predecessor) {
      def = insertPhi(block, var);
      break;
    }

    blocks.push_back(dakt::exchange(block, Predecessor));
  }

  for (const SsaDef Block : blocks) {
    insertDef(Block, var, def);
  }

  return def;
}

void SsaConstructionPass::insertDef(SsaDef block, SsaDef var, SsaDef def) {
  m_global_defs.insert_or_assign({.block = block, .var = var}, def);
}

auto SsaConstructionPass::insertPhi(SsaDef block, SsaDef var) -> SsaDef {
  assert(m_builder->getOp(block).getOpCode() == OpCode::kLabel);

  const SsaDef Phi = m_builder->addAfter(block, Op::makePhi(m_builder->getOp(var).getType()));
  m_metadata[Phi]  = var;

  insertDef(block, var, Phi);

  m_phis.emplace_back(block, Phi);
  return Phi;
}

void SsaConstructionPass::evaluatePhi(SsaDef block, SsaDef phi) {
  Op op            = m_builder->getOp(phi);

  // Variable that this phi was for
  const SsaDef Var = m_metadata[phi];

  // Look up the definition in all predecessors
  for (const Op& use : m_builder->getUses(block)) {
    if (isBranchInstruction(use.getOpCode())) {
      const SsaDef Predecessor = m_metadata[use.getDef()];
      assert(Predecessor);

      op.addPhi(Predecessor, lookupVariableInBlock(Predecessor, Var));
    }
  }

  m_builder->rewriteOp(phi, dakt::move(op));
}

auto SsaConstructionPass::findOnlyPredecessor(SsaDef block) -> SsaDef {
  SsaDef predecessor;

  for (const Op& use : m_builder->getUses(block)) {
    if (!isBranchInstruction(use.getOpCode())) {
      continue;
    }

    if (predecessor) {
      return {};
    }

    predecessor = findBlockForTerminator(use.getDef());
  }

  return predecessor;
}

auto SsaConstructionPass::findBlockForTerminator(SsaDef def) -> SsaDef {
  assert(isBlockTerminator(m_builder->getOp(def).getOpCode()));

  SsaDef& block = m_metadata[def];

  if (!block) {
    block = findContainingBlock(*m_builder, def);
  }

  return block;
}

auto SsaConstructionPass::getOnlyUniquePhiOperand(SsaDef phi) -> SsaDef {
  assert(m_builder->getOp(phi).getOpCode() == OpCode::kPhi);

  // The phi itself stands for multiple different values
  SsaDef unique;

  forEachPhiOperand(m_builder->getOp(phi),
                    [phi, &unique](SsaDef /* block */, SsaDef value) -> void {
                      if (value != phi && value != unique) {
                        unique = unique ? phi : value;
                      }
                    });

  if (unique == phi) {
    return {};
  }

  return unique ? unique : m_builder->makeUndef(m_builder->getOp(phi).getType());
}

void SsaConstructionPass::rewriteExitPhiUses(const Op&                op,
                                             const LoopStack&         loops,
                                             Container<ExitPhiState>& states) {
  Op   newOp   = op;
  bool rewrite = false;

  for (uint32t i = 0U; i < newOp.getFirstLiteralOperandIndex(); i++) {
    const auto   Arg     = newOp.getOperand(i).as<SsaDef>();
    const SsaDef ExitPhi = getExitPhi(op, Arg, loops, states.at(Arg));

    if (ExitPhi) {
      newOp.setOperand(i, ExitPhi);
      rewrite = true;
    }
  }

  if (rewrite) {
    m_builder->rewriteOp(op.getDef(), dakt::move(newOp));
  }
}

auto SsaConstructionPass::getExitPhi(const Op&        op,
                                     SsaDef           arg,
                                     const LoopStack& loops,
                                     ExitPhiState&    state) -> SsaDef {
  if (state.exitPhi) {
    return state.exitPhi;
  }

  // Operand was not defined inside a loop
  if (!state.loop.header) {
    return {};
  }

  // Ignore phi instructions in the loop merge block of the loop that
  // declared the value. This is basically an exit phi already.
  if (state.loop.mergeBlock == m_block && op.getOpCode() == OpCode::kPhi) {
    return {};
  }

  // If we are still inside the declaring loop, ignore
  if (dakt::ranges::contains(loops, state.loop.header, &Loop::header)) {
    return {};
  }

  // Otherwise, insert a phi node inside the loop merge block
  state.exitPhi = createExitPhi(arg, state.loop.mergeBlock);
  return state.exitPhi;
}

auto SsaConstructionPass::createExitPhi(SsaDef def, SsaDef block) -> SsaDef {
  Op phi(OpCode::kPhi, m_builder->getOp(def).getType());

  for (const Op& use : m_builder->getUses(block)) {
    if (isBranchInstruction(use.getOpCode())) {
      phi.addPhi(findContainingBlock(*m_builder, use.getDef()), def);
    }
  }

  return m_builder->addAfter(block, dakt::move(phi));
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
