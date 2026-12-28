/// @file sm3_io_map_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the inputs and outputs of converted Direct3D 9 shaders
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string_view>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/context.hxx>
#include <dxbc-spirv/sm3/io_map.hxx>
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

constexpr uint32t          kReservedLocations = 12U;

static_assert(IoMap::getFixedFunctionLocationCount() == kReservedLocations);
static_assert(IoMap::findFixedFunctionLocation({.usage = SemanticUsage::kNormal, .index = 0U})
              == 0U);
static_assert(IoMap::findFixedFunctionLocation({.usage = SemanticUsage::kTexCoord, .index = 3U})
              == 4U);
static_assert(IoMap::findFixedFunctionLocation({.usage = SemanticUsage::kFog, .index = 0U})
              == kReservedLocations
              - 1U);
static_assert(!IoMap::findFixedFunctionLocation({.usage = SemanticUsage::kTangent, .index = 0U}));

constexpr uint32t kRelative = token::kRelativeAddressing.set(0U, 1U);

/// @returns Location of an input or output with a debug name
auto getLocation(const Converted& shader, dakt::string_view name) -> uint32t {
  constexpr uint32t kNotFound = ~0U;
  const ir::SsaDef  Def       = shader.findNamed(name);
  return Def ? shader.builder().getOp(Def).getOperand(1U).as<uint32t>() : kNotFound;
}

void checkImplicitVertexIo(swvk::test::Checker& checker) {
  Bytecode code(ShaderType::kVertex, 2U, 0U);
  code
    .add(OpCode::kDcl,
         {
          test::makeSemantic(SemanticUsage::kPosition, 0U),
          makeDst(RegisterType::kInput, 2U),
         })
    .add(OpCode::kMov,
         {makeDst(RegisterType::kRasterizerOut, 0U), makeSrc(RegisterType::kInput, 2U)})
    .end();
  const Converted Shader(code, kNamed);

  checker.check(static_cast<bool>(Shader), "vertex shader");
  checker.check(getLocation(Shader, "v2_position0") == 0U, "first input");
  checker.check(getLocation(Shader, "oT0_texcoord0") == 1U, "texture coordinate output");

  constexpr uint32t kColorLocation = 9U;
  checker.check(getLocation(Shader, "oD0_color") == kColorLocation, "color output");

  const ir::SsaDef Position = Shader.findBuiltIn(ir::OpCode::kDclOutputBuiltIn, BuiltIn::kPosition);
  checker.check(static_cast<bool>(Position)
                  && Shader.builder().getOp(Position).getFlags().test(ir::OpFlag::kInvariant),
                "invariant position");
  checker.check(
    static_cast<bool>(Shader.findBuiltIn(ir::OpCode::kDclOutputBuiltIn, BuiltIn::kPointSize)),
    "point size from the render state");
  checker.check(
    static_cast<bool>(Shader.findBuiltIn(ir::OpCode::kDclOutputBuiltIn, BuiltIn::kClipDistance)),
    "clip distances");
}

void checkMissingOutputs(swvk::test::Checker& checker) {
  Bytecode vertex(ShaderType::kVertex, 2U, 0U);
  vertex.end();
  checker.check(!Converted(vertex), "vertex shader without a position");

  Bytecode pixel(ShaderType::kPixel, 2U, 0U);
  pixel.end();
  checker.check(!Converted(pixel), "pixel shader without a color");
}

void checkGenericIo(swvk::test::Checker& checker) {
  constexpr uint32t kOutput    = 5U;
  constexpr uint32t kFirstFree = kReservedLocations;

  const uint32t     Relative   = makeSrc(RegisterType::kAddr, 0U);
  Bytecode          code(ShaderType::kVertex, kVersionMajor3, 0U);
  code
    .add(OpCode::kDcl,
         {test::makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kDcl,
         {test::makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kOutput, 0U)})
    .add(OpCode::kDcl,
         {
          test::makeSemantic(SemanticUsage::kTangent, 0U),
          makeDst(RegisterType::kOutput, kOutput),
         })
    .add(OpCode::kMov, {makeDst(RegisterType::kOutput, 0U), makeSrc(RegisterType::kInput, 0U)})
    .add(OpCode::kMov,
         {
          makeDst(RegisterType::kOutput, 0U) | kRelative,
          Relative,
          makeSrc(RegisterType::kInput, 0U) | kRelative,
          Relative,
         })
    .end();
  const Converted Shader(code, kNamed);

  checker.check(static_cast<bool>(Shader), "vertex shader 3.0");
  checker.check(getLocation(Shader, "o5_tangent") == kFirstFree, "location after reserved ones");
  checker.check(Shader.findNamed("loadInputDynamic")
                  && Shader.builder().getUseCount(Shader.findNamed("loadInputDynamic"))
                  > 1U,
                "relative input");
  // One input, and two outputs with four components each
  constexpr usize kCases = 9U;
  checker.check(Shader.count(ir::OpCode::kScopedSwitchCase) == kCases, "cases of both functions");
}

void checkPixelInputs(swvk::test::Checker& checker) {
  Bytecode code(ShaderType::kPixel, kVersionMajor3, 0U);
  code
    .add(OpCode::kDcl,
         {test::makeSemantic(SemanticUsage::kTexCoord, 2U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kDcl,
         {test::makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kMiscType, 0U)})
    .add(OpCode::kDcl,
         {test::makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kMiscType, 1U)})
    .add(OpCode::kMad,
         {
          makeDst(RegisterType::kColorOut, 0U),
          makeSrc(RegisterType::kInput, 0U),
          makeSrc(RegisterType::kMiscType, 0U, Swizzle(Component::kX)),
          makeSrc(RegisterType::kMiscType, 1U),
         })
    .end();
  const Converted Shader(code, kNamed);

  constexpr float kPixelCenter = 0.5F;
  checker.check(static_cast<bool>(Shader), "pixel shader 3.0");
  checker.check(getLocation(Shader, "v0_texcoord2") == 3U, "same location as the output");
  checker.check(Shader.usesConstant(kPixelCenter), "half-pixel offset");
  checker.check(
    static_cast<bool>(Shader.findBuiltIn(ir::OpCode::kDclInputBuiltIn, BuiltIn::kIsFrontFace)),
    "front face");
  checker.check(
    static_cast<bool>(Shader.findBuiltIn(ir::OpCode::kDclInputBuiltIn, BuiltIn::kPointCoord)),
    "point sprites");
}

auto run() -> int {
  swvk::test::Checker checker;

  checkImplicitVertexIo(checker);
  checkMissingOutputs(checker);
  checkGenericIo(checker);
  checkPixelInputs(checker);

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
