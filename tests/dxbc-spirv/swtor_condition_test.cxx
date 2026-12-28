/// @file swtor_condition_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that the shaders of SWTOR with a negated condition keep the negation
/// @version 0.1
/// @date 2026-12-26
///
/// The shaders are game data and not part of the repository, see swtor_corpus_test.cxx, which also
/// explains where they are taken from. The test counts as skipped if they are not there.

#include <core/config>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <util/env.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv::sm3 {

namespace {

/// Exit code of a test that is skipped, see tests/dxbc-spirv/CMakeLists.txt
constexpr int kSkipCode = 77;

using Bytes             = dakt::vector<uint8t>;

/// @brief Numbers of conditions that are boolean registers
struct Conditions {
    usize              plain                                       = 0U;
    usize              negated                                     = 0U;

    [[nodiscard]] auto operator==(const Conditions&) const -> bool = default;
};

auto readFile(const dakt::filesystem::path& path) -> Bytes {
  dakt::ifstream file(path, dakt::ios::binary);
  return {dakt::istreambuf_iterator<char>(file), dakt::istreambuf_iterator<char>()};
}

/// @returns What the bytecode has
auto countInstructions(const Bytes& code) -> Conditions {
  Conditions result;

  for (Parser parser{util::ByteReader(code)}; parser;) {
    const Instruction Op = parser.parseInstruction();

    if (Op && Op.getOpCode() == OpCode::kIf) {
      const bool bNegated = Op.getSrc(0U).getModifier() == OperandModifier::kNot;
      (bNegated ? result.negated : result.plain)++;
    }
  }

  return result;
}

/// @returns Whether an instruction loads a boolean constant
auto isBooleanConstant(const ir::Builder& builder, const ir::Op& op) -> bool {
  return op.getOpCode()
         == ir::OpCode::kInputLoad
         && builder.getOpForOperand(op, 0U).getOpCode()
         == ir::OpCode::kDclInputBuiltIn
         && builder.getOpForOperand(op, 0U).getOperand(1U).as<ir::BuiltIn>()
         == ir::BuiltIn::kLegacyConstBool;
}

/// @returns What the converted shader has
auto countBranches(const ir::Builder& builder) -> Conditions {
  Conditions result;

  for (const ir::Op& op : builder.getCode()) {
    if (op.getOpCode() != ir::OpCode::kScopedIf) {
      continue;
    }

    const ir::Op& condition = builder.getOpForOperand(op, 1U);

    if (isBooleanConstant(builder, condition)) {
      result.plain++;
    } else if (condition.getOpCode()
               == ir::OpCode::kBNot
               && isBooleanConstant(builder, builder.getOpForOperand(condition, 0U))) {
      result.negated++;
    }
  }

  return result;
}

/// @brief Converts all shaders of a folder
/// @param shaderCount Number of shaders with a negated condition
/// @param conditionCount Number of negated conditions in all of them
void checkFolder(swvk::test::Checker&          checker,
                 const dakt::filesystem::path& folder,
                 usize                         shaderCount,
                 usize                         conditionCount) {
  usize shaders    = 0U;
  usize conditions = 0U;

  for (const auto& entry : dakt::filesystem::directory_iterator(folder)) {
    const auto Extension = entry.path().extension();

    if (Extension != ".vso" && Extension != ".pso") {
      continue;
    }

    const Bytes      Code     = readFile(entry.path());
    const Conditions Expected = countInstructions(Code);

    if (Expected == Conditions{}) {
      continue;
    }

    ir::Builder        builder;
    const dakt::string Name = entry.path().stem().string();
    checker.check(Converter(util::ByteReader(Code), {}).convertShader(builder),
                  "the shader can be converted: " + Name);
    checker.check(countBranches(builder) == Expected, "the conditions are the same: " + Name);

    shaders    += Expected.negated != 0U ? 1U : 0U;
    conditions += Expected.negated;
  }

  dakt::cout
    << folder.filename()
    << ": "
    << shaders
    << " shaders with "
    << conditions
    << " negated conditions\n";
  checker.check(shaders == shaderCount && conditions == conditionCount,
                "the known number of shaders has a negated condition");
}

auto run() -> int {
  constexpr usize        kShaders    = 16U;
  constexpr usize        kConditions = 32U;

  swvk::test::Checker    checker;
  dakt::filesystem::path root = env::getEnvVar("SWVK_SHADER_CORPUS");

  if (root.empty()) {
    root = SWVK_SHADER_CORPUS_DIR;
  }

  if (!dakt::filesystem::is_directory(root / "shaders")) {
    dakt::cout << "SKIPPED: there are no shaders in " << root << '\n';
    return kSkipCode;
  }

  checkFolder(checker, root / "shaders", kShaders, kConditions);

  // The shaders of the interface
  if (dakt::filesystem::is_directory(root / "shaders_trace")) {
    checkFolder(checker, root / "shaders_trace", 0U, 0U);
  }

  return checker.exitCode();
}

} // namespace

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::dxbc_spv::sm3::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
