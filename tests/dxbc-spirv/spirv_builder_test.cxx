/// @file spirv_builder_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the module header, entry points, modes and names of the SPIR-V back end
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <log/log.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <support/check.hxx>

#include "spirv_module_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;
using test::SpirvModule;
using test::SpirvShader;

/// @brief Colors a pixel with the sum of an input and itself
void buildColorShader(SpirvShader& shader) {
  const Type   Vec4(BasicType(ScalarType::kF32, 4U));

  const SsaDef Input =
    shader.add(Op::makeDclInput(Vec4, shader.entryPoint, 1U, 0U, InterpolationModes()));
  const SsaDef Output = shader.add(Op::makeDclOutput(Vec4, shader.entryPoint, 0U, 0U));
  const SsaDef Color  = shader.add(Op::makeInputLoad(Vec4, Input, SsaDef()));
  const SsaDef Sum    = shader.add(Op::makeFAdd(Vec4, Color, Color));

  shader.add(Op::makeOutputStore(Output, SsaDef(), Sum));
  shader.add(Op::makeSemantic(Input, 3U, "TEXCOORD"));
  shader.add(Op::makeSemantic(Output, 0U, "SV_TARGET"));
  shader.add(Op::makeDebugName(Sum, "sum"));
  shader.add(Op::makeDebugName(shader.function, "main_function"));
  shader.add(Op::makeDebugName(shader.entryPoint, "shader.hlsl"));
  shader.finish();
}

void checkPixelShader(test::Checker& checker) {
  SpirvShader shader(ShaderStage::kPixel);
  buildColorShader(shader);

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "pixel shader");
  checker.check(Module.hasCapability(spv::CapabilityShader), "shader capability");
  checker.check(Module.hasCapability(spv::CapabilityVulkanMemoryModel), "memory model capability");
  checker.check(Module.hasMode(spv::ExecutionModeOriginUpperLeft), "origin");

  const SpirvInstruction Entry = Module.find(spv::OpEntryPoint);
  checker.check(Entry.arg(1U)
                  == spv::ExecutionModelFragment
                  && Entry.arg(2U)
                  == Module.find(spv::OpFunction).arg(2U)
                  && Entry.chr(3U)
                  == dakt::string_view("main"),
                "entry point");

  // Opcode, model, function and two words for the name, then the interface
  constexpr uint32t kFirstVariable = 5U;
  const auto        Variables      = Module.findAll(spv::OpVariable);
  checker.check(Variables.size() == 2U && Entry.length() == kFirstVariable + 2U, "interface size");
  checker.check(Entry.arg(kFirstVariable)
                  == Variables[0U].arg(2U)
                  && Entry.arg(kFirstVariable + 1U)
                  == Variables[1U].arg(2U),
                "interface variables");
  checker.check(
    Module.has(spv::OpDecorate, 1U, {Variables[0U].arg(2U), uint32t{spv::DecorationLocation}, 1U}),
    "input location");

  const SpirvInstruction Sum = Module.find(spv::OpFAdd);
  checker.check(Sum.arg(3U) == Module.find(spv::OpLoad).arg(2U) && Sum.arg(3U) == Sum.arg(4U),
                "operands of the sum");
  checker.check(Module.has(spv::OpStore, 1U, {Variables[1U].arg(2U), Sum.arg(2U)}), "store");

  checker.check(Module.isNamed(Variables[0U].arg(2U), "TEXCOORD3"), "semantic with an index");
  checker.check(Module.isNamed(Variables[1U].arg(2U), "SV_TARGET"), "semantic without an index");
  checker.check(Module.isNamed(Sum.arg(2U), "sum"), "debug name");
  checker.check(Module.find(spv::OpString).chr(2U) == dakt::string_view("shader.hlsl"),
                "source name");

  SpirvModule::Options options;
  options.includeDebugNames = false;

  const SpirvModule Unnamed(shader.builder, options);
  checker.check(Unnamed.isWellFormed() && Unnamed.count(spv::OpName) == 0U, "without names");
}

