/// @file arithmetic_lowering.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lowers arithmetic instructions that the target does not support as they are
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_ARITHMETIC_LOWERING_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_ARITHMETIC_LOWERING_HXX

#include <core/config>

#include <span>
#include <string_view>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/passes/arithmetic.hxx>
#include <dxbc-spirv/ir/passes/arithmetic_context.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Part of the arithmetic pass that lowers instructions
///
/// More complex sequences go to functions, which all instructions of the same kind then call.
class ArithmeticLowering {
  public:
    ArithmeticLowering(ArithmeticContext& context     DAKTLIB_LIFETIMEBOUND,
                       const ArithmeticPass::Options& options)
        : m_context(&context)
        , m_builder(&context.builder())
        , m_options(options) {}

    /// @brief Lowers instructions before all other transforms
    void runEarly();

    /// @brief Lowers instructions after all other transforms
    void runLate();

  private:
    /// @brief Kind of instructions that call the same function
    struct FunctionKey {
        /// Instruction that the function implements. Related instructions can share a function.
        OpCode opCode;
        /// Type of the first operand
        BasicType  argType;
        ScalarType resultType;

        explicit FunctionKey(OpCode     code,
                             BasicType  arg    = BasicType(),
                             ScalarType result = ScalarType::kVoid) noexcept
            : opCode(code)
            , argType(arg)
            , resultType(result) {}

        [[nodiscard]] auto operator==(const FunctionKey& other) const noexcept -> bool = default;
    };

    /// @brief Method that builds a function and returns its definition
    using BuildFunction = SsaDef (ArithmeticLowering::*)(const FunctionKey&);

    /// @brief Name and type of a function parameter
    struct Param {
        dakt::string_view name;
        BasicType         type;
    };

    /// @brief Operands of a multiplication
    struct Factors {
        SsaDef a;
        SsaDef b;
    };

    static constexpr usize kMaxParams            = 3U;
    static constexpr usize kMaxEmbeddedFunctions = 8U;

    using Defs                                   = SmallVector<SsaDef, kMaxParams>;

    ArithmeticContext*      m_context            = nullptr;
    Builder*                m_builder            = nullptr;
    ArithmeticPass::Options m_options;

    /// Functions that already exist
    SmallVector<dakt::pair<FunctionKey, SsaDef>, kMaxEmbeddedFunctions> m_functions;

    uint32t m_gs_input_vertex_count = 0U;

    // These return the instruction to continue with
    auto lowerEarly(const Op& op) -> SsaDef;
    auto lowerLate(const Op& op) -> SsaDef;

    auto lowerUDiv(const Op& op) -> SsaDef;
    auto lowerClamp(const Op& op) -> SsaDef;
    auto lowerSinCos(const Op& op) -> SsaDef;
    auto lowerInputBuiltIn(const Op& op) -> SsaDef;

    auto lowerDot(const Op& op) -> SsaDef;
    auto lowerLegacyOp(const Op& op) -> SsaDef;
    auto lowerConvert(const Op& op) -> SsaDef;
    auto lowerF32ToF16(const Op& op) -> SsaDef;
    auto lowerF16ToF32(const Op& op) -> SsaDef;
    auto lowerMsad(const Op& op) -> SsaDef;
    auto fuseClamp(const Op& op) -> SsaDef;

    /// @brief Rewrites an instruction
    /// @returns The next instruction
    auto rewrite(const Op& op, Op newOp) -> SsaDef;

    /// @brief Rewrites an instruction as a function call with the same operands
    /// @returns The next instruction
    auto rewriteAsCall(const Op& op, SsaDef function) -> SsaDef;

    /// @brief Looks up the function for a kind of instruction, or creates it
    auto getFunction(const FunctionKey& key, BuildFunction build) -> SsaDef;

    auto buildUDiv(const FunctionKey& key) -> SsaDef;
    auto buildSinCos(const FunctionKey& key) -> SsaDef;
    auto buildDot(const FunctionKey& key) -> SsaDef;
    auto buildMulLegacy(const FunctionKey& key) -> SsaDef;
    auto buildPowLegacy(const FunctionKey& key) -> SsaDef;
    auto buildLog2Legacy(const FunctionKey& key) -> SsaDef;
    auto buildConvertFtoI(const FunctionKey& key) -> SsaDef;
    auto buildConvertItoF(const FunctionKey& key) -> SsaDef;
    auto buildF32ToF16(const FunctionKey& key) -> SsaDef;
    auto buildMsad(const FunctionKey& key) -> SsaDef;

    /// @brief Declares parameters, and names those that have a name
    auto declareParams(dakt::span<const Param> params) -> Defs;

    /// @brief Starts a function at the start of the code. Instructions are then added to it.
    auto beginFunction(const Type& type, dakt::string_view name, dakt::span<const SsaDef> params)
      -> SsaDef;

    /// @brief Ends the function that was started last, and returns a value
    void endFunction(const Type& type, SsaDef value);

    /// @brief Adds loads for all parameters
    auto loadParams(SsaDef function, dakt::span<const SsaDef> params) -> Defs;

    /// @brief Adds an instruction to the current function
    template <typename... Args>
    auto emit(OpCode opCode, const Type& type, OpFlags flags, Args... args) -> SsaDef {
      return m_builder->add(makeOp(opCode, type, flags, args...));
    }

    /// @brief Adds instructions that handle zero for a legacy multiplication
    ///
    /// a * b -> (b == 0 ? 0 : a) * (a == 0 ? 0 : b)
    auto emitLegacyFactors(BasicType type, SsaDef a, SsaDef b) -> Factors;

    /// @brief Adds one component to a dot product
    /// @param sum The sum so far, or null for the first component
    auto emitDotComponent(const FunctionKey& key, Factors vectors, uint32t index, SsaDef sum)
      -> SsaDef;

    /// @brief Adds a constant from the bits of a scalar
    auto makeRawConstant(ScalarType type, uint64t bits) -> SsaDef;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_ARITHMETIC_LOWERING_HXX
