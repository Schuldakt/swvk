/// @file dominance.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Dominance relations between the blocks of a shader
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <limits>
#include <span>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <util/bit.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

namespace {

constexpr uint32t kBitsPerMask = bit::kBitsOf<uint64t>;

/// @returns Bit of a block in its mask element
constexpr auto maskBit(uint32t node) -> uint64t {
  return uint64t{1} << (node % kBitsPerMask);
}

} // namespace

DominanceGraph::DominanceGraph(const Builder& builder)
    : m_builder(&builder) {
  initBlocks();
  initLinks();

  computeDominators();
  computePostDominators();

  for (uint32t i = 0U; i < m_blocks.size(); i++) {
    NodeInfo& node  = m_node_infos.at(m_blocks[i].block);
    node.immDom     = findImmediateDominator(m_dom_masks, i);
    node.immPostDom = findImmediateDominator(m_post_dom_masks, i);
  }
}

auto DominanceGraph::dominates(SsaDef a, SsaDef b) const -> bool {
  return testMask(m_dom_masks, m_node_infos.at(b).index, m_node_infos.at(a).index);
}

auto DominanceGraph::postDominates(SsaDef a, SsaDef b) const -> bool {
  return testMask(m_post_dom_masks, m_node_infos.at(b).index, m_node_infos.at(a).index);
}

auto DominanceGraph::defDominates(SsaDef a, SsaDef b) const -> bool {
  if (!a || m_builder->getOp(a).isDeclarative()) {
    return true;
  }

  if (!b || m_builder->getOp(b).isDeclarative()) {
    return false;
  }

  const SsaDef BlockA = m_node_infos.at(a).blockDef;
  const SsaDef BlockB = m_node_infos.at(b).blockDef;

  if (BlockA != BlockB) {
    return dominates(BlockA, BlockB);
  }

  while (b != a && b != BlockB) {
    b = m_builder->getPrev(b);
  }

  return b == a;
}

auto DominanceGraph::getClosestCommonDominator(SsaDef a, SsaDef b) const -> SsaDef {
  constexpr usize kMaxEmbeddedBlocks             = 256U;

  // Go up from both blocks in turns until one path meets the other
  SmallVector<SsaDef, kMaxEmbeddedBlocks> blocks = {a, b};

  for (usize i = 0U; i < blocks.size(); i++) {
    const SsaDef Dominator = getImmediateDominator(blocks[i]);

    if (!Dominator) {
      continue;
    }

    if (dakt::ranges::contains(blocks, Dominator)) {
      return Dominator;
    }

    blocks.push_back(Dominator);
  }

  return {};
}

void DominanceGraph::initBlocks() {
  SsaDef block;

  for (const Op& op : *m_builder) {
    const OpCode Code = op.getOpCode();

    if (Code == OpCode::kLabel) {
      const auto Index = static_cast<uint32t>(m_blocks.size());

      block            = op.getDef();
      m_blocks.push_back({.block = block});
      m_node_infos[block].index = Index;

      if (!blockHasPredecessors(block)) {
        m_start_nodes.push_back(Index);
      }
    }

    m_node_infos[op.getDef()].blockDef = block;

    if (isBlockTerminator(Code)) {
      NodeInfo& node  = m_node_infos[block];
      node.terminator = op.getDef();

      if (!isBranchInstruction(Code)) {
        m_exit_nodes.push_back(node.index);
      }
    }
  }

  m_mask_count = (m_blocks.size() + kBitsPerMask - 1U) / kBitsPerMask;
}

void DominanceGraph::initLinks() {
  // Compute the number of successors and predecessors of each block
  for (BlockInfo& source : m_blocks) {
    forEachBranchTarget(m_builder->getOp(getBlockTerminator(source.block)),
                        [this, &source](SsaDef target) -> void {
                          source.succCount++;
                          m_blocks[m_node_infos.at(target).index].predCount++;
                        });
  }

  uint32t linkCount = 0U;

  for (BlockInfo& block : m_blocks) {
    block.predIndex  = linkCount;
    block.succIndex  = linkCount + block.predCount;
    linkCount       += block.predCount + block.succCount;
  }

  // Write the links, using the start of each range as the write position
  m_links.resize(linkCount);

  for (uint32t i = 0U; i < m_blocks.size(); i++) {
    forEachBranchTarget(m_builder->getOp(getBlockTerminator(m_blocks[i].block)),
                        [this, i](SsaDef target) -> void {
                          const uint32t Target                  = m_node_infos.at(target).index;
                          m_links[m_blocks[i].succIndex++]      = Target;
                          m_links[m_blocks[Target].predIndex++] = i;
                        });
  }

  for (BlockInfo& block : m_blocks) {
    block.predIndex -= block.predCount;
    block.succIndex -= block.succCount;
  }
}

