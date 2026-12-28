/// @file sm3_converter_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the conversion of small Direct3D 9 shaders
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/context.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_convert.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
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

/// @returns Pixel shader 3.0 that copies r0 to the color output after some instructions
template <typename Proc> auto makePixelShader(const Proc& addInstructions) -> Bytecode {
  Bytecode code(ShaderType::kPixel, kVersionMajor3, 0U);
  addInstructions(code);
  code.add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), makeSrc(RegisterType::kTemp, 0U)})
    .end();
  return code;
}

constexpr uint32t kR0   = makeDst(RegisterType::kTemp, 0U);
constexpr uint32t kSrc0 = makeSrc(RegisterType::kTemp, 0U);
constexpr uint32t kC0   = makeSrc(RegisterType::kConst, 0U);

void              checkInvalid(swvk::test::Checker& checker) {
  ir::Builder builder;
  checker.check(!Converter(util::ByteReader(), {}).convertShader(builder), "no code");

  Bytecode truncated(ShaderType::kPixel, 1U, 1U);
  truncated.add(OpCode::kMov, {kR0});
  checker.check(!Converted(truncated), "missing operand");

  checker.check(
    !Converted(makePixelShader([](Bytecode& code) -> void { code.add(OpCode::kElse); })),
    "else without if");
  checker.check(
    !Converted(makePixelShader([](Bytecode& code) -> void { code.add(OpCode::kBreak); })),
    "break without a loop");
  checker.check(!Converted(makePixelShader([](Bytecode& code) -> void {
    code.add(OpCode::kMov, {kR0, makeSrc(RegisterType::kSampler, 0U)});
  })),
                "register that cannot be read");
}

void checkOptions(swvk::test::Checker& checker) {
  const Bytecode Code =
    makePixelShader([](Bytecode& code) -> void { code.add(OpCode::kMul, {kR0, kC0, kSrc0}); });

  const Converted Plain(Code);
  checker.check(Plain && !Plain.findNamed("test") && !Plain.findNamed("r0_x"), "no names");
  checker.check(static_cast<bool>(Plain.findNamed("main")), "the main function has a name");
  checker.check(Plain.count(ir::OpCode::kFMulLegacy) == 1U, "Direct3D 9 multiplication");

  const Converted Named(Code, kNamed);
  checker.check(Named.findNamed("test") && Named.findNamed("r0_x"), "names");

  const Converted Fast(Code, {.name = {}, .fastFloatEmulation = true});
  checker.check(Fast.count(ir::OpCode::kFMulLegacy) == 0U, "emulated multiplication");
}

void checkModifiers(swvk::test::Checker& checker) {
  constexpr float   kScale   = 0.25F;
  constexpr uint32t kQuarter = 0xEU; // -2 with four bits
  uint32t           dst      = token::kSaturate.set(kR0, 1U);
  dst                        = token::kResultShift.set(dst, kQuarter);

  const Converted Shader(makePixelShader([dst](Bytecode& code) -> void {
    code.add(OpCode::kMov,
             {
              dst,
              makeSrc(RegisterType::kConst, 0U, Swizzle::identity(), OperandModifier::kAbsNeg),
             });
  }));

  checker.check(Shader.count(ir::OpCode::kFAbs) == 1U && Shader.count(ir::OpCode::kFNeg) == 1U,
                "source modifier");
  checker.check(Shader.count(ir::OpCode::kFClamp) == 1U, "saturation");

  const ir::Builder& builder = Shader.builder();
  bool               scaled  = false;

  for (const ir::Op& op : builder.getCode()) {
    if (op.getOpCode() == ir::OpCode::kFMul && op.getType().isVectorType()) {
      scaled = builder.getOpForOperand(op, 1U).getOperand(0U).as<float>() == kScale;
    }
  }

  checker.check(scaled, "shift");
}

void checkPredicate(swvk::test::Checker& checker) {
  constexpr usize   kSelects    = 6U; // Two of them are in the function for the alpha test
  constexpr uint32t kLessThan   = 4U;
  constexpr uint32t kPredicated = token::kOpPredicated.set(makeOp(OpCode::kMov), 1U);

  const Converted   Shader(makePixelShader([](Bytecode& code) -> void {
    code.add(makeOp(OpCode::kSetP, kLessThan), {makeDst(RegisterType::kPredicate, 0U), kSrc0, kC0})
      .add(kPredicated,
           {
            kR0,
            makeSrc(RegisterType::kPredicate, 0U, Swizzle(Component::kY), OperandModifier::kNot),
            kC0,
           });
  }));

  checker.check(Shader.count(ir::OpCode::kSelect) == kSelects, "one select per component");
}

