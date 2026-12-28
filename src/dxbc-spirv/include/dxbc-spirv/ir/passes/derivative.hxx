/// @file derivative.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Moves derivatives out of non-uniform control flow
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_DERIVATIVE_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_DERIVATIVE_HXX

#include <core/config>

#include <map>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/divergence.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to fix up derivatives in non-uniform control flow
class DerivativePass {
  public:
    struct Options {
        /// Whether to hoist explicit derivative instructions with complex operands. If false, only
        /// derivatives of shader inputs are moved.
        bool hoistNontrivialDerivativeOps  = true;
        /// Whether to compute derivatives for image sample instructions, and to move instructions
        /// that compute the level of detail, if they have complex texture coordinates. If false,
        /// this is only done if the coordinate vector is a shader input.
        bool hoistNontrivialImplicitLodOps = false;
        /// Whether to move descriptor loads to an earlier block as well. This may be unsafe in a
        /// D3D12 environment even if the descriptor is uniform, but allows moving instructions that
        /// compute the level of detail, which cannot be emulated with explicit derivatives.
        bool hoistDescriptorLoads          = true;
    };

    /// @brief Analyzes a shader, which has to be a pixel shader
    explicit DerivativePass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options);
    ~DerivativePass()                                        = default;

    DerivativePass(const DerivativePass&)                    = delete;
    DerivativePass(DerivativePass&&)                         = delete;
    auto operator=(const DerivativePass&) -> DerivativePass& = delete;
    auto operator=(DerivativePass&&) -> DerivativePass&      = delete;

    /// @returns Whether the shader was changed
    auto run() -> bool;

    /// @brief Runs the pass on a pixel shader. Does nothing for other stages.
    static auto runPass(Builder& builder, const Options& options) -> bool;

  private:
    static constexpr usize kMaxEmbeddedDefs = 64U;

    using DefQueue                          = SmallVector<SsaDef, kMaxEmbeddedDefs>;

    /// @brief An instruction and the block that it is moved to
    struct Relocation {
        SsaDef             def;
        SsaDef             block;

        [[nodiscard]] auto operator==(const Relocation& other) const noexcept -> bool  = default;
        [[nodiscard]] auto operator<=>(const Relocation& other) const noexcept -> auto = default;
    };

    using RelocationQueue = SmallVector<Relocation, kMaxEmbeddedDefs>;

    /// @brief Derivatives of a texture coordinate
    struct Derivatives {
        SsaDef dx;
        SsaDef dy;
    };

    Builder*           m_builder;
    Options            m_options;

    DominanceGraph     m_dominance;
    DivergenceAnalysis m_divergence;

    /// Instructions to move, and their new blocks
    dakt::map<SsaDef, SsaDef> m_op_blocks;

    /// @returns Block of an instruction, which can also be a new one
    [[nodiscard]] auto getBlockForDef(SsaDef def) const -> SsaDef;
    /// @returns The closest dominator in quad-uniform control flow
    [[nodiscard]] auto findUniformDominator(SsaDef def) const -> SsaDef;

    void               hoistInstruction(const Op& op, SsaDef block);
    /// @brief Makes a sample instruction use explicit derivatives, which are computed in the block
    void hoistImplicitLod(const Op& op, SsaDef block);
    auto computeCoordDerivatives(const Op& sampleOp, const Op& coord, SsaDef block) -> Derivatives;

    void relocateInstructions();
    void queueOperands(RelocationQueue& queue) const;

    [[nodiscard]] auto canHoistDerivativeOp(const Op& derivOp, SsaDef dstBlock) const -> bool;
    /// @brief Adds the operands that have to be moved along with an instruction
    /// @returns False if the instruction itself cannot be moved
    [[nodiscard]] auto
    queueMovableOperands(const Op& op, bool allowComplexInput, DefQueue& queue) const -> bool;

    [[nodiscard]] auto isReadOnlyResource(const Op& descriptor) const -> bool;
    [[nodiscard]] auto derivativeIsZeroForArg(const Op& op) const -> bool;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_DERIVATIVE_HXX
