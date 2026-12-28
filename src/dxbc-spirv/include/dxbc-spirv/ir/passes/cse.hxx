/// @file cse.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Eliminates common subexpressions
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_CSE_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_CSE_HXX

#include <core/config>

#include <unordered_set>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Common subexpression elimination pass
class CsePass {
  public:
    struct Options {
        /// Whether relocating descriptor loads is safe
        bool relocateDescriptorLoad  = false;
        /// Whether to try and eliminate overlapping partial buffer loads, in particular, scalar
        /// loads that overlap with a vector load
        bool resolveOverlappingLoads = false;
    };

    CsePass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options);
    ~CsePass()                                 = default;

    CsePass(const CsePass&)                    = delete;
    CsePass(CsePass&&)                         = delete;
    auto operator=(const CsePass&) -> CsePass& = delete;
    auto operator=(CsePass&&) -> CsePass&      = delete;

    /// @brief Runs the pass
    /// @returns Whether any progress was made
    auto run() -> bool;

    /// @brief Creates and runs the pass. See @ref run.
    static auto runPass(Builder& builder, const Options& options) -> bool;

  private:
    enum class OpClass : uint8t {
      /// Neither of the others, such as control flow
      kOther          = 0U,
      kHasSideEffects = 1U,
      kCanDeduplicate = 2U,
    };

    /// @brief Hashes everything but the definition
    struct OpHash {
        [[nodiscard]] auto operator()(const Op& op) const noexcept -> usize;
    };

    struct OpEqual {
        [[nodiscard]] auto operator()(const Op& a, const Op& b) const noexcept -> bool {
          return a.isEquivalent(b);
        }
    };

    using OpSet                                   = dakt::unordered_multiset<Op, OpHash, OpEqual>;

    /// Definitions of two loads, or null for one that was replaced
    using LoadPair                                = dakt::pair<SsaDef, SsaDef>;

    /// Number of buffers and loads that are stored on the stack
    static constexpr usize      kMaxEmbeddedLoads = 64U;

    Builder*                    m_builder         = nullptr;
    Options                     m_options;

    DominanceGraph              m_dom;

    dakt::unordered_set<SsaDef> m_pure_functions;

    bool                        m_function_is_pure = false;
    SsaDef                      m_function_def;

    auto                        resolveDuplicateInstructions() -> bool;

    /// @brief Finds an equivalent instruction that can replace the given one, and moves it to a
    ///        block that dominates both if necessary
    /// @returns Its definition, or null if there is none
    auto findReplacement(const OpSet& ops, const Op& op) -> SsaDef;

    /// @brief Finds a block that an instruction can be moved to in order to replace an equivalent
    /// one
    /// @param op The instruction
    /// @param otherDef The equivalent instruction
    /// @returns Label of the block, or null if there is none
    [[nodiscard]] auto findRelocationBlock(const Op& op, SsaDef otherDef) const -> SsaDef;

    /// @returns Whether all operands of an instruction dominate another one
    [[nodiscard]] auto operandsDominate(const Op& op, SsaDef def) const -> bool;

    /// @brief Keeps track of functions without side effects, so that calls can be deduplicated
    void trackFunction(const Op& op);

    void resolveDuplicatePhis(SsaDef block);

    auto resolveOverlappingLoads() -> bool;
    auto resolveOverlappingLoads(ResourceKind kind, SsaDef descriptor) -> bool;

    /// @brief Replaces two overlapping loads, the first of which dominates the second
    auto resolveLoads(ResourceKind kind, const Op& a, const Op& b) -> LoadPair;

    /// @brief Splits a raw buffer load into scalar loads
    /// @returns Whether the load was a vector
    auto scalarizeRawLoad(SsaDef load) -> bool;

    auto resolveLoadsStructured(const Op& a, const Op& b) -> LoadPair;

    /// @returns Index constant that selects the part of a larger load that a smaller one reads
    /// @param first First index of the address that only the smaller load has
    /// @param count Number of indices in the address of the smaller load
    auto               makeExtractIndex(SsaDef smallLoad, uint32t first, uint32t count) -> SsaDef;

    [[nodiscard]] auto loadsOverlap(const Op& a, const Op& b) const -> bool;

    [[nodiscard]] auto classifyOp(const Op& op) const -> OpClass;

    /// @returns Whether an instruction is cheap enough to be moved to a different block
    [[nodiscard]] auto isTrivialOp(const Op& op) const -> bool;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_CSE_HXX