void checkControlFlow(swvk::test::Checker& checker) {
  constexpr uint32t kLoopConst = makeSrc(RegisterType::kConstInt, 0U);

  const Converted   Shader(makePixelShader([](Bytecode& code) -> void {
    code.add(OpCode::kRep, {kLoopConst})
      .add(OpCode::kLoop, {makeDst(RegisterType::kLoop, 0U), kLoopConst})
      .add(OpCode::kIf, {makeSrc(RegisterType::kConstBool, 0U)})
      .add(OpCode::kBreak)
      .add(OpCode::kElse)
      .add(OpCode::kRet)
      .add(OpCode::kEndIf)
      .add(OpCode::kEndLoop)
      .add(OpCode::kEndRep);
  }));

  checker.check(static_cast<bool>(Shader), "nested control flow");
  checker.check(
    Shader.count(ir::OpCode::kScopedLoop) == 2U && Shader.count(ir::OpCode::kScopedEndLoop) == 2U,
    "loops");
  checker.check(Shader.count(ir::OpCode::kScopedLoopBreak) == 3U, "exit conditions and a break");
  checker.check(static_cast<bool>(Shader.findNamed("main_wrapped")),
                "an early return needs a wrapper");
  checker.check(!Converted(makePixelShader([](Bytecode& code) -> void {
    code.add(OpCode::kRep, {kLoopConst}).add(OpCode::kEndLoop);
  })),
                "a repetition has no loop counter");
}

void checkSubroutine(swvk::test::Checker& checker) {
  Bytecode code(ShaderType::kPixel, 2U, 1U);
  code.add(OpCode::kCall, {makeSrc(RegisterType::kLabel, 2U)})
    .add(OpCode::kMov, {makeDst(RegisterType::kColorOut, 0U), kSrc0})
    .add(OpCode::kRet)
    .add(OpCode::kLabel, {makeDst(RegisterType::kLabel, 2U)})
    .add(OpCode::kMov, {kR0, kC0})
    .add(OpCode::kRet)
    .end();
  const Converted Shader(code);

  checker.check(Shader && Shader.findNamed("l2"), "function for a label");
  checker.check(Shader.builder().getUseCount(Shader.findNamed("l2")) == 2U, "call and name");
}

void checkComparison(swvk::test::Checker& checker) {
  const Converted Shader(
    makePixelShader([](Bytecode& code) -> void { code.add(OpCode::kSge, {kR0, kC0, kSrc0}); }));
  const ir::Builder& builder = Shader.builder();

  for (const ir::Op& op : builder.getCode()) {
    if (op.getOpCode() == ir::OpCode::kSelect && builder.getOpForOperand(op, 1U).isConstant()) {
      const ir::Op& one  = builder.getOpForOperand(op, 1U);
      const ir::Op& zero = builder.getOpForOperand(op, 2U);
      checker.check(
        one.getOperand(0U).as<float>() == 1.0F && zero.getOperand(0U).as<float>() == 0.0F,
        "comparison returns 1 or 0");
    }
  }
}

void checkOldPixelShader(swvk::test::Checker& checker) {
  Bytecode code(ShaderType::kPixel, 1U, 1U);
  code.add(OpCode::kTexLd, {makeDst(RegisterType::kTexture, 1U)})
    .add(OpCode::kMov, {kR0, makeSrc(RegisterType::kTexture, 1U)})
    .add(token::kOpCoissued.set(makeOp(OpCode::kMov), 1U),
         {makeDst(RegisterType::kTemp, 0U, ComponentBit::kW), kSrc0})
    .end();
  const Converted Shader(code, kNamed);

  checker.check(static_cast<bool>(Shader), "pixel shader 1.1");
  checker.check(static_cast<bool>(Shader.findNamed("sampleTexture_1")), "sampling function");
  checker.check(Shader.count(ir::OpCode::kDclSrv) == 3U, "one texture for each type");
  checker.check(Shader.findNamed("calculateFog") && Shader.findNamed("alphaTest"),
                "fixed-function steps");
}

void checkTexKill(swvk::test::Checker& checker) {
  // The write mask selects the components to test, which do not have to start with X
  constexpr uint32t  kZw = 0xCU;
  const Converted    Shader(makePixelShader(
    [](Bytecode& code) -> void { code.add(OpCode::kTexKill, {token::kWriteMask.set(kR0, kZw)}); }));

  const ir::Builder& builder = Shader.builder();
  bool               valid   = false;

  for (const ir::Op& op : builder) {
    if (op.getOpCode() == ir::OpCode::kFMin && op.getType() == ir::ScalarType::kF32) {
      valid = op.getOperand(0U).as<ir::SsaDef>() && op.getOperand(1U).as<ir::SsaDef>();
    }
  }

  checker.check(valid, "both components are tested");
}

auto run() -> int {
  swvk::test::Checker checker;

  checkInvalid(checker);
  checkOptions(checker);
  checkModifiers(checker);
  checkPredicate(checker);
  checkControlFlow(checker);
  checkSubroutine(checker);
  checkComparison(checker);
  checkOldPixelShader(checker);
  checkTexKill(checker);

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
