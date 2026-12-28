/// @file context.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the parts of the Direct3D 9 shader converter share
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SM3_CONTEXT_HXX
#define SWVK_DXBC_SPIRV_SM3_CONTEXT_HXX

#include <core/config>

#include <initializer_list>
#include <string>
#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/disasm.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/log.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

struct ConverterOptions {
    /// Name of the shader, which becomes the name of the entry point if it is not empty. Must
    /// outlive the converter.
    dakt::string_view name;
    /// Whether to name everything else, such as registers, resources and built-in inputs
    bool includeDebugNames       = false;
    /// Whether to use the limits of software vertex processing. Only for vertex shaders.
    bool isSwvp                  = false;
    /// Whether to emulate Direct3D 9 multiplication, where 0 times anything is 0, by clamping in
    /// the right spots. May be faster on some GPUs, but can get some NaN cases wrong.
    bool fastFloatEmulation      = false;
    /// Whether to sample according to the type of the bound texture and not the declared type, in
    /// shader model 2 and 3. Only for pixel shaders.
    bool forceDynamicTextureType = false;
};

/// @brief State of a conversion that all parts of the converter need
struct ShaderContext {
    explicit ShaderContext(const ConverterOptions& converterOptions) noexcept
        : options(converterOptions) {}

    ConverterOptions options;
    ShaderInfo       info;
    /// Names of the constant registers. Empty until the comment that has them is reached.
    ConstantTable constants;
    /// Entry point in the intermediate representation
    ir::SsaDef entryPoint;
    /// Number of instructions so far, for messages
    uint32t            instructionCount = 0U;

    [[nodiscard]] auto isPixelShader() const noexcept -> bool {
      return info.getType() == ShaderType::kPixel;
    }

    /// @returns Name of some components of a register
    [[nodiscard]] auto makeRegisterDebugName(RegisterType    type,
                                             uint32t         index,
                                             util::WriteMask mask) const -> dakt::string;

    /// @brief Names an instruction, if debug names are enabled
    void addDebugName(ir::Builder& builder, ir::SsaDef def, dakt::string_view name) const;

    /// @brief Names an instruction after some components of a register, if debug names are enabled
    void addRegisterDebugName(ir::Builder&    builder,
                              ir::SsaDef      def,
                              RegisterType    type,
                              uint32t         index,
                              util::WriteMask mask) const;

    /// @brief Names a built-in structure and its members, if debug names are enabled
    /// @param members Names of the members, in order
    void addStructDebugNames(ir::Builder&                              builder,
                             ir::SsaDef                                def,
                             dakt::string_view                         name,
                             dakt::initializer_list<dakt::string_view> members) const;

    /// @brief Logs an error along with the instruction that caused it
    template <typename... Args> void logOp(const Instruction& op, const Args&... args) const {
      util::logError("Line ", instructionCount, ": ", disassembleOp(op, info, constants));
      util::logError(args...);
    }

    /// @brief Logs an error along with the instruction that caused it
    /// @returns False, so that the caller can return it
    template <typename... Args>
    [[nodiscard]] auto logOpError(const Instruction& op, const Args&... args) const -> bool {
      logOp(op, args...);
      return false;
    }
};

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SM3_CONTEXT_HXX
