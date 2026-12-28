/// @file legalize_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that legalized shaders have the form that the SPIR-V back end takes
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <string_view>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/legalize.hxx>
#include <log/log.hxx>
#include <spirv/include.hxx>
#include <support/check.hxx>

#include "pass_test.hxx"
#include "spirv_module_test.hxx"

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;
using test::SpirvModule;

/// @returns Whether an instruction only exists before a shader is legalized
auto isHighLevel(OpCode opCode) -> bool {
  switch (opCode) {
    case OpCode::kScopedIf:
    case OpCode::kScopedElse:
    case OpCode::kScopedEndIf:
    case OpCode::kScopedLoop:
    case OpCode::kScopedLoopBreak:
    case OpCode::kScopedLoopContinue:
    case OpCode::kScopedEndLoop:
    case OpCode::kScopedSwitch:
    case OpCode::kScopedSwitchCase:
    case OpCode::kScopedSwitchDefault:
    case OpCode::kScopedSwitchBreak:
    case OpCode::kScopedEndSwitch:
    case OpCode::kDclTmp:
    case OpCode::kTmpLoad:
    case OpCode::kTmpStore:
    case OpCode::kConsumeAs:
    case OpCode::kFMulLegacy:
    case OpCode::kFMadLegacy:
    case OpCode::kFLog2Legacy:
    case OpCode::kFPowLegacy:
    case OpCode::kFDot:
    case OpCode::kFDotLegacy:
    case OpCode::kFDotAdd:
    case OpCode::kFDotAddLegacy:
    case OpCode::kUMSad:
    case OpCode::kEvalIsSame         : return true;
    default                          : return false;
  }
}

/// @returns Whether the type of an instruction has only scalars that exist in SPIR-V
auto hasLoweredType(const Type& type) -> bool {
  for (uint32t i = 0U; i < type.getStructMemberCount(); i++) {
    const BasicType Member = type.getBaseType(i);

    if (Member.isMinPrecisionType() || Member.isUnknownType()) {
      return false;
    }
  }

  return true;
}

/// @returns Whether the SPIR-V back end understands all instructions
auto isLowered(const Builder& builder) -> bool {
  return dakt::ranges::all_of(builder, [](const Op& op) -> bool {
    return !isHighLevel(op.getOpCode()) && hasLoweredType(op.getType());
  });
}

/// @brief Shader with an entry point and an open function, as the front ends emit it
struct HighLevelShader {
    Builder builder;
    SsaDef  function;
    SsaDef  entryPoint;

    explicit HighLevelShader(ShaderStage stage) {
      function   = builder.add(Op::makeFunction(Type()));
      entryPoint = builder.add(Op::makeEntryPoint(function, stage));
    }

    auto add(const Op& op) -> SsaDef { return builder.add(op); }

    /// @brief Runs instructions if a condition is true
    template <typename Body> void addIf(SsaDef condition, const Body& body) {
      const SsaDef Begin = add(Op::makeScopedIf(SsaDef(), condition));
      body();
      const SsaDef End = add(Op::makeScopedEndIf(Begin));
      builder.rewriteOp(Begin, Op::makeScopedIf(End, condition));
    }

    /// @brief Ends the function and legalizes the shader
    void finish(const CompileOptions& options = {}) {
      add(Op::makeReturn());
      add(Op::makeFunctionEnd());
      legalizeIr(builder, options);
    }
};

