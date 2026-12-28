/// @file converter.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Converts Direct3D 9 shader bytecode to the intermediate representation
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SM3_CONVERTER_HXX
#define SWVK_DXBC_SPIRV_SM3_CONVERTER_HXX

#include <core/config>

#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/context.hxx>
#include <dxbc-spirv/sm3/control_flow.hxx>
#include <dxbc-spirv/sm3/io_map.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/registers.hxx>
#include <dxbc-spirv/sm3/resources.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

/// @brief Converts a shader of shader model 1 to 3 to the intermediate representation
///
/// The result has temporary variables instead of SSA form, scoped instead of structured control
/// flow, types that are unknown or of minimum precision, and instructions that the back end cannot
/// translate. It has to go through the passes before it is of any use.
///
/// Nearly everything in Direct3D 9 is a float. Integers only exist in the constants that control
/// loops, in the address register, which the shader writes by rounding a float, and in the loop
/// counter. The last two are only used for relative addressing. Bools only exist in constants and
/// in the predicate register, and are only used for control flow and predication.
class Converter {
  public:
    using Options = ConverterOptions;

    /// @param code The bytecode, starting with the version token. The data must outlive the
    ///             converter, like the name in @p options.
    explicit Converter(util::ByteReader code, const Options& options);

    ~Converter()                                   = default;

    // The members refer to each other
    Converter(const Converter&)                    = delete;
    Converter(Converter&&)                         = delete;
    auto operator=(const Converter&) -> Converter& = delete;
    auto operator=(Converter&&) -> Converter&      = delete;

    /// @brief Converts the shader. Must only be called once.
    /// @param builder An empty builder
    /// @returns Whether there was no error. Errors are logged.
    [[nodiscard]] auto convertShader(ir::Builder& builder) -> bool;

  private:
    util::ByteReader m_code;
    Parser           m_parser;

    ShaderContext    m_context;
    ControlFlow      m_control_flow;
    RegisterFile     m_registers;
    ResourceMap      m_resources;
    IoMap            m_io_map;

    /// The function with the code of the shader, or the one that calls it
    ir::SsaDef m_main_function;
    /// Whether the shader can return early, so that the code that follows it needs a function
    bool       m_needs_wrapper = false;

    ir::SsaDef m_texture_stages;
    ir::SsaDef m_alpha_test_function;
    ir::SsaDef m_fog_input;
    ir::SsaDef m_fog_function;
    ir::SsaDef m_clipping_function;

    /// Whether a register could not be read. The conversion stops after the current instruction.
    bool               m_load_failed = false;

    void               initialize(ir::Builder& builder);
    [[nodiscard]] auto finalize(ir::Builder& builder) -> bool;
    auto               convertInstruction(ir::Builder& builder, const Instruction& op) -> bool;

    // What the fixed-function pipeline does after the shader. In converter_output.cxx.

    /// @brief Puts the function of the shader in another one, which gets the code after it
    void               wrapMainFunction(ir::Builder& builder);

    void               emitFloatModes(ir::Builder& builder) const;
    [[nodiscard]] auto emitTextureStages(ir::Builder& builder) const -> ir::SsaDef;
    [[nodiscard]] auto emitAlphaTestInput(ir::Builder& builder) const -> ir::SsaDef;
    void               emitAlphaTestFunction(ir::Builder& builder);
    [[nodiscard]] auto emitFogInput(ir::Builder& builder) const -> ir::SsaDef;
    void               emitFogFunction(ir::Builder& builder);
    /// @brief Computes the distance to all clip planes from the position
    void emitClippingFunction(ir::Builder& builder);

    /// @brief Discards the pixel if the alpha test fails
    void emitAlphaTest(ir::Builder& builder, ir::SsaDef alpha) const;
    /// @brief Blends the color with the fog color, if fog is enabled
    void emitFog(ir::Builder& builder, ir::SsaDef color, ir::SsaDef alpha);

    // Float instructions that treat zero times anything as zero, unless that is emulated

