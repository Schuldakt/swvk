/// @file sm3_types_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the names of Direct3D 9 shader enumerators
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string>
#include <string_view>

#include <dxbc-spirv/sm3/types.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv::sm3 {

namespace {

static_assert(getMatrixSize(OpCode::kM3x2) == MatrixSize{.columns = 3U, .rows = 2U});
static_assert(getMatrixSize(OpCode::kM4x3) == MatrixSize{.columns = 4U, .rows = 3U});
static_assert(!getMatrixSize(OpCode::kDp4));
static_assert(Semantic{.usage = SemanticUsage::kColor, .index = 1U}
              != Semantic{.usage = SemanticUsage::kColor, .index = 0U});

auto getRegisterName(RegisterType type, ShaderType shader, uint32t major) -> dakt::string {
  return str::format(UnambiguousRegisterType{
   .registerType = type, .shaderType = shader, .shaderVersionMajor = major});
}

void checkNames(swvk::test::Checker& checker) {
  checker.check(str::format(OpCode::kMov) == "mov", "opcode");
  checker.check(str::format(OpCode::kEnd) == "end", "last opcode");
  checker.check(str::format(SemanticUsage::kBlendIndices) == "blend", "semantic");
  checker.check(str::format(TextureType::kTextureCube) == "cube", "texture type");
  checker.check(str::format(RasterizerOutIndex::kPointSize) == "PointSize", "rasterizer output");
  checker.check(str::format(MiscTypeIndex::kFace) == "Face", "front face");
  checker.check(str::format(ShaderType::kPixel) == "ps", "shader type");
}

void checkRegisterNames(swvk::test::Checker& checker) {
  constexpr uint32t kGenericOutputs = 3U;

  checker.check(getRegisterName(RegisterType::kAddr, ShaderType::kVertex, 2U) == "a",
                "address register");
  checker.check(getRegisterName(RegisterType::kTexture, ShaderType::kPixel, 1U) == "t",
                "texture register");
  checker.check(getRegisterName(RegisterType::kTexCoordOut, ShaderType::kVertex, 2U) == "oT",
                "texture coordinate output");
  checker.check(getRegisterName(RegisterType::kOutput, ShaderType::kVertex, kGenericOutputs) == "o",
                "generic output");
  checker.check(getRegisterName(RegisterType::kConst3, ShaderType::kVertex, 2U) == "c",
                "high constant");
}

auto run() -> int {
  swvk::test::Checker checker;

  checkNames(checker);
  checkRegisterNames(checker);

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
