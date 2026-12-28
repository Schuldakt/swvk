/// @file sm3_resources_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks constants and textures of converted Direct3D 9 shaders
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string_view>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/context.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_convert.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv::sm3 {

namespace {

using ir::BuiltIn;
using test::Bytecode;
using test::Converted;
using test::kVersionMajor3;
using test::makeDst;
using test::makeOp;
using test::makeSrc;
using util::Component;
using util::ComponentBit;
using util::Swizzle;

constexpr ConverterOptions kNamed{.name = "test", .includeDebugNames = true};

void                       checkConstants(swvk::test::Checker& checker) {
  constexpr float   kValue    = 3.25F;
  constexpr uint32t kRelative = token::kRelativeAddressing.set(0U, 1U);

  Bytecode          code(ShaderType::kVertex, 2U, 0U);
  code.addComment(test::makeConstantTable({
   {.name = "matrix", .registerSet = 2U, .index = 4U, .count = 4U}
  }));
  code
    .add(OpCode::kDef,
         {
          makeDst(RegisterType::kConst, 1U),
          test::bits(kValue),
          0U,
          0U,
          0U,
         })
    .add(OpCode::kMova, {makeDst(RegisterType::kAddr, 0U), makeSrc(RegisterType::kConst, 1U)})
    .add(OpCode::kMov,
         {
          makeDst(RegisterType::kRasterizerOut, 0U),
          makeSrc(RegisterType::kConst, 4U) | kRelative,
          makeSrc(RegisterType::kAddr, 0U),
         })
    .end();

  const auto GetConstantCount = [&code](bool swvp) -> uint32t {
    const Converted  Shader(code, {.name = {}, .includeDebugNames = true, .isSwvp = swvp});
    const ir::SsaDef Constants = Shader.findNamed("cF");
    return Constants ? Shader.builder().getOp(Constants).getType().getArraySize(0U) : 0U;
  };

  checker.check(GetConstantCount(false) == kMaxFloatConstantsVs, "hardware vertex processing");
  checker.check(GetConstantCount(true) == kMaxFloatConstantsSoftware, "software vertex processing");

  const Converted Shader(code, kNamed);
  checker.check(Shader.count(ir::OpCode::kIAdd) == 1U && Shader.count(ir::OpCode::kCast) == 1U,
                "relative address");

  usize names = 0U;

  for (const ir::Op& op : Shader.builder()) {
    if (op.getOpCode() == ir::OpCode::kDebugMemberName) {
      names += op.getLiteralString(2U).starts_with("matrix") ? 1U : 0U;
    }
  }

  checker.check(names == 4U, "every row of a matrix has a name");
}

void checkSampler(swvk::test::Checker& checker) {
  constexpr uint32t kSampler = 2U;

  Bytecode          code(ShaderType::kPixel, 2U, 0U);
  code
    .add(OpCode::kDcl,
         {
          test::makeTextureType(TextureType::kTextureCube),
          makeDst(RegisterType::kSampler, kSampler),
         })
    .add(OpCode::kTexLd,
         {
          makeDst(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kConst, 0U),
          makeSrc(RegisterType::kSampler, kSampler),
         })
    .add(makeOp(OpCode::kTexLd, 2U), // With a bias
         {
          makeDst(RegisterType::kTemp, 1U),
          makeSrc(RegisterType::kConst, 0U),
          makeSrc(RegisterType::kSampler, kSampler),
         })
    .add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), makeSrc(RegisterType::kTemp, 1U)})
    .end();

  const Converted Shader(code, kNamed);
  checker.check(static_cast<bool>(Shader.findNamed("s2_cube")), "texture");
  checker.check(Shader.findNamed("sampleTexture_2") && Shader.findNamed("sampleTexture_2_bias"),
                "one function for each set of arguments");
  checker.check(Shader.count(ir::OpCode::kDclSrv) == 1U, "declared type");

  const Converted Dynamic(code, {.name = {}, .forceDynamicTextureType = true});
  checker.check(Dynamic.count(ir::OpCode::kDclSrv) == 3U, "type of the bound texture");
}

auto run() -> int {
  swvk::test::Checker checker;

  checkConstants(checker);
  checkSampler(checker);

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