void DominanceGraph::computeDominators() {
  m_dom_masks   = initMasks(m_start_nodes);

  bool progress = true;

  while (progress) {
    progress = false;

    for (uint32t i = 0U; i < m_blocks.size(); i++) {
      const BlockInfo& block = m_blocks[i];
      const auto       Links = dakt::span(m_links).subspan(block.predIndex, block.predCount);

      if (mergeMasks(m_dom_masks, i, Links)) {
        progress = true;
      }
    }
  }
}

void DominanceGraph::computePostDominators() {
  m_post_dom_masks = initMasks(m_exit_nodes);

  bool progress    = true;

  while (progress) {
    progress = false;

    // Scanning in reverse order drastically reduces the iteration count
    for (auto i = static_cast<uint32t>(m_blocks.size()); i != 0U; i--) {
      const BlockInfo& block = m_blocks[i - 1U];
      const auto       Links = dakt::span(m_links).subspan(block.succIndex, block.succCount);

      if (mergeMasks(m_post_dom_masks, i - 1U, Links)) {
        progress = true;
      }
    }
  }
}

auto DominanceGraph::initMasks(dakt::span<const uint32t> rootNodes) const -> MaskArray {
  MaskArray masks(m_mask_count * m_blocks.size(), dakt::numeric_limits<uint64t>::max());

  for (const uint32t Node : rootNodes) {
    const auto Row = dakt::span(masks).subspan(m_mask_count * Node, m_mask_count);

    dakt::ranges::fill(Row, uint64t{0});
    Row[Node / kBitsPerMask] = maskBit(Node);
  }

  return masks;
}

auto DominanceGraph::mergeMasks(MaskArray&                masks,
                                uint32t                   node,
                                dakt::span<const uint32t> links) const -> bool {
  const auto Row      = dakt::span(masks).subspan(m_mask_count * node, m_mask_count);
  bool       progress = false;

  for (const uint32t Link : links) {
    const auto LinkRow = dakt::span(masks).subspan(m_mask_count * Link, m_mask_count);

    for (usize i = 0U; i < m_mask_count; i++) {
      // Every block dominates itself
      const uint64t Self = i == node / kBitsPerMask ? maskBit(node) : 0U;
      const uint64t Mask = (Row[i] & LinkRow[i]) | Self;

      if (Row[i] != Mask) {
        Row[i]   = Mask;
        progress = true;
      }
    }
  }

  return progress;
}

auto DominanceGraph::findImmediateDominator(const MaskArray& masks, uint32t node) const -> SsaDef {
  const auto Row = dakt::span(masks).subspan(m_mask_count * node, m_mask_count);

  SsaDef     result;
  uint32t    selected = 0U;

  for (uint32t i = 0U; i < m_mask_count; i++) {
    for (const uint64t Bit : bit::BitMask(Row[i])) {
      const uint32t Index = (kBitsPerMask * i) + static_cast<uint32t>(Bit);

      if (Index == node || Index >= m_blocks.size()) {
        continue;
      }

      // The immediate dominator is dominated by all other dominators
      if (!result || testMask(masks, Index, selected)) {
        result   = m_blocks[Index].block;
        selected = Index;
      }
    }
  }

  return result;
}

auto DominanceGraph::testMask(const MaskArray& masks, uint32t node, uint32t dominator) const
  -> bool {
  return (masks[(m_mask_count * node) + (dominator / kBitsPerMask)] & maskBit(dominator)) != 0U;
}

auto DominanceGraph::blockHasPredecessors(SsaDef block) const -> bool {
  return dakt::ranges::any_of(m_builder->getUses(block), [](const Op& use) -> bool {
    return isBranchInstruction(use.getOpCode());
  });
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