/// @brief A loop with a branch, whose results are in variables
void checkControlFlow(test::Checker& checker) {
  constexpr uint32t kIterations = 7U;

  const Type        Float(ScalarType::kF32);
  const Type        Uint(ScalarType::kU32);
  const Type        Bool(ScalarType::kBool);

  HighLevelShader   shader(ShaderStage::kPixel);
  Builder&          builder = shader.builder;
  const SsaDef      Input =
    shader.add(Op::makeDclInput(Float, shader.entryPoint, 0U, 0U, InterpolationModes()));
  const SsaDef Output = shader.add(Op::makeDclOutput(Float, shader.entryPoint, 0U, 0U));
  const SsaDef Sum    = shader.add(Op::makeDclTmp(Float, shader.entryPoint));
  const SsaDef Index  = shader.add(Op::makeDclTmp(Uint, shader.entryPoint));
  const SsaDef Value  = shader.add(Op::makeInputLoad(Float, Input, SsaDef()));

  shader.add(Op::makeTmpStore(Sum, builder.makeConstant(0.0F)));
  shader.add(Op::makeTmpStore(Index, builder.makeConstant(0U)));

  const SsaDef Loop    = shader.add(Op::makeScopedLoop(SsaDef()));
  const SsaDef Current = shader.add(Op::makeTmpLoad(Uint, Index));
  shader.addIf(shader.add(Op::makeUGe(Bool, Current, builder.makeConstant(kIterations))),
               [&]() -> void { shader.add(Op::makeScopedLoopBreak(Loop)); });
  shader.addIf(shader.add(Op::makeFGt(Bool, Value, builder.makeConstant(0.0F))), [&]() -> void {
    const SsaDef Old = shader.add(Op::makeTmpLoad(Float, Sum));
    shader.add(Op::makeTmpStore(Sum, shader.add(Op::makeFAdd(Float, Old, Value))));
  });
  shader.add(
    Op::makeTmpStore(Index, shader.add(Op::makeIAdd(Uint, Current, builder.makeConstant(1U)))));
  builder.rewriteOp(Loop, Op::makeScopedLoop(shader.add(Op::makeScopedEndLoop(Loop))));

  shader.add(Op::makeOutputStore(Output, SsaDef(), shader.add(Op::makeTmpLoad(Float, Sum))));
  checker.check(!isLowered(builder), "the front end's form is not lowered");
  shader.finish();

  checker.check(isLowered(builder), "loop is lowered");
  checker.check(!test::findAll(builder, OpCode::kPhi).empty(), "variables become phis");

  const SpirvModule Module(builder);
  checker.check(Module.isWellFormed(), "module with a loop");
  checker.check(Module.count(spv::OpLoopMerge) == 1U, "one loop");
  checker.check(Module.count(spv::OpPhi) >= 2U, "phis for the sum and the index");
}

/// @brief A switch, whose cases write one variable
void checkSwitch(test::Checker& checker) {
  constexpr uint32t kCases = 3U;

  const Type        Float(ScalarType::kF32);
  const Type        Uint(ScalarType::kU32);

  HighLevelShader   shader(ShaderStage::kPixel);
  Builder&          builder = shader.builder;
  const SsaDef      Input =
    shader.add(Op::makeDclInput(Uint, shader.entryPoint, 0U, 0U, InterpolationMode::kFlat));
  const SsaDef Output   = shader.add(Op::makeDclOutput(Float, shader.entryPoint, 0U, 0U));
  const SsaDef Result   = shader.add(Op::makeDclTmp(Float, shader.entryPoint));
  const SsaDef Selector = shader.add(Op::makeInputLoad(Uint, Input, SsaDef()));

  shader.add(Op::makeTmpStore(Result, builder.makeConstant(0.0F)));
  const SsaDef Switch = shader.add(Op::makeScopedSwitch(SsaDef(), Selector));

  for (uint32t i = 0U; i < kCases; i++) {
    shader.add(Op::makeScopedSwitchCase(Switch, i));
    const SsaDef Scaled = shader.add(Op::makeConvertItoF(
      Float, shader.add(Op::makeIMul(Uint, Selector, builder.makeConstant(i + 2U)))));
    shader.add(Op::makeTmpStore(Result, shader.add(Op::makeFSqrt(Float, Scaled))));
    shader.add(Op::makeScopedSwitchBreak(Switch));
  }

  builder.rewriteOp(Switch,
                    Op::makeScopedSwitch(shader.add(Op::makeScopedEndSwitch(Switch)), Selector));
  shader.add(Op::makeOutputStore(Output, SsaDef(), shader.add(Op::makeTmpLoad(Float, Result))));
  shader.finish();

  checker.check(isLowered(builder), "switch is lowered");

  const SpirvModule Module(builder);
  checker.check(Module.isWellFormed() && Module.count(spv::OpSwitch) == 1U, "module with a switch");
}

