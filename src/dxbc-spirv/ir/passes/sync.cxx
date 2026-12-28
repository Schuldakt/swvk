/// @file sync.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Fixes up the synchronization of resources and shared memory
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <span>
#include <unordered_map>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/divergence.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/ssa.hxx>
#include <dxbc-spirv/ir/passes/sync.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/util/log.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

constexpr usize kMaxEmbeddedDefs = 64U;

using DefList                    = SmallVector<SsaDef, kMaxEmbeddedDefs>;

[[nodiscard]] auto getUavFlags(const Op& op) -> UavFlags {
  constexpr uint32t kUavFlagsOperand = 5U;

  assert(op.getOpCode() == OpCode::kDclUav);
  return op.getOperand(kUavFlagsOperand).as<UavFlags>();
}

/// @returns Whether a declaration is a storage resource that is both read and written
[[nodiscard]] auto isReadWriteUav(const Op& op) -> bool {
  return op.getOpCode()
         == OpCode::kDclUav
         && !getUavFlags(op).any(UavFlag::kReadOnly, UavFlag::kWriteOnly);
}

[[nodiscard]] auto isRasterizerOrderedUav(const Op& op) -> bool {
  return op.getOpCode() == OpCode::kDclUav && getUavFlags(op).test(UavFlag::kRasterizerOrdered);
}

/// @returns Whether an instruction is a barrier for a type of memory
[[nodiscard]] auto isBarrierFor(const Op& op, MemoryType type) -> bool {
  return op.getOpCode() == OpCode::kBarrier && op.getOperand(2U).as<MemoryTypeFlags>().test(type);
}

/// @brief What an atomic instruction does to memory
enum class AtomicAccess : uint8t {
  kLoad,
  kStore,
  kReadWrite,
};

/// @param arg Argument of the atomic instruction
/// @param isUsed Whether the result is used
[[nodiscard]] auto classifyAtomic(AtomicOp atomicOp, const Op& arg, bool isUsed) -> AtomicAccess {
  const bool bIsZero = arg.isConstant() && arg.getOperand(0U).as<uint64t>() == 0U;

  switch (atomicOp) {
    // Nothing changes if the expected and the desired value are the same
    case AtomicOp::kCompareExchange:
      return arg.getOpCode()
                 == OpCode::kCompositeConstruct
                 && arg.getOperand(0U).as<SsaDef>()
                 == arg.getOperand(1U).as<SsaDef>()
               ? AtomicAccess::kLoad
               : AtomicAccess::kReadWrite;

    case AtomicOp::kExchange: return isUsed ? AtomicAccess::kReadWrite : AtomicAccess::kStore;

    case AtomicOp::kAdd     :
    case AtomicOp::kSub     :
    case AtomicOp::kOr      :
    case AtomicOp::kXor     :
    case AtomicOp::kUMax    : return bIsZero ? AtomicAccess::kLoad : AtomicAccess::kReadWrite;

    // These always write zero, and are an exchange if the result is used
    case AtomicOp::kAnd     :
    case AtomicOp::kUMin    : return bIsZero ? AtomicAccess::kStore : AtomicAccess::kReadWrite;

    default                 : return AtomicAccess::kReadWrite;
  }
}

/// @brief Adds barriers between accesses to the same variable in a compute shader
class BarrierInserter {
  public:
    BarrierInserter(Builder& builder         DAKTLIB_LIFETIMEBOUND,
                    const SyncPass::Options& options,
                    Scope                    uavScope)
        : m_builder(&builder)
        , m_lds_barriers(options.insertLdsBarriers)
        , m_uav_barriers(options.insertUavBarriers)
        , m_uav_scope(uavScope)
        , m_dominance(builder)
        , m_divergence(builder, m_dominance) {}

    /// @brief Resolves hazards between every pair of instructions that access a variable
    void               processAccesses(dakt::span<const SsaDef> accesses, MemoryType type);