    [[nodiscard]] auto makeFMul(const ir::Type& type, ir::SsaDef a, ir::SsaDef b) const -> ir::Op;
    [[nodiscard]] auto
    makeFMad(const ir::Type& type, ir::SsaDef a, ir::SsaDef b, ir::SsaDef c) const -> ir::Op;
    /// @param type Type of the scalar result
    [[nodiscard]] auto makeFDot(const ir::Type& type, ir::SsaDef a, ir::SsaDef b) const -> ir::Op;

    /// @brief Limits a value to the largest float, if multiplication is emulated
    [[nodiscard]] auto
    emitUpperLimit(ir::Builder& builder, ir::BasicType type, ir::SsaDef value) const -> ir::SsaDef;

    /// @brief Divides a vector by its length
    [[nodiscard]] auto emitNormalize(ir::Builder& builder, ir::SsaDef vector) const -> ir::SsaDef;

    // Instructions. Each function returns whether there was no error.

    void               handleComment(ir::Builder& builder, const Instruction& op);
    void               handleDef(ir::Builder& builder, const Instruction& op);
    [[nodiscard]] auto handleDcl(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleMov(ir::Builder& builder, const Instruction& op) -> bool;

    // In converter_arithmetic.cxx

    [[nodiscard]] auto handleCompare(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleArithmetic(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleDot(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleLit(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleExpP(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleMatrix(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleLrp(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleSelect(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleNrm(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleSinCos(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handlePow(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleDst(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleDerivative(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleCrs(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleSetP(ir::Builder& builder, const Instruction& op) -> bool;

    /// @brief Computes the components of the ExpP instruction before shader model 2
    [[nodiscard]] auto
    emitOldExpP(ir::Builder& builder, util::WriteMask mask, ir::SsaDef value) const -> ir::SsaDef;

    // In converter_texture.cxx

    [[nodiscard]] auto handleBem(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleTexCoord(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleTexture(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleTexKill(ir::Builder& builder, const Instruction& op) -> bool;
    void               handleTexDepth(ir::Builder& builder, const Instruction& op);
    void               handleTexM3x2Depth(ir::Builder& builder, const Instruction& op);

    // Each function returns a vector with four components, without the write mask

    [[nodiscard]] auto emitTexLd(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;
    [[nodiscard]] auto emitOldTexLd(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;
    [[nodiscard]] auto emitTexLdl(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;
    [[nodiscard]] auto emitTexLdd(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;
    [[nodiscard]] auto emitTexReg2(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;
    [[nodiscard]] auto emitTexM3x3(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;
    [[nodiscard]] auto emitTexM3x3Spec(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;
    [[nodiscard]] auto emitTexDp3(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;
    [[nodiscard]] auto emitTexBem(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;

    /// @brief Multiplies the source operand with a matrix that is made of the texture coordinate
    ///        of the destination register and the ones before it
    [[nodiscard]] auto emitTexMatrix(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;

    /// @brief Adds an offset to a texture coordinate, after multiplying it with a matrix that is
    ///        part of the render state
    /// @param stage Texture stage that the matrix belongs to
    [[nodiscard]] auto
    emitBump(ir::Builder& builder, uint32t stage, ir::SsaDef coord, ir::SsaDef offset) const
      -> ir::SsaDef;

    /// @brief Loads two parameters of a texture stage and converts them to a type
    [[nodiscard]] auto loadTextureStage(ir::Builder&                 builder,
                                        uint32t                      stage,
                                        ir::LegacyTextureStageLayout first,
                                        ir::LegacyTextureStageLayout second,
                                        ir::ScalarType               scalarType) const
      -> dakt::pair<ir::SsaDef, ir::SsaDef>;

    // In converter_control_flow.cxx

    [[nodiscard]] auto handleIf(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleElse(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleEndIf(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleBreak(ir::Builder& builder, const Instruction& op) -> bool;
    void               handleLoop(ir::Builder& builder, const Instruction& op);
    [[nodiscard]] auto handleEndLoop(ir::Builder& builder, const Instruction& op) -> bool;
    void               handleRep(ir::Builder& builder, const Instruction& op);
    [[nodiscard]] auto handleEndRep(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleLabel(ir::Builder& builder, const Instruction& op) -> bool;
    [[nodiscard]] auto handleCall(ir::Builder& builder, const Instruction& op) -> bool;
    void               handleRet(ir::Builder& builder);

    /// @brief Begins a loop that runs @p count times
    /// @returns The @c ScopedLoop instruction
    [[nodiscard]] auto emitCountedLoop(ir::Builder& builder, ir::SsaDef count) const -> ir::SsaDef;

    /// @brief Compares two scalars
    [[nodiscard]] static auto
    emitComparison(ir::Builder& builder, ComparisonMode mode, ir::SsaDef a, ir::SsaDef b)
      -> ir::SsaDef;

    /// @brief Compares the first component of both source operands
    [[nodiscard]] auto emitSrcComparison(ir::Builder& builder, const Instruction& op) -> ir::SsaDef;

    // Operands

    /// @returns Type to compute the result of an instruction with
    [[nodiscard]] static auto getResultType(const Instruction& op) -> ir::ScalarType;

    /// @returns Write mask of the destination operand
    [[nodiscard]] auto getWriteMask(const Instruction& op) const -> util::WriteMask;

    /// @brief Loads components of a register
    ///
    /// The conversion fails if the register cannot be read. In that case, the result is undefined.
    [[nodiscard]] auto loadRegister(ir::Builder&       builder,
                                    const Instruction& op,
                                    const Operand&     operand,
                                    util::Swizzle      swizzle,
                                    util::WriteMask    mask,
                                    ir::ScalarType     type) -> ir::SsaDef;

    /// @brief Loads components of a source operand and applies its modifier
    /// @param mask Components of the swizzle that the result has
    [[nodiscard]] auto loadSrc(ir::Builder&       builder,
                               const Instruction& op,
                               const Operand&     operand,
                               util::WriteMask    mask,
                               ir::ScalarType     type) -> ir::SsaDef;

    /// @brief Loads the boolean operand of an instruction with a condition, which can be negated
    /// @returns The condition, or a null definition if the operand has another modifier
    [[nodiscard]] auto loadCondition(ir::Builder&       builder,
                                     const Instruction& op,
                                     const Operand&     operand) -> ir::SsaDef;

    /// @brief Loads the predicate of a destination operand, which can be negated
    /// @param mask Components of the operand that the instruction uses
    /// @returns A boolean for each component, or a null definition if there is no predicate
    [[nodiscard]] auto loadPredicate(ir::Builder&    builder,
                                     const Operand&  operand,
                                     util::WriteMask mask) const -> ir::SsaDef;

    /// @brief Applies a modifier to a value that is a float, or a bool for @c kNot
    [[nodiscard]] static auto emitSrcModifier(ir::Builder&    builder,
                                              OperandModifier modifier,
                                              ir::BasicType   type,
                                              ir::SsaDef      value) -> ir::SsaDef;

    /// @brief Applies the modifier of a source operand to a value of any type
    [[nodiscard]] static auto applySrcModifier(ir::Builder&       builder,
                                               const Instruction& op,
                                               OperandModifier    modifier,
                                               ir::SsaDef         value) -> ir::SsaDef;

    /// @brief Applies the modifiers of the destination operand
    [[nodiscard]] static auto
    applyDstModifiers(ir::Builder& builder, const Operand& operand, ir::SsaDef value) -> ir::SsaDef;

    /// @brief Stores a value to the destination operand, with its modifiers and predicate
    [[nodiscard]] auto storeDst(ir::Builder& builder, const Instruction& op, ir::SsaDef value)
      -> bool {
      return storeDst(builder, op, op.getDst(), value);
    }

    [[nodiscard]] auto
    storeDst(ir::Builder& builder, const Instruction& op, const Operand& operand, ir::SsaDef value)
      -> bool;
};

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SM3_CONVERTER_HXX