/// @brief Instructions of Direct3D 9, with vectors
void checkLegacyArithmetic(test::Checker& checker) {
  const Type      Float(ScalarType::kF32);
  const Type      Vec4(BasicType(ScalarType::kF32, 4U));

  HighLevelShader shader(ShaderStage::kPixel);
  Builder&        builder = shader.builder;
  const SsaDef    InputA =
    shader.add(Op::makeDclInput(Vec4, shader.entryPoint, 0U, 0U, InterpolationModes()));
  const SsaDef InputB =
    shader.add(Op::makeDclInput(Vec4, shader.entryPoint, 1U, 0U, InterpolationModes()));
  const SsaDef Output  = shader.add(Op::makeDclOutput(Vec4, shader.entryPoint, 0U, 0U));
  const SsaDef A       = shader.add(Op::makeInputLoad(Vec4, InputA, SsaDef()));
  const SsaDef B       = shader.add(Op::makeInputLoad(Vec4, InputB, SsaDef()));

  const SsaDef Dot     = shader.add(Op::makeFDotLegacy(Float, A, B));
  const SsaDef Power   = shader.add(Op::makeFPowLegacy(Float, Dot, Dot));
  const SsaDef Log     = shader.add(Op::makeFLog2Legacy(Float, Dot));
  const SsaDef Sum     = shader.add(Op::makeFDotAdd(Float, A, B, Log));
  const SsaDef Vector  = shader.add(Op::makeCompositeConstruct(Vec4, Power, Log, Sum, Dot));
  const SsaDef Product = shader.add(Op::makeFMadLegacy(Vec4, A, Vector, B));
  shader.add(
    Op::makeOutputStore(Output, SsaDef(), shader.add(Op::makeFMulLegacy(Vec4, Product, Vector))));
  shader.finish();

  checker.check(isLowered(builder), "legacy instructions are lowered");

  const SpirvModule Module(builder);
  checker.check(Module.isWellFormed(), "module with legacy instructions");
  checker.check(Module.count(spv::OpStore) == 1U, "the vector is stored at once");
}

/// @brief Minimum precision types, as native types and as 32-bit types
void checkMinPrecision(test::Checker& checker) {
  constexpr uint32t kHalfWidth = 16U;

  const Type        Float(ScalarType::kF32);
  const Type        Half(ScalarType::kMinF16);

  for (const bool bNative : {false, true}) {
    HighLevelShader shader(ShaderStage::kPixel);
    const SsaDef    Input =
      shader.add(Op::makeDclInput(Float, shader.entryPoint, 0U, 0U, InterpolationModes()));
    const SsaDef Output = shader.add(Op::makeDclOutput(Float, shader.entryPoint, 0U, 0U));
    const SsaDef Value  = shader.add(Op::makeInputLoad(Float, Input, SsaDef()));
    const SsaDef Narrow = shader.add(Op::makeConsumeAs(Half, Value));
    const SsaDef Square = shader.add(Op::makeFMul(Half, Narrow, Narrow));
    shader.add(Op::makeOutputStore(Output, SsaDef(), shader.add(Op::makeConsumeAs(Float, Square))));

    CompileOptions options;
    options.min16Options.enableFloat16 = bNative;
    shader.finish(options);

    checker.check(isLowered(shader.builder), "minimum precision is lowered");

    const SpirvModule Module(shader.builder);
    checker.check(
      Module.isWellFormed() && Module.has(spv::OpTypeFloat, 2U, {kHalfWidth}) == bNative,
      "the option decides about 16-bit floats");
  }
}