    [[nodiscard]] auto getInsertedCount() const noexcept -> uint32t { return m_inserted_count; }

  private:
    Builder*           m_builder;
    bool               m_lds_barriers;
    bool               m_uav_barriers;
    Scope              m_uav_scope;

    DominanceGraph     m_dominance;
    DivergenceAnalysis m_divergence;

    /// Memory types of the barriers in a block, for blocks that were looked at
    dakt::unordered_map<SsaDef, MemoryTypeFlags> m_block_barriers;

    uint32t                                      m_inserted_count = 0U;

    void resolveHazard(const Op& src, const Op& dst, MemoryType type);

    /// @returns Whether the hazard is resolved. If not, there is no barrier between the source and
    ///          the end of the block, and the destination does not follow it.
    [[nodiscard]] auto resolveWithinBlock(const Op& src, const Op& dst, MemoryType type) -> bool;
    [[nodiscard]] auto hasBarrierBefore(SsaDef def, MemoryType type) const -> bool;

    /// @returns The innermost dominator of the destination that can be reached from the source
    ///          without a barrier, or a null definition
    [[nodiscard]] auto findReachableDominator(SsaDef srcBlock, SsaDef dstBlock, MemoryType type)
      -> SsaDef;
    [[nodiscard]] auto
    hasBarrierInDominators(SsaDef srcBlock, SsaDef dstBlock, SsaDef dominator, MemoryType type)
      -> bool;

    /// @returns Whether another block has a barrier. The source block is known to have none that
    ///          matters.
    [[nodiscard]] auto isSynchronized(SsaDef block, SsaDef srcBlock, MemoryType type) -> bool {
      return block != srcBlock && scanBlockBarriers(block).test(type);
    }

    auto scanBlockBarriers(SsaDef block) -> MemoryTypeFlags;
    void insertBarrierBefore(SsaDef ref);
};

void BarrierInserter::processAccesses(dakt::span<const SsaDef> accesses, MemoryType type) {
  for (usize i = 0U; i < accesses.size(); i++) {
    const Op& src = m_builder->getOp(accesses[i]);

    if (src.isDeclarative()) {
      continue;
    }

    for (const SsaDef Def : accesses.subspan(i + 1U)) {
      const Op& dst = m_builder->getOp(Def);

      if (!dst.isDeclarative()) {
        resolveHazard(src, dst, type);
      }
    }
  }
}

void BarrierInserter::resolveHazard(const Op& src, const Op& dst, MemoryType type) {
  // There are no known problems with two stores, or two atomics
  if (src.getOpCode() == dst.getOpCode()) {
    return;
  }

  if (resolveWithinBlock(src, dst, type) || hasBarrierBefore(dst.getDef(), type)) {
    return;
  }

  const SsaDef SrcBlock  = m_dominance.getBlockForDef(src.getDef());
  const SsaDef DstBlock  = m_dominance.getBlockForDef(dst.getDef());
  SsaDef       dominator = findReachableDominator(SrcBlock, DstBlock, type);

  if (!dominator || hasBarrierInDominators(SrcBlock, DstBlock, dominator, type)) {
    return;
  }

  // Find the last post-dominator that still dominates the destination, to insert the barrier as
  // late as possible. This also needs fewer barriers than inserting them next to an access.
  for (SsaDef next = m_dominance.getImmediatePostDominator(dominator);
       next && m_dominance.dominates(next, DstBlock);
       next = m_dominance.getImmediatePostDominator(dominator)) {
    dominator = next;
  }

  // The barrier has to come after the source access
  if (dominator == SrcBlock) {
    insertBarrierBefore(m_dominance.getBlockTerminator(dominator));
    return;
  }

  auto iter = m_builder->iter(dominator);

  while (iter->getOpCode() == OpCode::kLabel || iter->getOpCode() == OpCode::kPhi) {
    ++iter;
  }

  insertBarrierBefore(iter->getDef());
}