void checkHullShader(test::Checker& checker) {
  constexpr uint32t kControlPoints = 3U;

  Builder           builder;
  const SsaDef      ControlPoint = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeLabel());
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
  const SsaDef PatchConstant = builder.add(Op::makeFunction(Type()));
  builder.add(Op::makeLabel());
  builder.add(Op::makeReturn());
  builder.add(Op::makeFunctionEnd());
  const SsaDef Entry =
    builder.add(Op::makeEntryPoint(ControlPoint, PatchConstant, ShaderStage::kHull));
  builder.add(Op::makeSetTessControlPoints(Entry, kControlPoints, kControlPoints));
  builder.add(Op::makeSetTessDomain(Entry, PrimitiveType::kTriangles));
  builder.add(Op::makeSetTessPrimitive(
    Entry, PrimitiveType::kTriangles, TessWindingOrder::kCw, TessPartitioning::kFractEven));

  const SpirvModule Module(builder);
  checker.check(Module.isWellFormed(), "hull shader");
  checker.check(Module.hasCapability(spv::CapabilityTessellation), "tessellation capability");
  checker.check(Module.hasMode(spv::ExecutionModeVertexOrderCw), "winding order");
  checker.check(Module.hasMode(spv::ExecutionModeSpacingFractionalEven), "partitioning");
  checker.check(Module.hasMode(spv::ExecutionModeTriangles), "domain");
  checker.check(Module.has(spv::OpExecutionMode,
                           2U,
                           {uint32t{spv::ExecutionModeOutputVertices}, kControlPoints}),
                "control points");

  // The entry point is a third function, which calls the other two
  const auto Functions = Module.findAll(spv::OpFunction);
  const auto Calls     = Module.findAll(spv::OpFunctionCall);
  checker.check(
    Functions.size() == 3U && Module.find(spv::OpEntryPoint).arg(2U) == Functions[2U].arg(2U),
    "entry point function");
  checker.check(Calls.size()
                  == 2U
                  && Calls[0U].arg(3U)
                  == Functions[0U].arg(2U)
                  && Calls[1U].arg(3U)
                  == Functions[1U].arg(2U),
                "calls");
  checker.check(Module.isDecorated(Module.find(spv::OpVariable).arg(2U), spv::DecorationBuiltIn),
                "invocation ID");
}

void checkGeometryShader(test::Checker& checker) {
  constexpr uint32t kStreams     = 0b11U;
  constexpr uint32t kMaxVertices = 12U;

  SpirvShader       shader(ShaderStage::kGeometry);
  shader.add(Op::makeSetGsInstances(shader.entryPoint, 2U));
  shader.add(Op::makeSetGsInputPrimitive(shader.entryPoint, PrimitiveType::kLinesAdj));
  shader.add(Op::makeSetGsOutputPrimitive(shader.entryPoint, PrimitiveType::kTriangles, kStreams));
  shader.add(Op::makeSetGsOutputVertices(shader.entryPoint, kMaxVertices));
  shader.add(Op::makeEmitVertex(1U));
  shader.add(Op::makeEmitPrimitive(1U));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "geometry shader");
  checker.check(Module.hasCapability(spv::CapabilityGeometryStreams), "streams");
  checker.check(Module.hasMode(spv::ExecutionModeInputLinesAdjacency), "input primitive");
  checker.check(Module.hasMode(spv::ExecutionModeOutputTriangleStrip), "output primitive");
  checker.check(Module.has(spv::OpEmitStreamVertex, 1U, {Module.constantId(1U)}), "vertex stream");
  checker.check(Module.count(spv::OpEndStreamPrimitive) == 1U, "end of a primitive");
}

void checkFloatModes(test::Checker& checker) {
  constexpr uint32t kBits = 32U;

  SpirvShader       shader(ShaderStage::kPixel);
  shader.add(Op::makeSetFpMode(shader.entryPoint,
                               ScalarType::kF32,
                               OpFlag::kPrecise,
                               RoundMode::kNearestEven,
                               DenormMode::kFlush));
  shader.add(Op::makeSetPsEarlyFragmentTest(shader.entryPoint));
  shader.finish();

  const SpirvModule Plain(shader.builder);
  checker.check(Plain.isWellFormed() && Plain.count(spv::OpExecutionMode) == 2U,
                "modes are left out if the device does not support them");

  SpirvModule::Options options;
  options.supportedRoundModesF32        = RoundMode::kNearestEven;
  options.supportedDenormModesF32       = DenormMode::kFlush;
  options.supportsZeroInfNanPreserveF32 = true;

  const SpirvModule Module(shader.builder, options);
  checker.check(Module.isWellFormed(), "float modes");

  for (const auto Mode : {spv::ExecutionModeRoundingModeRTE,
                          spv::ExecutionModeDenormFlushToZero,
                          spv::ExecutionModeSignedZeroInfNanPreserve}) {
    checker.check(Module.has(spv::OpExecutionMode, 2U, {static_cast<uint32t>(Mode), kBits}),
                  "float mode");
  }

  options.floatControls2 = true;

  const SpirvModule Controls(shader.builder, options);
  checker.check(
    Controls.isWellFormed()
      && Controls.hasExtension("SPV_KHR_float_controls2")
      && Controls.has(spv::OpExecutionModeId, 2U, {uint32t{spv::ExecutionModeFPFastMathDefault}}),
    "float controls 2");
}

void run(test::Checker& checker) {
  checkPixelShader(checker);
  checkHullShader(checker);
  checkGeometryShader(checker);
  checkFloatModes(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runSpirvTest(dakt::swvk::dxbc_spv::run);
}
