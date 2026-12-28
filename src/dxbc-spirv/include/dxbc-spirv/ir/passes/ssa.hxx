/// @file ssa.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resolves temporary variables into SSA form
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_SSA_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_SSA_HXX

#include <core/config>

#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/container.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/util/hash.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to resolve loads and stores of temporary variables (@c DclTmp) into SSA form
///
/// The algorithm is based on 'Simple and Efficient Construction of Static Single Assignment Form'
/// (Braun, Buchwald et al.). The paper can be found at: https://c9x.me/compile/bib/braun13cc.pdf
class SsaConstructionPass {
  public:
    explicit SsaConstructionPass(Builder& builder DAKTLIB_LIFETIMEBOUND)
        : m_builder(&builder) {}

    ~SsaConstructionPass()                                             = default;

    SsaConstructionPass(const SsaConstructionPass&)                    = delete;
    SsaConstructionPass(SsaConstructionPass&&)                         = delete;
    auto operator=(const SsaConstructionPass&) -> SsaConstructionPass& = delete;
    auto operator=(SsaConstructionPass&&) -> SsaConstructionPass&      = delete;

    void run();

    /// @brief Eliminates phis that only have one value
    /// @returns Whether any phis were removed. None remain in either case.
    auto resolveTrivialPhi() -> bool;

    /// @brief Inserts exit phis for variables defined inside a loop
    ///
    /// These phis are trivial and may be removed again by @ref resolveTrivialPhi.
    void insertExitPhi();

    /// @brief Initializes and runs the pass
    static void runPass(Builder& builder);

    /// @brief Initializes the pass and resolves trivial phis
    ///
    /// The regular SSA construction pass does this as well, but it may be required after passes
    /// that change control flow or merge arithmetic operations.
    /// @returns Whether any phis were removed
    static auto runResolveTrivialPhiPass(Builder& builder) -> bool;

    /// @brief Initializes the pass and inserts exit phis
    static void runInsertExitPhiPass(Builder& builder);

  private:
    /// @brief Key to look up the definition of a variable per block
    struct TempKey {
        SsaDef             block;
        SsaDef             var;

        [[nodiscard]] auto operator==(const TempKey& other) const noexcept -> bool = default;
    };

    struct TempKeyHash {
        [[nodiscard]] auto operator()(const TempKey& key) const noexcept -> usize {
          const dakt::hash<SsaDef> Hash;
          return util::hashCombine(Hash(key.block), Hash(key.var));
        }
    };

    /// @brief Header and merge block of a loop
    struct Loop {
        SsaDef header;
        SsaDef mergeBlock;
    };

    /// @brief Exit phi properties of a definition
    struct ExitPhiState {
        /// Innermost loop that contains the definition, if any
        Loop   loop;
        SsaDef exitPhi;
    };

    static constexpr usize kMaxEmbeddedLoops = 64U;

    using LoopStack                          = SmallVector<Loop, kMaxEmbeddedLoops>;

    Builder* m_builder                       = nullptr;

    /// Current block
    SsaDef m_block;

    /// For branch instructions, this points to the containing block. For phi instructions, this
    /// points to the temporary variable.
    Container<SsaDef> m_metadata;

    /// Phis to add operands to, with the block they are in
    dakt::vector<dakt::pair<SsaDef, SsaDef>> m_phis;

    /// The last valid definition of each temporary variable for each block where it is used,
    /// including phis
    dakt::unordered_map<TempKey, SsaDef, TempKeyHash> m_global_defs;

    void                                              resolveTempLoadStore();
    void                                              removeTempDecls();

    auto handleLabel(Builder::Iterator op) -> Builder::Iterator;
    auto handleBlockTerminator(Builder::Iterator op) -> Builder::Iterator;
    auto handlePhi(Builder::Iterator op) -> Builder::Iterator;
    auto handleTmpLoad(Builder::Iterator op) -> Builder::Iterator;
    auto handleTmpStore(Builder::Iterator op) -> Builder::Iterator;

    auto lookupVariableInBlock(SsaDef block, SsaDef var) -> SsaDef;
    void insertDef(SsaDef block, SsaDef var, SsaDef def);

    /// @brief Adds a phi for a variable to a block. The operands follow in @ref evaluatePhi.
    auto insertPhi(SsaDef block, SsaDef var) -> SsaDef;
    void evaluatePhi(SsaDef block, SsaDef phi);

    /// @returns The predecessor of a block if there is exactly one, or a null definition
    auto findOnlyPredecessor(SsaDef block) -> SsaDef;

    /// @returns Block that contains a branch. Cached in the metadata.
    auto findBlockForTerminator(SsaDef def) -> SsaDef;

    /// @returns The value of a trivial phi, or a null definition if it is not trivial
    auto getOnlyUniquePhiOperand(SsaDef phi) -> SsaDef;

    /// @brief Replaces operands that were defined in a loop which @p op is not part of
    void rewriteExitPhiUses(const Op& op, const LoopStack& loops, Container<ExitPhiState>& states);

    /// @returns The exit phi that an instruction has to use for a definition, or a null definition
    auto getExitPhi(const Op& op, SsaDef arg, const LoopStack& loops, ExitPhiState& state)
      -> SsaDef;
    auto createExitPhi(SsaDef def, SsaDef block) -> SsaDef;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_SSA_HXX
