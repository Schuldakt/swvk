/// @file scalarize.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Splits vector instructions into scalar ones
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_SCALARIZE_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_SCALARIZE_HXX

#include <core/config>

#include <span>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to scalarize arithmetic and conversion instructions
///
/// This ensures that arithmetic instructions all operate on either scalars, or dword-width vectors
/// if explicitly allowed. Additionally, this pass removes redundant composite construct and extract
/// instructions.
class ScalarizePass {
  public:
    struct Options {
        /// Whether to allow sub-dword arithmetic operations to remain vectorized to the extent that
        /// the vector size equals a dword
        bool subDwordVectors = true;
    };

    ScalarizePass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options)
        : m_builder(&builder)
        , m_options(options) {}

    ~ScalarizePass()                                       = default;

    ScalarizePass(const ScalarizePass&)                    = delete;
    ScalarizePass(ScalarizePass&&)                         = delete;
    auto operator=(const ScalarizePass&) -> ScalarizePass& = delete;
    auto operator=(ScalarizePass&&) -> ScalarizePass&      = delete;

    /// @brief Scalarizes instructions and eliminates redundant composites
    void run();

    /// @brief Resolves redundant composite construct and extract chains
    /// @returns Whether any progress was made
    auto resolveRedundantComposites() -> bool;

    /// @brief Initializes and runs the pass
    static void runPass(Builder& builder, const Options& options);

    /// @brief Initializes the pass and resolves redundant composites only
    /// @returns Whether any progress was made
    static auto runResolveRedundantCompositesPass(Builder& builder) -> bool;

  private:
    /// Whether any progress was made, and the instruction to continue with
    using Result       = dakt::pair<bool, Builder::Iterator>;

    Builder* m_builder = nullptr;
    Options  m_options;

    void     scalarizeVectorOps();

    /// @returns Number of components that an instruction may process at once
    [[nodiscard]] auto determineVectorSize(ScalarType type) const -> uint32t;

    /// @brief Reads consecutive components of a vector. New instructions go to the cursor.
    auto extractOperandComponents(SsaDef operand, uint32t first, uint32t count) -> SsaDef;

    /// @brief Creates one vector from scalars or smaller vectors at the cursor
    auto assembleResultVector(dakt::span<const SsaDef> parts) -> SsaDef;

    /// @brief Splits an instruction
    /// @param dstStep Number of components that each new instruction returns
    /// @param srcStep Number of components that each new instruction reads from its operands
    auto scalarizeOp(Builder::Iterator op, uint32t dstStep, uint32t srcStep) -> Builder::Iterator;

    /// @brief Creates a phi for some components of an existing one
    auto splitPhi(const Op& op, uint32t first, uint32t count) -> SsaDef;

    /// @brief Reads components of a phi operand right after the operand is defined
    auto extractPhiOperand(SsaDef value, uint32t first, uint32t count) -> SsaDef;

    auto handlePhi(Builder::Iterator op) -> Builder::Iterator;
    auto handleCastConsume(Builder::Iterator op) -> Builder::Iterator;
    auto handleGenericOp(Builder::Iterator op, bool vectorizeSubDword) -> Builder::Iterator;

    auto resolveCompositeConstruct(Builder::Iterator op) -> Result;
    auto resolveCompositeConstructFromExtract(Builder::Iterator op) -> Result;
    auto resolveCompositeConstructFromConstant(Builder::Iterator op) -> Result;
    auto resolveCompositeConstructFromUndef(Builder::Iterator op) -> Result;

    auto resolveCompositeExtract(Builder::Iterator op) -> Result;
    auto resolveCompositeExtractFromConstruct(Builder::Iterator op) -> Result;
    auto resolveCompositeExtractFromConstant(Builder::Iterator op) -> Result;
    auto resolveCompositeExtractFromUndef(Builder::Iterator op) -> Result;

    /// @returns The vector that a composite construct takes apart and puts together again
    ///          unchanged, or a null definition if it does anything else
    [[nodiscard]] auto findRebuiltComposite(const Op& op) const -> SsaDef;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_SCALARIZE_HXX
