/// @file dominance.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Dominance relations between the blocks of a shader
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_DOMINANCE_HXX
#define SWVK_DXBC_SPIRV_IR_DOMINANCE_HXX

#include <core/config>

#include <cassert>
#include <span>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/container.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Dominance graph
///
/// A block dominates another one if every path from the start of the function to the other block
/// goes through it, and post-dominates it if every path from the other block to the end of the
/// function goes through it. Every block dominates and post-dominates itself.
class DominanceGraph {
  public:
    explicit DominanceGraph(const Builder& builder DAKTLIB_LIFETIMEBOUND);

    /// @returns Whether block @p a dominates block @p b
    [[nodiscard]] auto dominates(SsaDef a, SsaDef b) const -> bool;

    /// @returns Whether block @p a post-dominates block @p b
    [[nodiscard]] auto postDominates(SsaDef a, SsaDef b) const -> bool;

    /// @returns Immediate dominator of a block, or null for an entry block. Can be used to
    ///          traverse the dominance graph upwards.
    [[nodiscard]] auto getImmediateDominator(SsaDef def) const -> SsaDef {
      return m_node_infos.at(def).immDom;
    }

    /// @returns Immediate post-dominator of a block. Can be used to traverse the dominance graph
    ///          downwards. Null if a path returns instead of merging.
    [[nodiscard]] auto getImmediatePostDominator(SsaDef def) const -> SsaDef {
      return m_node_infos.at(def).immPostDom;
    }

    /// @returns Whether instruction @p a dominates instruction @p b. If both are in the same block,
    ///          this is the case if @p a comes first. Declarations dominate everything.
    [[nodiscard]] auto defDominates(SsaDef a, SsaDef b) const -> bool;

    /// @returns Closest block that dominates both blocks, or a null definition
    [[nodiscard]] auto getClosestCommonDominator(SsaDef a, SsaDef b) const -> SsaDef;

    /// @returns Label of the block that contains an instruction
    [[nodiscard]] auto getBlockForDef(SsaDef def) const -> SsaDef {
      return m_node_infos[def].blockDef;
    }

    /// @brief Sets the block for an instruction that was added or moved
    void setBlockForDef(SsaDef def, SsaDef block) {
      assert(!block || m_builder->getOp(block).getOpCode() == OpCode::kLabel);
      m_node_infos[def].blockDef = block;
    }

    /// @returns The instruction that terminates a block
    [[nodiscard]] auto getBlockTerminator(SsaDef def) const -> SsaDef {
      assert(m_builder->getOp(def).getOpCode() == OpCode::kLabel);
      return m_node_infos[def].terminator;
    }

  private:
    struct NodeInfo {
        /// Block that the instruction belongs to
        SsaDef blockDef;

        // Only used for labels

        /// Instruction that ends the block
        SsaDef terminator;
        /// Immediate dominator. Null if the block is unreachable or an entry block.
        SsaDef immDom;
        /// Immediate post-dominator. Null if a path returns before merging.
        SsaDef immPostDom;
        /// Index of the block
        uint32t index = 0U;
    };

    struct BlockInfo {
        SsaDef block;
        /// Range of predecessors in the array of links
        uint32t predIndex = 0U;
        uint32t predCount = 0U;
        /// Range of successors in the array of links
        uint32t succIndex = 0U;
        uint32t succCount = 0U;
    };

    /// One row of bits for each block. A set bit is a block that dominates it.
    using MaskArray                   = dakt::vector<uint64t>;

    const Builder*          m_builder = nullptr;

    dakt::vector<BlockInfo> m_blocks;

    /// Indices of the blocks without predecessors, and of the ones that leave the function
    dakt::vector<uint32t> m_start_nodes;
    dakt::vector<uint32t> m_exit_nodes;

    MaskArray             m_dom_masks;
    MaskArray             m_post_dom_masks;

    /// Number of array elements in a row of the masks
    usize m_mask_count = 0U;

    /// Block indices of the predecessors and successors of every block
    dakt::vector<uint32t> m_links;

    Container<NodeInfo>   m_node_infos;

    void                  initBlocks();
    void                  initLinks();

    void                  computeDominators();
    void                  computePostDominators();

    /// @returns Masks in which all blocks dominate each other, except for the given ones, which
    ///          are only dominated by themselves
    [[nodiscard]] auto initMasks(dakt::span<const uint32t> rootNodes) const -> MaskArray;

    /// @brief Removes the dominators of a block that do not dominate one of the blocks before it
    /// @param masks The masks
    /// @param node The block
    /// @param links The blocks before it: predecessors, or successors for post-dominance
    /// @returns Whether anything changed
    auto mergeMasks(MaskArray& masks, uint32t node, dakt::span<const uint32t> links) const -> bool;

    [[nodiscard]] auto findImmediateDominator(const MaskArray& masks, uint32t node) const -> SsaDef;

    /// @returns Whether @p dominator dominates @p node
    [[nodiscard]] auto testMask(const MaskArray& masks, uint32t node, uint32t dominator) const
      -> bool;

    [[nodiscard]] auto blockHasPredecessors(SsaDef block) const -> bool;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_DOMINANCE_HXX