auto BarrierInserter::resolveWithinBlock(const Op& src, const Op& dst, MemoryType type) -> bool {
  auto iter = m_builder->iter(src.getDef());

  while (!isBlockTerminator(iter->getOpCode())) {
    if (isBarrierFor(*iter, type)) {
      return true;
    }

    if (iter->getDef() == dst.getDef()) {
      insertBarrierBefore(dst.getDef());
      return true;
    }

    ++iter;
  }

  return false;
}

auto BarrierInserter::hasBarrierBefore(SsaDef def, MemoryType type) const -> bool {
  auto iter = m_builder->iter(def);

  while (iter->getOpCode() != OpCode::kLabel) {
    if (isBarrierFor(*iter, type)) {
      return true;
    }

    --iter;
  }

  return false;
}

auto BarrierInserter::findReachableDominator(SsaDef srcBlock, SsaDef dstBlock, MemoryType type)
  -> SsaDef {
  if (m_dominance.dominates(srcBlock, dstBlock)) {
    return srcBlock;
  }

  // Search all paths from the source to the destination. Post-dominance does not help since it
  // does not work with loops.
  DefList    blocks;
  SsaDef     dominator;

  const auto AddTargets = [this, &blocks](SsaDef block) -> void {
    forEachBranchTarget(m_builder->getOp(m_dominance.getBlockTerminator(block)),
                        [&blocks](SsaDef target) -> void {
                          if (!dakt::ranges::contains(blocks, target)) {
                            blocks.push_back(target);
                          }
                        });
  };

  AddTargets(srcBlock);

  for (usize i = 0U; i < blocks.size() && dominator != dstBlock; i++) {
    const SsaDef Block = blocks[i];

    if (isSynchronized(Block, srcBlock, type)) {
      continue;
    }

    if (!m_dominance.dominates(Block, dstBlock)) {
      AddTargets(Block);
    } else if (!dominator || m_dominance.dominates(dominator, Block)) {
      dominator = Block;
    }
  }

  return dominator;
}

auto BarrierInserter::hasBarrierInDominators(SsaDef     srcBlock,
                                             SsaDef     dstBlock,
                                             SsaDef     dominator,
                                             MemoryType type) -> bool {
  SsaDef block = dstBlock;

  while (block != dominator) {
    block = m_dominance.getImmediateDominator(block);

    if (block && isSynchronized(block, srcBlock, type)) {
      return true;
    }
  }

  return false;
}

auto BarrierInserter::scanBlockBarriers(SsaDef block) -> MemoryTypeFlags {
  const auto [Entry, IsNew] = m_block_barriers.try_emplace(block);

  if (IsNew) {
    for (auto iter = m_builder->iter(block); !isBlockTerminator(iter->getOpCode()); ++iter) {
      if (iter->getOpCode() == OpCode::kBarrier) {
        Entry->second |= iter->getOperand(2U).as<MemoryTypeFlags>();
      }
    }
  }

  return Entry->second;
}

void BarrierInserter::insertBarrierBefore(SsaDef ref) {
  SsaDef block = m_dominance.getBlockForDef(ref);

  // There is no information about barriers that were just inserted
  if (!block) {
    block = findContainingBlock(*m_builder, ref);
  }

  const Scope     ExecScope = m_divergence.getUniformScopeForDef(block) >= Scope::kWorkgroup
                                ? Scope::kWorkgroup
                                : Scope::kSubgroup;
  Scope           memScope  = ExecScope;
  MemoryTypeFlags memTypes;

  if (m_lds_barriers) {
    memScope  = dakt::max(memScope, Scope::kWorkgroup);
    memTypes |= MemoryType::kLds;
  }

  if (m_uav_barriers) {
    memScope  = dakt::max(memScope, m_uav_scope);
    memTypes |= MemoryType::kUav;
  }

  m_builder->addBefore(ref, Op::makeBarrier(ExecScope, memScope, memTypes));

  scanBlockBarriers(block);
  m_block_barriers[block] |= memTypes;
  m_inserted_count++;
}

} // namespace

