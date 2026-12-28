/// @file propagate_types.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resolves the types of phis and selects from their operands
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_PROPAGATE_TYPES_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_PROPAGATE_TYPES_HXX

#include <core/config>

#include <utility>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to resolve ambiguous types (i.e. @c kUnknown)
///
/// An unknown type is treated as an arbitrary 32-bit type, and can generally only be encountered in
/// instructions that preserve bit patterns, such as loads, stores, phis and selects, as well as the
/// corresponding declarations. A vector of two unknown components may also represent a 64-bit type.
///
/// In some cases, e.g. when used as scratch or shared memory, an unknown type may also be resolved
/// to a lower precision type if the data is only used as such.
///
/// If an unknown type cannot be resolved at all, e.g. because the shader only uses it to move data
/// around in memory, it will be mapped to @c kU32.
class PropagateTypesPass {
  public:
    explicit PropagateTypesPass(Builder& builder DAKTLIB_LIFETIMEBOUND)
        : m_builder(&builder) {}

    ~PropagateTypesPass()                                            = default;

    PropagateTypesPass(const PropagateTypesPass&)                    = delete;
    PropagateTypesPass(PropagateTypesPass&&)                         = delete;
    auto operator=(const PropagateTypesPass&) -> PropagateTypesPass& = delete;
    auto operator=(PropagateTypesPass&&) -> PropagateTypesPass&      = delete;

    /// @brief Runs type propagation
    ///
    /// Assumes that consume chains have been eliminated already, i.e. there are no @c ConsumeAs
    /// instructions that have another @c ConsumeAs as an operand.
    void run();

    /// @brief Initializes and runs the pass
    static void runPass(Builder& builder);

    /// @brief Combines the type determined for an instruction so far with the one of an operand
    /// @param resolvedType Type determined so far. Void is the starting point.
    /// @param operandType Type of the operand
    /// @returns The type that fits both. It is unknown if there is none.
    [[nodiscard]] static auto resolveTypeForUnknownOp(BasicType resolvedType, BasicType operandType)
      -> BasicType;

  private:
    Builder*             m_builder = nullptr;

    dakt::vector<SsaDef> m_ops_to_resolve;

    /// @brief Rewrites an instruction if its type can be inferred
    /// @returns Whether it was rewritten
    auto resolveUnknownPhiSelect(const Op& op) -> bool;

    /// @returns Type that the operands of an instruction agree on
    [[nodiscard]] auto inferTypeFromOperands(const Op& op) const -> BasicType;

    /// @returns Type that the consumers of an instruction agree on
    [[nodiscard]] auto inferTypeFromUses(const Op& op) const -> BasicType;

    void               rewriteResolvedOp(const Op& op, BasicType type);

    auto               consumeAs(SsaDef def, BasicType type) -> SsaDef;

    [[nodiscard]] auto inferOpType(SsaDef def) const -> BasicType;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_PROPAGATE_TYPES_HXX
