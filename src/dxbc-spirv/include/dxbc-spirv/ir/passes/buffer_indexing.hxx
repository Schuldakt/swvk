/// @file buffer_indexing.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Merges chains of selects between buffer loads into indexed loads
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_BUFFER_INDEXING_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_BUFFER_INDEXING_HXX

#include <core/config>

#include <compare>
#include <span>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to turn buffer accesses that are unrolled, but selected with an index, back into
///        dynamically indexed loads
class BufferIndexingPass {
  public:
    struct Options {
        /// Whether buffer indexing is safe and robust
        bool allowDynamicIndexing = false;
    };

    explicit BufferIndexingPass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options);
    ~BufferIndexingPass()                                            = default;

    BufferIndexingPass(const BufferIndexingPass&)                    = delete;
    BufferIndexingPass(BufferIndexingPass&&)                         = delete;
    auto operator=(const BufferIndexingPass&) -> BufferIndexingPass& = delete;
    auto operator=(BufferIndexingPass&&) -> BufferIndexingPass&      = delete;

    /// @returns Whether the shader was changed
    auto        run() -> bool;

    static auto runPass(Builder& builder, const Options& options) -> bool;

  private:
    /// @brief A select that uses the result of a load
    struct LoadUse {
        SsaDef selectOp;
        /// The operand of the select
        SsaDef selectArg;
        /// The last instruction that extracts from the result
        SsaDef extractOp;
    };

    /// @brief A load that is selected if a variable has a certain value
    ///
    /// Sorting groups the loads that can be merged.
    struct IndexedLoad {
        SsaDef compareVar;
        /// Constant index of the component that is used, or null if the result is a scalar
        SsaDef loadExtract;
        /// Dynamic part of the buffer index, or null if the index is constant
        SsaDef  indexBase;
        uint32t indexOffset  = 0U;
        uint32t compareValue = 0U;

        SsaDef  loadOp;
        SsaDef  selectOp;
        /// Index of the operand of the select
        uint32t selectArg = 0U;

        /// @returns Whether only the offset and the value of the variable differ
        [[nodiscard]] auto isMergeCandidate(const IndexedLoad& other) const noexcept -> bool;

        /// @returns Whether both loads have the same index, given that the variable is multiplied
        ///          with a stride
        [[nodiscard]] auto        canMergeWithStride(const IndexedLoad& other,
                                                     uint32t            stride) const noexcept -> bool;

        [[nodiscard]] static auto compare(const IndexedLoad& a, const IndexedLoad& b) noexcept
          -> bool;
    };

    Builder*                  m_builder;
    Options                   m_options;

    [[nodiscard]] static auto getOptimalStride(dakt::span<const IndexedLoad> loads) -> uint32t;

    auto                      optimizeBuffer(SsaDef descriptor) -> bool;
    auto                      rewriteLoadAsIndexed(const IndexedLoad& load, uint32t stride) -> bool;
    /// @brief Replaces the first component of the address of a load
    [[nodiscard]] auto makeLoadAddress(const IndexedLoad& load, SsaDef index) -> SsaDef;

    /// @returns Users of all buffers that are arrays and not written to
    [[nodiscard]] auto getBufferUses() const -> dakt::vector<SsaDef>;
    [[nodiscard]] auto getIndexedLoads(SsaDef descriptor) const -> dakt::vector<IndexedLoad>;
    /// @returns False if the load has users for which it should be kept
    auto gatherIndexedLoads(const Op& load, dakt::vector<IndexedLoad>& loads) const -> bool;
    /// @returns False if the buffer index cannot be used
    auto setLoadIndex(IndexedLoad& load, const Op& address) const -> bool;
    void gatherLoadUses(SsaDef def, SsaDef extractOp, dakt::vector<LoadUse>& uses) const;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_BUFFER_INDEXING_HXX
