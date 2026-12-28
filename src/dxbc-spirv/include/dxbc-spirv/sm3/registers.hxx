/// @file registers.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Registers that a Direct3D 9 shader can write to
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SM3_REGISTERS_HXX
#define SWVK_DXBC_SPIRV_SM3_REGISTERS_HXX

#include <core/config>

#include <array>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/context.hxx>
#include <dxbc-spirv/sm3/control_flow.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

/// @brief Temporary, address, predicate and texture registers, and the functions of a shader
///
/// All registers are temporary variables in the intermediate representation, one per component.
class RegisterFile {
  public:
    /// @param context State of the converter. Must outlive the object, like @p controlFlow.
    explicit RegisterFile(const ShaderContext& context   DAKTLIB_LIFETIMEBOUND,
                          const ControlFlow& controlFlow DAKTLIB_LIFETIMEBOUND) noexcept
        : m_context(&context)
        , m_control_flow(&controlFlow) {}

    /// @brief Declares the registers that every shader has
    void initialize(ir::Builder& builder);

    /// @brief Loads components of a temporary register, or of a texture register that can be
    ///        written to
    /// @param mask Components of the swizzle that the result has
    [[nodiscard]] auto emitLoad(ir::Builder&    builder,
                                RegisterType    registerType,
                                uint32t         index,
                                util::Swizzle   swizzle,
                                util::WriteMask mask,
                                ir::ScalarType  type) -> ir::SsaDef;

    /// @brief Loads components of the predicate register
    [[nodiscard]] auto emitPredicateLoad(ir::Builder&    builder,
                                         util::Swizzle   swizzle,
                                         util::WriteMask mask) const -> ir::SsaDef;

    /// @brief Computes the register index of an operand that uses relative addressing
    /// @returns The index as an unsigned integer
    [[nodiscard]] auto emitRelativeIndex(ir::Builder& builder, const Operand& operand) const
      -> ir::SsaDef;

    /// @brief Stores a value to a register once @ref emitBufferedStores is called
    /// @param predicate One bool per component, or null to write all of them
    /// @returns Whether the register can be written to
    auto emitStore(ir::Builder&    builder,
                   const Operand&  operand,
                   util::WriteMask writeMask,
                   ir::SsaDef      predicate,
                   ir::SsaDef      value) -> bool;

    /// @brief Writes all values of @ref emitStore to the registers
    ///
    /// The delay keeps coissued instructions from seeing the results of each other.
    void emitBufferedStores(ir::Builder& builder);

    /// @returns The function for a label, which is declared if necessary
    [[nodiscard]] auto getOrDeclareLabel(ir::Builder& builder, const Operand& operand)
      -> ir::SsaDef;

  private:
    struct Store {
        ir::SsaDef reg;
        ir::SsaDef value;
    };

    static constexpr usize kEmbeddedTemps    = 32U;
    static constexpr usize kEmbeddedTextures = 8U;
    static constexpr usize kEmbeddedLabels   = 8U;
    static constexpr usize kEmbeddedStores   = 8U;

    using Vector4                            = dakt::array<ir::SsaDef, util::kMaxComponents>;

    const ShaderContext*                 m_context;
    const ControlFlow*                   m_control_flow;

    SmallVector<Vector4, kEmbeddedTemps> m_temps;
    /// Shader model 1.1 to 1.3. Hold a texture coordinate or the result of a texture instruction.
    SmallVector<Vector4, kEmbeddedTextures>  m_textures;
    Vector4                                  m_address   = {};
    Vector4                                  m_predicate = {};

    SmallVector<Store, kEmbeddedStores>      m_stores;
    SmallVector<ir::SsaDef, kEmbeddedLabels> m_labels;

    /// @returns Variable for a component of a temporary or texture register, which is declared if
    ///          necessary
    auto               getOrDeclare(ir::Builder&       builder,
                                    RegisterType       type,
                                    uint32t            index,
                                    util::ComponentBit component) -> ir::SsaDef;

    [[nodiscard]] auto emitAddressLoad(ir::Builder& builder, const Operand& operand) const
      -> ir::SsaDef;

    /// @brief Converts a scalar to an integer for the address register, unless it is one
    static auto emitAddressRounding(ir::Builder& builder, ir::SsaDef scalar) -> ir::SsaDef;
};

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SM3_REGISTERS_HXX
