/// @file arithmetic.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Simplifies and lowers arithmetic instructions
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_ARITHMETIC_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_ARITHMETIC_HXX

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Simple arithmetic transforms
///
/// The transforms themselves are in other files, see @ref ArithmeticContext.
class ArithmeticPass {
  public:
    struct Options {
        /// Whether to lower dot products to a multiply-add chain
        bool lowerDot             = true;
        /// Whether to lower sin/cos using a custom approximation
        bool lowerSinCos          = false;
        /// Whether to lower msad to a custom function
        bool lowerMsad            = true;
        /// Whether to lower D3D9 legacy instructions to a sequence that drivers are known to
        /// optimize
        bool lowerMulLegacy       = true;
        /// Whether to lower udiv and umod with non-constant divisors to handle division by zero.
        /// Must be set, unless the target IR deals with this case explicitly, to avoid undefined
        /// behavior.
        bool lowerUdiv            = false;
        /// Whether to lower packed f32tof16 to a custom function in order to get more correct
        /// round-to-zero behavior
        bool lowerF32toF16        = true;
        /// Whether to lower float-to-int conversions to a custom function that clamps the
        /// representable range of the target integer type
        bool lowerConvertFtoI     = true;
        /// Whether to lower the geometry shader input vertex count to a constant based on the
        /// declared primitive type
        bool lowerGsVertexCountIn = false;
        /// Work around an Nvidia bug where unsigned int-to-float conversions are broken for very
        /// large numbers
        bool hasNvUnsignedItoFBug = false;
    };

    ArithmeticPass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options)
        : m_context(builder)
        , m_options(options) {}

    ~ArithmeticPass()                                        = default;

    ArithmeticPass(const ArithmeticPass&)                    = delete;
    ArithmeticPass(ArithmeticPass&&)                         = delete;
    auto operator=(const ArithmeticPass&) -> ArithmeticPass& = delete;
    auto operator=(ArithmeticPass&&) -> ArithmeticPass&      = delete;

    /// @brief Runs all transforms once over the code
    /// @returns Whether any progress was made
    auto run() -> bool;

    /// @brief Runs one-time transforms, and lowers instructions that others should be able to see
    void runEarlyLowering();

    /// @brief Lowers instructions once nothing is left to be optimized
    void runLateLowering();

    /// @brief Marks everything that contributes to an invariant output as invariant
    void propagateInvariance();

    /// @brief Creates and runs the pass. See @ref run.
    static auto runPass(Builder& builder, const Options& options) -> bool;

    /// @brief Creates and runs the pass. See @ref runEarlyLowering.
    static void runEarlyLoweringPasses(Builder& builder, const Options& options);

    /// @brief Creates and runs the pass. See @ref runLateLowering.
    static void runLateLoweringPasses(Builder& builder, const Options& options);

    /// @brief Creates and runs the pass. See @ref propagateInvariance.
    static void runPropagateInvariancePass(Builder& builder);

  private:
    ArithmeticContext m_context;
    Options           m_options;

    /// @brief Splits multiply-add instructions, and then fuses all that can be fused
    ///
    /// When computing invariant outputs, code has to be consistent between different shaders even
    /// if the incoming sequence of code might not be, which is a common issue.
    void normalizeMultiplyAdd();

    /// @brief Marks an instruction and everything it depends on as invariant
    void propagateInvariance(SsaDef base);
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_ARITHMETIC_HXX
