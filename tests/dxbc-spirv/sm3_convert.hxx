/// @file sm3_convert.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Converts Direct3D 9 shaders for tests
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_DXBC_SPIRV_SM3_CONVERT_HXX
#define SWVK_TESTS_DXBC_SPIRV_SM3_CONVERT_HXX

#include <core/config>

#include <algorithm>
#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3::test {

/// @brief Result of a conversion
class Converted {
  public:
    explicit Converted(const Bytecode& code, const ConverterOptions& options = {})
        : m_valid(Converter(code.reader(), options).convertShader(m_builder)) {}

    [[nodiscard]] explicit operator bool() const noexcept { return m_valid; }

    [[nodiscard]] auto     builder() const noexcept -> const ir::Builder& { return m_builder; }

    /// @returns Number of instructions with an opcode
    [[nodiscard]] auto count(ir::OpCode opCode) const -> usize {
      usize result = 0U;

      for (const ir::Op& op : m_builder) {
        result += op.getOpCode() == opCode ? 1U : 0U;
      }

      return result;
    }

    /// @returns The instruction with a debug name, or a null definition
    [[nodiscard]] auto findNamed(dakt::string_view name) const -> ir::SsaDef {
      for (const ir::Op& op : m_builder) {
        if (op.getOpCode() == ir::OpCode::kDebugName && op.getLiteralString(1U) == name) {
          return op.getOperand(0U).as<ir::SsaDef>();
        }
      }

      return {};
    }

    /// @returns Declaration of a built-in variable, or a null definition
    [[nodiscard]] auto findBuiltIn(ir::OpCode opCode, ir::BuiltIn builtIn) const -> ir::SsaDef {
      for (const ir::Op& op : m_builder) {
        if (op.getOpCode() == opCode && op.getOperand(1U).as<ir::BuiltIn>() == builtIn) {
          return op.getDef();
        }
      }

      return {};
    }

    /// @returns Whether any instruction has a floating-point constant as its operand
    [[nodiscard]] auto usesConstant(float value) const -> bool {
      return dakt::ranges::any_of(m_builder, [this, value](const ir::Op& op) -> bool {
        return op.isConstant()
               && op.getType()
               == ir::ScalarType::kF32
               && op.getOperand(0U).as<float>()
               == value
               && m_builder.getUseCount(op.getDef())
               != 0U;
      });
    }

  private:
    // Written by the initializer of the member after it
    ir::Builder m_builder;
    bool        m_valid = false;
};

} // namespace dxbc_spv::sm3::test

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_DXBC_SPIRV_SM3_CONVERT_HXX
