/// @file divergence.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Finds out which values are the same for multiple threads
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_DIVERGENCE_HXX
#define SWVK_DXBC_SPIRV_IR_DIVERGENCE_HXX

#include <core/config>

#include <array>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/container.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Divergence analysis
///
/// Computes the largest scope in which all threads have the same value for each definition. The
/// scope of a label or branch is the one in which all threads execute it together.
class DivergenceAnalysis {
  public:
    explicit DivergenceAnalysis(const Builder& builder          DAKTLIB_LIFETIMEBOUND,
                                const DominanceGraph& dominance DAKTLIB_LIFETIMEBOUND);

    /// @returns Largest scope in which a definition is uniform
    [[nodiscard]] auto getUniformScopeForDef(SsaDef def) const -> Scope {
      return def ? m_node_scopes.at(def).uniformScope : Scope::kGlobal;
    }

    /// @returns Whether a function returns the same result for the same inputs and has no side
    ///          effects
    [[nodiscard]] auto functionIsPure(SsaDef function) const -> bool {
      return !m_node_scopes.at(function).tainted;
    }

  private:
    struct NodeInfo {
        Scope uniformScope = Scope::kGlobal;
        /// Scope of all calls of a function
        Scope callScope    = Scope::kGlobal;
        /// Whether a function is not pure
        bool tainted       = false;
    };

    const Builder*           m_builder   = nullptr;
    const DominanceGraph*    m_dominance = nullptr;

    Container<NodeInfo>      m_node_scopes;

    SsaDef                   m_current_function;
    SsaDef                   m_current_block;

    SsaDef                   m_patch_constant_function;

    ShaderStage              m_stage                   = ShaderStage::kNone;

    dakt::array<uint32t, 3U> m_workgroup_size          = {};

    bool                     m_has_non_uniform_barrier = false;

    void                     gatherMetadata();

    /// @brief Updates the scope of every instruction once
    /// @returns Whether anything changed
    auto runAnalysisPass() -> bool;

    auto determineScope(const Op& op) -> Scope;

    /// @returns The smallest scope of all operands
    [[nodiscard]] auto determineScopeForArgs(const Op& op) const -> Scope;
    /// @returns The smallest scope of all operands and the current block
    [[nodiscard]] auto determineScopeForArgsAndBlock(const Op& op) const -> Scope;
    [[nodiscard]] auto determineScopeForInputLoad(const Op& op) const -> Scope;
    [[nodiscard]] auto determineScopeForInput(const Op& op) const -> Scope;
    [[nodiscard]] auto determineScopeForBuiltIn(const Op& op) const -> Scope;

    auto               determineScopeForBranch(const Op& op) -> Scope;
    auto               determineScopeForBarrier(const Op& op) -> Scope;
    auto               determineScopeForResourceLoad(const Op& op) -> Scope;
    auto               determineScopeForDerivative(const Op& op) -> Scope;
    auto               determineScopeForCall(const Op& op) -> Scope;

    [[nodiscard]] auto determineScopeForBlock(const Op& op) const -> Scope;
    /// @returns Scope of a loop's merge block
    [[nodiscard]] auto determineScopeForLoopMerge(const Op& loopHeader, Scope functionScope) const
      -> Scope;
    /// @returns Scope of the condition with which a loop is left
    [[nodiscard]] auto getLoopExitScope(const Op& loopHeader) const -> Scope;

    /// @brief Marks the current function as not pure
    void taintCurrentFunction();

    /// @brief Lowers the scope of a definition
    /// @returns Whether it was larger before
    auto adjustScopeForDef(SsaDef def, Scope scope) -> bool;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_DIVERGENCE_HXX