SyncPass::SyncPass(Builder& builder, const Options& options)
    : m_builder(&builder)
    , m_options(options) {
  for (const Op& op : builder.getDeclarations()) {
    if (op.getOpCode() == OpCode::kEntryPoint) {
      m_entry_function = op.getOperand(0U).as<SsaDef>();
      m_stage          = op.getOperand(op.getFirstLiteralOperandIndex()).as<ShaderStage>();
      break;
    }
  }

  if (!m_entry_function) {
    util::logError("No entry point found");
  }
}

void SyncPass::run() {
  if (!hasSharedVariables()) {
    return;
  }

  processAtomicsAndBarriers();

  if (m_options.insertRovLocks) {
    insertRovLocks();
  }

  if (m_options.insertLdsBarriers || m_options.insertUavBarriers) {
    insertBarriers();
  }
}

void SyncPass::runPass(Builder& builder, const Options& options) {
  SyncPass(builder, options).run();
}

void SyncPass::processAtomicsAndBarriers() {
  const Scope UavScope = getUavMemoryScope();
  auto        iter     = m_builder->getCode().first;

  while (iter != m_builder->end()) {
    switch (iter->getOpCode()) {
      case OpCode::kBarrier:
        handleBarrier(*iter, UavScope);
        ++iter;
        break;

      // Counters are always read and written
      case OpCode::kLdsAtomic:
      case OpCode::kBufferAtomic:
      case OpCode::kImageAtomic:
      case OpCode::kMemoryAtomic: iter = handleAtomic(iter); break;

      default                   : ++iter;
    }
  }
}

auto SyncPass::handleAtomic(Builder::Iterator op) -> Builder::Iterator {
  const SsaDef Def = op->getDef();

  if (m_builder->getUseCount(Def) == 0U) {
    m_builder->setOpType(Def, Type());
  }

  // Images have a layer operand
  const uint32t      ArgOperand = op->getOpCode() == OpCode::kImageAtomic ? 3U : 2U;
  const auto         AtomicType = op->getOperand(op->getFirstLiteralOperandIndex()).as<AtomicOp>();
  const Op&          arg        = m_builder->getOpForOperand(*op, ArgOperand);
  const bool         bIsUsed    = !op->getType().isVoidType();
  const AtomicAccess Access     = classifyAtomic(AtomicType, arg, bIsUsed);

  if (Access == AtomicAccess::kReadWrite) {
    return ++op;
  }

  const bool bIsLoad = Access == AtomicAccess::kLoad;

  if (bIsLoad && !bIsUsed) {
    // Nothing is left but the synchronization. The caller processes the new barrier.
    const bool bIsLds = op->getOpCode() == OpCode::kLdsAtomic;
    m_builder->rewriteOp(Def,
                         Op::makeBarrier(Scope::kThread,
                                         bIsLds ? Scope::kWorkgroup : Scope::kGlobal,
                                         bIsLds ? MemoryType::kLds : MemoryType::kUav));
    return op;
  }

  Op newOp(op->getOpCode(), op->getType());
  newOp.setFlags(op->getFlags());

  for (uint32t i = 0U; i < ArgOperand; i++) {
    newOp.addOperand(op->getOperand(i));
  }

  if (bIsLoad) {
    newOp.addOperands(SsaDef(), AtomicOp::kLoad);
  } else {
    newOp.addOperands(arg.getDef(), bIsUsed ? AtomicOp::kExchange : AtomicOp::kStore);
  }

  m_builder->rewriteOp(Def, dakt::move(newOp));
  return ++op;
}

