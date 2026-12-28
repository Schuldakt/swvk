/// @file io_map.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Inputs and outputs of a Direct3D 9 shader
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SM3_IO_MAP_HXX
#define SWVK_DXBC_SPIRV_SM3_IO_MAP_HXX

#include <core/config>

#include <array>
#include <optional>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/context.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/registers.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

/// @brief Declares and accesses the inputs and outputs of a shader
///
/// Inputs and outputs are linked by semantic, since the register of a semantic can differ between
/// two shaders. The semantics of the fixed-function pipeline have reserved locations, so that a
/// shader can be combined with it.
class IoMap {
  public:
    /// @param context State of the converter. Must outlive the object, like @p registers.
    explicit IoMap(const ShaderContext& context  DAKTLIB_LIFETIMEBOUND,
                   const RegisterFile& registers DAKTLIB_LIFETIMEBOUND) noexcept
        : m_context(&context)
        , m_registers(&registers) {}

    /// @brief Declares the inputs and outputs that are not declared by the shader
    void initialize(ir::Builder& builder);

    /// @brief Completes the functions for relative addressing and exports all outputs
    void finalize(ir::Builder& builder);

    /// @brief Handles the declaration of an input or output
    /// @returns Whether the register can be declared
    auto handleDclIoVar(ir::Builder& builder, const Instruction& op) -> bool;

    /// @brief Stores the default value of every output that is declared so far
    void emitIoVarDefaults(ir::Builder& builder) const;

    /// @brief Loads components of an input register. Modifiers are not applied.
    /// @param swizzle Swizzle to use in place of the one of the operand
    /// @param mask Components of the swizzle that the result has
    [[nodiscard]] auto emitLoad(ir::Builder&       builder,
                                const Instruction& op,
                                const Operand&     operand,
                                util::Swizzle      swizzle,
                                util::WriteMask    mask,
                                ir::ScalarType     type) -> ir::SsaDef;

    /// @brief Loads components of a texture coordinate of a pixel shader
    [[nodiscard]] auto
    emitTexCoordLoad(ir::Builder& builder, uint32t index, util::WriteMask mask, ir::ScalarType type)
      -> ir::SsaDef;

    /// @brief Stores a value to an output register
    /// @param predicate One bool per component, or null to write all of them
    /// @param value Has as many components as the write mask. They can have any type.
    /// @returns Whether the register is an output
    auto emitStore(ir::Builder&       builder,
                   const Instruction& op,
                   const Operand&     operand,
                   util::WriteMask    writeMask,
                   ir::SsaDef         predicate,
                   ir::SsaDef         value) -> bool;

    /// @brief Stores a scalar to the depth output of a pixel shader
    void emitDepthStore(ir::Builder& builder, ir::SsaDef value);

    /// @brief Stores a vector to the first color output of a pixel shader
    void emitColorStore(ir::Builder& builder, ir::SsaDef value);

    /// @returns Current value of the first color output of a pixel shader, or a null definition if
    ///          the shader has no such output
    [[nodiscard]] auto getColorValue(ir::Builder& builder) const -> ir::SsaDef;

    /// @returns Fog factor from the vertex shader
    [[nodiscard]] auto getFogValue(ir::Builder& builder) -> ir::SsaDef;

    /// @returns Position of the pixel, or current value of the position output of a vertex shader.
    ///          Null if a vertex shader does not have that output.
    [[nodiscard]] auto getPositionValue(ir::Builder& builder) -> ir::SsaDef;

    /// @brief Exports a clip distance from a vertex shader
    void emitClipPlaneStore(ir::Builder& builder, uint32t index, ir::SsaDef value) const;

    /// @returns Location that is reserved for a semantic of the fixed-function pipeline, or nothing
    ///          for other semantics
    [[nodiscard]] static constexpr auto findFixedFunctionLocation(const Semantic& semantic) noexcept
      -> dakt::optional<uint32t> {
      for (uint32t i = 0U; i < kFixedFunctionSemantics.size(); i++) {
        if (kFixedFunctionSemantics[i] == semantic) {
          return i;
        }
      }

      return dakt::nullopt;
    }

    /// @returns Number of locations that are reserved for the fixed-function pipeline
    [[nodiscard]] static constexpr auto getFixedFunctionLocationCount() noexcept -> uint32t {
      return static_cast<uint32t>(kFixedFunctionSemantics.size());
    }

  private:
    /// Semantics that the fixed-function pipeline exchanges between the stages, by location
    static constexpr auto  kFixedFunctionSemantics = dakt::to_array<Semantic>({
     {  .usage = SemanticUsage::kNormal, .index = 0U},
     {.usage = SemanticUsage::kTexCoord, .index = 0U},
     {.usage = SemanticUsage::kTexCoord, .index = 1U},
     {.usage = SemanticUsage::kTexCoord, .index = 2U},
     {.usage = SemanticUsage::kTexCoord, .index = 3U},
     {.usage = SemanticUsage::kTexCoord, .index = 4U},
     {.usage = SemanticUsage::kTexCoord, .index = 5U},
     {.usage = SemanticUsage::kTexCoord, .index = 6U},
     {.usage = SemanticUsage::kTexCoord, .index = 7U},
     {   .usage = SemanticUsage::kColor, .index = 0U},
     {   .usage = SemanticUsage::kColor, .index = 1U},
     {     .usage = SemanticUsage::kFog, .index = 0U},
    });

    static constexpr usize kEmbeddedVariables      = 16U;

