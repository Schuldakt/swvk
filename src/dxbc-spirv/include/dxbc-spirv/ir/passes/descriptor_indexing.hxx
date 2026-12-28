/// @file descriptor_indexing.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Merges resources that are selected with branches into indexed resource arrays
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_DESCRIPTOR_INDEXING_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_DESCRIPTOR_INDEXING_HXX

#include <core/config>

#include <array>
#include <string>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/divergence.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to deduplicate and optimize indexed descriptors
class DescriptorIndexingPass {
  public:
    struct Options {
        /// Whether to optimize conditional access to separate shader resources to a descriptor
        /// array. This works if the instructions that access them are identical except for the
        /// resource.
        bool optimizeDescriptorIndexing = false;
    };

    explicit DescriptorIndexingPass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options);
    ~DescriptorIndexingPass()                                                = default;

    DescriptorIndexingPass(const DescriptorIndexingPass&)                    = delete;
    DescriptorIndexingPass(DescriptorIndexingPass&&)                         = delete;
    auto operator=(const DescriptorIndexingPass&) -> DescriptorIndexingPass& = delete;
    auto operator=(DescriptorIndexingPass&&) -> DescriptorIndexingPass&      = delete;

    /// @returns Whether the shader was changed
    auto run() -> bool;

    /// @brief Merges declarations of the same kind of resource with overlapping registers
    /// @returns Whether any descriptor load was changed
    auto        deduplicateBindings() -> bool;

    static auto runPass(Builder& builder, const Options& options) -> bool;
    static auto runDeduplicateBindingPass(Builder& builder, const Options& options) -> bool;

  private:
    using ComponentDefs = dakt::array<SsaDef, util::kMaxComponents>;

    /// @brief A set of branches that access one resource each, depending on an index
    struct ResourceAccessInfo {
        /// Resource for the lowest index
        SsaDef baseResource;
        /// Block that ends with the first branch
        SsaDef baseBlock;
        /// One of the instructions that access a resource
        Op     accessOp;
        SsaDef indexVar;
        /// Range of the index. The upper bound is exclusive.
        int64t  indexLo        = 0;
        int64t  indexHi        = 0;
        uint32t regSpace       = 0U;
        uint32t regIndex       = 0U;
        /// Phi that selects the result, for every component of the result
        ComponentDefs phi      = {};
        /// Value that the phi has if the index is out of range
        ComponentDefs fallback = {};
    };

    /// @brief An access and the component of its result, or a null definition
    using AccessComponent = dakt::pair<SsaDef, uint32t>;

    Builder*                         m_builder;
    Options                          m_options;

    dakt::vector<ResourceAccessInfo> m_indexable_info;

    void                             rewriteIndexedResource(const ResourceAccessInfo& info,
                                                            const DominanceGraph&     dominance,
                                                            const DivergenceAnalysis& divergence);

    [[nodiscard]] auto declareResourceArray(const ResourceAccessInfo& info, uint32t count)
      -> SsaDef;
    [[nodiscard]] auto computeDescriptorIndex(const ResourceAccessInfo& info, SsaDef ref) -> SsaDef;
    /// @param condition Whether the index is in range. Null if there are no fallback values.
    void rewritePhis(const ResourceAccessInfo& info, SsaDef access, SsaDef condition, SsaDef ref);

    auto mergeBindings(const Op& a, const Op& b) -> bool;
    auto rewriteDescriptorLoads(SsaDef oldBinding, SsaDef newBinding, uint32t descriptorIndex)
      -> bool;

    void gatherIndexableResourceInfos();
    void gatherIndexableInfoForPhi(const Op& phi);
    void gatherIndexableInfoForIf(const Op& phi, const Op& branch, SsaDef block);
    void gatherIndexableInfoForSwitch(const Op& phi, const Op& branch, SsaDef block);

    /// @brief Adds the ranges of an if in the else block of another one
    void mergeNestedIf(ResourceAccessInfo& info, uint32t component) const;
    /// @brief Adds the access of one case of a switch
    /// @returns Whether it is compatible with the other cases
    auto mergeCase(ResourceAccessInfo& info, const Op& phi, int64t value, SsaDef block) const
      -> bool;

    void addIndexableInfo(const ResourceAccessInfo& info);

    /// @returns Label of the selection that a phi is in the merge block of, or a null definition
    [[nodiscard]] auto        findSelectionForPhi(const Op& phi) const -> SsaDef;

    [[nodiscard]] auto        isEligibleAccessOp(const Op& op) const -> bool;
    [[nodiscard]] auto        isEquivalentAccessOp(const Op& a, const Op& b) const -> bool;
    [[nodiscard]] static auto isEquivalentResource(const Op& a, const Op& b) -> bool;
    /// @returns Whether both describe the same accesses, not counting the components
    [[nodiscard]] auto isSameAccess(const ResourceAccessInfo& a, const ResourceAccessInfo& b) const
      -> bool;

    [[nodiscard]] auto        extractAccessOp(const Op& op) const -> AccessComponent;
    [[nodiscard]] auto        getResourceForAccessOp(const Op& op) const -> const Op&;
    [[nodiscard]] auto        getDebugName(SsaDef def) const -> dakt::string;

    [[nodiscard]] static auto findPhiValue(const Op& phi, SsaDef block) -> SsaDef;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_DESCRIPTOR_INDEXING_HXX