void SyncPass::handleBarrier(const Op& op, Scope uavScope) {
  const auto ControlScope = op.getOperand(0U).as<Scope>();
  const auto MemoryTypes  = op.getOperand(2U).as<MemoryTypeFlags>();
  auto       memoryScope  = op.getOperand(1U).as<Scope>();

  if (MemoryTypes.test(MemoryType::kUav)) {
    memoryScope = uavScope;
  } else if (MemoryTypes.isClear()) {
    memoryScope = Scope::kThread;
  }

  m_builder->rewriteOp(op.getDef(), Op::makeBarrier(ControlScope, memoryScope, MemoryTypes));
}

void SyncPass::insertRovLocks() {
  if (!hasRovResources()) {
    return;
  }

  // Wrap the entire entry point in a lock. It would be possible to find uniform blocks around the
  // accesses instead, but content that uses rasterizer-ordered resources is very rare.
  const SsaDef MainFunction =
    m_builder->addAfter(m_entry_function, Op::makeFunction(Type(ScalarType::kVoid)));
  m_builder->add(Op::makeDebugName(MainFunction, "main_rov_locked"));

  m_builder->setCursor(m_entry_function);
  m_builder->add(Op::makeLabel());
  m_builder->add(Op::makeRovScopedLockBegin(MemoryType::kUav, RovScope::kPixel));
  m_builder->add(Op::makeFunctionCall(Type(ScalarType::kVoid), MainFunction));
  m_builder->add(Op::makeRovScopedLockEnd(MemoryType::kUav));
  m_builder->add(Op::makeReturn());

  const SsaDef FunctionEnd = m_builder->add(Op::makeFunctionEnd());
  m_builder->reorderBefore(SsaDef(), m_entry_function, FunctionEnd);
}

void SyncPass::insertBarriers() {
  // There are no known cases where barriers are needed in other stages
  if (m_stage != ShaderStage::kCompute) {
    return;
  }

  SsaConstructionPass::runInsertExitPhiPass(*m_builder);

  BarrierInserter inserter(*m_builder, m_options, getUavMemoryScope());

  for (const Op& op : m_builder->getDeclarations()) {
    DefList accesses;

    if (op.getOpCode() == OpCode::kDclLds && m_options.insertLdsBarriers) {
      m_builder->getUses(op.getDef(), accesses);
      inserter.processAccesses(accesses, MemoryType::kLds);
    } else if (isReadWriteUav(op) && m_options.insertUavBarriers) {
      for (const Op& use : m_builder->getUses(op.getDef())) {
        if (use.getOpCode() == OpCode::kDescriptorLoad) {
          m_builder->getUses(use.getDef(), accesses);
        }
      }

      inserter.processAccesses(accesses, MemoryType::kUav);
    }
  }

  if (inserter.getInsertedCount() != 0U) {
    util::logDebug("Inserted ", inserter.getInsertedCount(), " barriers.");
  }

  SsaConstructionPass::runResolveTrivialPhiPass(*m_builder);
}

auto SyncPass::hasSharedVariables() const -> bool {
  return dakt::ranges::any_of(m_builder->getDeclarations(), [](const Op& op) -> bool {
    return op.getOpCode() == OpCode::kDclLds || isReadWriteUav(op) || isRasterizerOrderedUav(op);
  });
}

auto SyncPass::hasRovResources() const -> bool {
  return m_stage
         == ShaderStage::kPixel
         && dakt::ranges::any_of(m_builder->getDeclarations(), isRasterizerOrderedUav);
}

auto SyncPass::getUavMemoryScope() const -> Scope {
  if (m_stage != ShaderStage::kCompute || !m_options.allowWorkgroupCoherence) {
    return Scope::kGlobal;
  }

  const bool bHasCoherentUav =
    dakt::ranges::any_of(m_builder->getDeclarations(), [](const Op& op) -> bool {
      return isReadWriteUav(op) && getUavFlags(op).test(UavFlag::kCoherent);
    });

  return bHasCoherentUav ? Scope::kGlobal : Scope::kWorkgroup;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
