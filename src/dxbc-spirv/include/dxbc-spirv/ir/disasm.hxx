/// @file disasm.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Text form of a shader
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_DISASM_HXX
#define SWVK_DXBC_SPIRV_IR_DISASM_HXX

#include <core/config>

#include <optional>
#include <ostream>
#include <string>
#include <unordered_map>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/divergence.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Disassembler
///
/// Useful for debugging purposes. Assumes that the shader is valid.
class Disassembler {
  public:
    struct Options {
        /// Use debug names in references. Otherwise, only show SSA IDs.
        bool useDebugNames          = true;
        /// Use enum names where appropriate. Otherwise, show numbers.
        bool useEnumNames           = true;
        /// Show the value of constants in place of references to them
        bool resolveConstants       = false;
        /// Show the descriptor in place of references to descriptor loads
        bool resolveDescriptorLoads = false;
        /// Show constant instructions
        bool showConstants          = true;
        /// Show debug name instructions
        bool showDebugNames         = true;
        /// Sort declarative instructions by opcode
        bool sortDeclarative        = true;
        /// Include divergence information
        bool showDivergence         = false;
    };

    explicit Disassembler(const Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options);

    /// @brief Prints the whole shader
    void disassemble(dakt::ostream& stream) const;

    /// @brief Prints a single instruction and a line break, or nothing if the options hide it
    void disassembleOp(dakt::ostream& stream, const Op& op) const;

    /// @returns Text form of the whole shader
    [[nodiscard]] auto disassemble() const -> dakt::string;

    /// @returns Text form of a single instruction
    [[nodiscard]] auto disassembleOp(const Op& op) const -> dakt::string;

  private:
    const Builder* m_builder = nullptr;
    Options        m_options;

    // Only computed if divergence information is shown
    dakt::optional<DominanceGraph>            m_dominance;
    dakt::optional<DivergenceAnalysis>        m_divergence;

    dakt::unordered_map<SsaDef, dakt::string> m_debug_names;

    [[nodiscard]] auto                        isHidden(const Op& op) const -> bool;

    void disassembleDef(dakt::ostream& stream, SsaDef def) const;
    void disassembleOperandDef(dakt::ostream& stream, const Op& op, uint32t index) const;
    void disassembleOperandLiteral(dakt::ostream& stream, const Op& op, uint32t index) const;

    /// @brief Prints the value of a constant in place of a reference to it
    void disassembleConstant(dakt::ostream& stream, const Op& constant) const;
    /// @brief Prints a descriptor in place of a reference to a descriptor load
    void disassembleDescriptor(dakt::ostream& stream, const Op& load) const;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_DISASM_HXX