    /// @brief Input or output variable
    struct IoVar {
        Semantic     semantic;
        RegisterType registerType  = RegisterType::kInput;
        uint32t      registerIndex = 0U;
        /// Type of the declaration
        ir::BasicType type;
        /// Declaration of the input or output
        ir::SsaDef def;
        /// Outputs only: variables that hold the components until the end of the shader
        dakt::array<ir::SsaDef, util::kMaxComponents> temps = {};
    };

    const ShaderContext*                   m_context;
    const RegisterFile*                    m_registers;

    SmallVector<IoVar, kEmbeddedVariables> m_variables;
    uint32t                                m_next_input_location  = 0U;
    uint32t                                m_next_output_location = 0U;

    /// Loads an input register by index. Placeholder until @ref finalize.
    ir::SsaDef m_load_function;
    /// Stores a component of an output register by index. Placeholder until @ref finalize.
    ir::SsaDef         m_store_function;

    ir::SsaDef         m_point_coord;
    ir::SsaDef         m_point_args;
    ir::SsaDef         m_clip_distances;

    [[nodiscard]] auto isInput(RegisterType type) const noexcept -> bool;

    /// @returns Built-in variable for a register, or nothing if it gets a location
    [[nodiscard]] auto
    determineBuiltIn(RegisterType type, uint32t index, const Semantic& semantic) const
      -> dakt::optional<ir::BuiltIn>;

    /// @returns Type of the declaration for a register
    [[nodiscard]] auto determineType(RegisterType                type,
                                     uint32t                     index,
                                     dakt::optional<ir::BuiltIn> builtIn) const -> ir::BasicType;

    [[nodiscard]] auto assignLocation(RegisterType type, uint32t index, const Semantic& semantic)
      -> uint32t;

    /// @returns Declaration of a variable with a location
    [[nodiscard]] auto makeDeclaration(RegisterType    type,
                                       uint32t         index,
                                       const Semantic& semantic,
                                       ir::BasicType   varType,
                                       bool            centroid) -> ir::Op;

    /// @returns Declaration of a built-in variable
    [[nodiscard]] auto makeBuiltInDeclaration(RegisterType    type,
                                              const Semantic& semantic,
                                              ir::BasicType   varType,
                                              ir::BuiltIn     builtIn) const -> ir::Op;

    /// @brief Declares a variable, which becomes the last one of the list
    auto dclIoVar(ir::Builder&    builder,
                  RegisterType    type,
                  uint32t         index,
                  const Semantic& semantic,
                  bool            centroid = false) -> const IoVar&;

    /// @brief Declares the registers that shader models without declarations have
    void dclImplicitIoVars(ir::Builder& builder);

    void dclPointCoord(ir::Builder& builder);
    void dclClipPlanes(ir::Builder& builder);

    /// @returns Whether another variable has the register or its semantic
    [[nodiscard]] auto isDeclared(RegisterType type, uint32t index, const Semantic& semantic) const
      -> bool;

    [[nodiscard]] auto findIoVar(RegisterType type, uint32t index) const -> const IoVar*;
    [[nodiscard]] auto findIoVar(const Semantic& semantic, bool input) const -> const IoVar*;

    /// @returns The variable of a register. If there is none, declares it and stores its default
    ///          value. Null if the register has no semantic.
    auto findOrDeclare(ir::Builder& builder, RegisterType type, uint32t index) -> const IoVar*;

    void emitIoVarDefault(ir::Builder& builder, const IoVar& ioVar) const;

    /// @returns Component of an input that is not converted yet
    [[nodiscard]] auto emitComponentLoad(ir::Builder& builder,
                                         const IoVar& ioVar,
                                         uint32t      component) const -> ir::SsaDef;

    void               emitStaticStore(ir::Builder&    builder,
                                       const IoVar&    ioVar,
                                       util::WriteMask writeMask,
                                       ir::SsaDef      predicate,
                                       ir::SsaDef      value) const;

    void               emitDynamicStore(ir::Builder&    builder,
                                        const Operand&  operand,
                                        util::WriteMask writeMask,
                                        ir::SsaDef      predicate,
                                        ir::SsaDef      value) const;

    /// @brief Clamps a component of an output that has a limited range
    [[nodiscard]] auto emitOutputClamp(ir::Builder& builder,
                                       const IoVar& ioVar,
                                       ir::SsaDef   scalar) const -> ir::SsaDef;

    /// @brief Replaces a component of a texture coordinate with the one of the point coordinate if
    ///        point sprites are enabled. Returns the component of other inputs as it is.
    [[nodiscard]] auto emitPointSprite(ir::Builder& builder,
                                       const IoVar& ioVar,
                                       ir::SsaDef   scalar,
                                       uint32t      component) const -> ir::SsaDef;

    [[nodiscard]] auto emitDynamicLoadFunction(ir::Builder& builder) const -> ir::SsaDef;
    [[nodiscard]] auto emitDynamicStoreFunction(ir::Builder& builder) const -> ir::SsaDef;

    /// @brief Exports the current value of all outputs
    void               flushOutputs(ir::Builder& builder) const;

    [[nodiscard]] auto emitPointArgs(ir::Builder& builder) const -> ir::SsaDef;
    [[nodiscard]] auto loadPointArg(ir::Builder& builder, ir::LegacyPointArgsLayout member) const
      -> ir::SsaDef;

    /// @brief Computes the point size from the render state
    [[nodiscard]] auto emitDefaultPointSize(ir::Builder& builder) const -> ir::SsaDef;

    /// @brief Names the declaration of a variable and the variables for its components
    void emitDebugNames(ir::Builder& builder, const IoVar& ioVar) const;
};

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SM3_IO_MAP_HXX
