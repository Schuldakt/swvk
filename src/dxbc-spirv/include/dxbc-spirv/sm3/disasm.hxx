/// @file disasm.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Text form of Direct3D 9 shader instructions
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SM3_DISASM_HXX
#define SWVK_DXBC_SPIRV_SM3_DISASM_HXX

#include <core/config>

#include <string>

#include <dxbc-spirv/sm3/parser.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

/// @returns Text form of a valid instruction, for error messages. Empty for a comment.
/// @param constants Names of the constant registers
[[nodiscard]] auto disassembleOp(const Instruction&   op,
                                 const ShaderInfo&    info,
                                 const ConstantTable& constants) -> dakt::string;

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SM3_DISASM_HXX
