/// @file pass_test.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Helpers that the tests of the shader translator's passes share
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_DXBC_SPIRV_PASS_TEST_HXX
#define SWVK_TESTS_DXBC_SPIRV_PASS_TEST_HXX

#include <core/config>

#include <cstdlib>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test {

/// @returns Opcodes of all instructions that are not declarative, in order
inline auto codeOf(const dxbc_spv::ir::Builder& builder) -> dakt::vector<dxbc_spv::ir::OpCode> {
  dakt::vector<dxbc_spv::ir::OpCode> codes;

  for (const dxbc_spv::ir::Op& op : builder.getCode()) {
    codes.push_back(op.getOpCode());
  }

  return codes;
}

/// @returns Definitions of all instructions with an opcode, in order
inline auto findAll(const dxbc_spv::ir::Builder& builder, dxbc_spv::ir::OpCode opCode)
  -> dakt::vector<dxbc_spv::ir::SsaDef> {
  dakt::vector<dxbc_spv::ir::SsaDef> defs;

  for (const dxbc_spv::ir::Op& op : builder) {
    if (op.getOpCode() == opCode) {
      defs.push_back(op.getDef());
    }
  }

  return defs;
}

/// @returns The first instruction with an opcode, or an unknown instruction if there is none
inline auto findFirst(const dxbc_spv::ir::Builder& builder, dxbc_spv::ir::OpCode opCode)
  -> const dxbc_spv::ir::Op& {
  const auto Defs = findAll(builder, opCode);
  return builder.getOp(Defs.empty() ? dxbc_spv::ir::SsaDef() : Defs.front());
}

/// @returns Definition that an operand refers to
inline auto operandOf(const dxbc_spv::ir::Op& op, uint32t index) -> dxbc_spv::ir::SsaDef {
  return op.getOperand(index).as<dxbc_spv::ir::SsaDef>();
}

/// @brief Runs a test. A test program calls this from main.
/// @param run Function that does the checks
/// @returns Exit code of the program
template <typename Run> auto runTest(const Run& run) noexcept -> int {
  try {
    Checker checker;
    run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}

} // namespace test

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_DXBC_SPIRV_PASS_TEST_HXX