/// @brief Buffers and an array without types, in a function that takes a parameter
void checkResources(test::Checker& checker) {
  constexpr uint32t kGroupSize = 8U;
  constexpr uint32t kArraySize = 16U;

  const Type        Uint(ScalarType::kU32);
  const Type        Unknown(ScalarType::kUnknown);

  HighLevelShader   shader(ShaderStage::kCompute);
  Builder&          builder = shader.builder;
  shader.add(Op::makeSetCsWorkgroupSize(shader.entryPoint, kGroupSize, 1U, 1U));

  const SsaDef Id =
    shader.add(Op::makeDclInputBuiltIn(Uint, shader.entryPoint, BuiltIn::kLocalThreadIndex, {}));
  const SsaDef Source = shader.add(Op::makeDclSrv(Type(ScalarType::kUnknown).addArrayDimension(0U),
                                                  shader.entryPoint,
                                                  0U,
                                                  0U,
                                                  1U,
                                                  ResourceKind::kBufferRaw));
  const SsaDef Target = shader.add(Op::makeDclUav(Type(ScalarType::kUnknown).addArrayDimension(0U),
                                                  shader.entryPoint,
                                                  0U,
                                                  0U,
                                                  1U,
                                                  ResourceKind::kBufferRaw,
                                                  {}));
  const SsaDef Array  = shader.add(Op::makeDclScratch(
    Type(ScalarType::kUnknown).addArrayDimension(kArraySize), shader.entryPoint));

  const SsaDef Zero   = builder.makeConstant(0U);
  const SsaDef Index  = shader.add(Op::makeInputLoad(Uint, Id, SsaDef()));
  const SsaDef From   = shader.add(Op::makeDescriptorLoad(Type(ScalarType::kSrv), Source, Zero));
  const SsaDef To     = shader.add(Op::makeDescriptorLoad(Type(ScalarType::kUav), Target, Zero));

  const SsaDef Loaded =
    shader.add(Op::makeBufferLoad(Unknown, From, Index, static_cast<uint32t>(sizeof(uint32t))));
  shader.add(Op::makeScratchStore(Array, Index, Loaded));

  const SsaDef Other = shader.add(Op::makeIAdd(Uint, Index, builder.makeConstant(1U)));
  const SsaDef Read =
    shader.add(Op::makeConsumeAs(Uint, shader.add(Op::makeScratchLoad(Unknown, Array, Other))));
  const SsaDef Difference = shader.add(Op::makeUMSad(Uint, Read, Index, Other));
  shader.add(Op::makeBufferStore(To,
                                 Index,
                                 shader.add(Op::makeConsumeAs(Unknown, Difference)),
                                 static_cast<uint32t>(sizeof(uint32t))));
  shader.finish();

  checker.check(isLowered(builder), "resources have types");
  checker.check(builder.getOp(Array).getType()
                  == Type(ScalarType::kU32).addArrayDimension(kArraySize),
                "the array has the type that its elements are used as");

  const SpirvModule Module(builder);
  checker.check(Module.isWellFormed(), "module with buffers and an array");
  checker.check(Module.count(spv::OpFunctionCall) == 1U, "the sum of differences is a function");
}

/// @brief Transforms that only work if the passes run more than once
void checkFeedback(test::Checker& checker) {
  constexpr uint32t kExpected = 6U;

  const Type        Uint(ScalarType::kU32);
  const Type        Bool(ScalarType::kBool);

  HighLevelShader   shader(ShaderStage::kPixel);
  Builder&          builder = shader.builder;
  const SsaDef      Output  = shader.add(Op::makeDclOutput(Uint, shader.entryPoint, 0U, 0U));
  const SsaDef      Unused =
    shader.add(Op::makeDclInput(Uint, shader.entryPoint, 0U, 0U, InterpolationMode::kFlat));
  const SsaDef Result = shader.add(Op::makeDclTmp(Uint, shader.entryPoint));
  const SsaDef Two    = builder.makeConstant(2U);
  const SsaDef Four   = shader.add(Op::makeIMul(Uint, Two, Two));
  shader.add(Op::makeInputLoad(Uint, Unused, SsaDef()));

  // The branch is only known to be taken after its condition is folded, and the phi goes with it
  shader.add(Op::makeTmpStore(Result, builder.makeConstant(0U)));
  shader.addIf(shader.add(Op::makeUGt(Bool, Four, Two)), [&]() -> void {
    shader.add(Op::makeTmpStore(Result, shader.add(Op::makeIAdd(Uint, Four, Two))));
  });
  shader.add(Op::makeOutputStore(Output, SsaDef(), shader.add(Op::makeTmpLoad(Uint, Result))));
  shader.finish();

  const auto Code = test::codeOf(builder);
  checker.check(Code
                  == dakt::vector<OpCode>{OpCode::kFunction,
                                          OpCode::kLabel,
                                          OpCode::kOutputStore,
                                          OpCode::kReturn,
                                          OpCode::kFunctionEnd},
                "one block is left");
  checker.check(test::operandOf(test::findFirst(builder, OpCode::kOutputStore), 2U)
                  == builder.makeConstant(kExpected),
                "the result is a constant");
  checker.check(SpirvModule(builder).isWellFormed(), "module with a constant");
}

void run(test::Checker& checker) {
  checkControlFlow(checker);
  checkSwitch(checker);
  checkLegacyArithmetic(checker);
  checkMinPrecision(checker);
  checkResources(checker);
  checkFeedback(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runTest(dakt::swvk::dxbc_spv::run);
}
