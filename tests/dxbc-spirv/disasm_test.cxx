/// @file disasm_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the text form of a shader
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string>
#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/disasm.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/test_shader.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

using namespace ir;

void checkInstructions(test::Checker& checker) {
  constexpr uint32t kLarge = 0x12345U;
  const Type        Float(ScalarType::kF32);
  Builder           builder;

  const SsaDef      One = builder.makeConstant(1.0F, -2.0F);
  const SsaDef      Wide =
    builder.add(Op::makeDclPushData(Float, SsaDef(), kLarge, ShaderStage::kPixel));
  builder.add(Op::makeDebugName(One, "one"));
  const SsaDef          Neg = builder.add(Op::makeFNeg(Float, One).setFlags(OpFlag::kPrecise));

  Disassembler::Options options;
  checker.check(Disassembler(builder, options).disassembleOp(builder.getOp(Neg))
                  == " [precise]             f32    %4 = FNeg %one\n",
                "debug names");
  checker.check(Disassembler(builder, options).disassembleOp(builder.getOp(Wide))
                  == "                       f32    %2 = DclPushData null 0x12345 Pixel\n",
                "enums");
  checker.check(Disassembler(builder, options).disassembleOp(builder.getOp(One))
                  == "                     f32x2  %one = Constant 1 -2\n",
                "constant");

  options.useDebugNames    = false;
  options.useEnumNames     = false;
  options.resolveConstants = true;
  options.showConstants    = false;
  const Disassembler Plain(builder, options);
  checker.check(Plain.disassembleOp(builder.getOp(Neg))
                  == " [precise]             f32    %4 = FNeg %[f32x2(1,-2)]\n",
                "inline constant");
  checker.check(Plain.disassembleOp(builder.getOp(Wide))
                  == "                       f32    %2 = DclPushData null 0x12345 1\n",
                "numbers");
  checker.check(Plain.disassembleOp(builder.getOp(One)).empty(), "hidden constant");
}

void checkShader(test::Checker& checker) {
  Builder      builder;
  const Shader Parts = makeShader(builder);
  builder.makeConstant(1U);

  Disassembler::Options options;
  options.showDivergence = true;
  options.showDebugNames = false;

  const Disassembler Disasm(builder, options);
  const dakt::string Text = Disasm.disassemble();

  checker.check(Text.contains("= EntryPoint %main Pixel\n"), "entry point");
  checker.check(!Text.contains("DebugName") && Text.contains("InputLoad %input null\n"),
                "names are resolved");
  checker.check(Disasm.disassembleOp(builder.getOp(Parts.load)).starts_with("            du "),
                "scope of a value and its block");

  options.sortDeclarative = false;
  dakt::string unsorted;
  for (const Op& op : builder) {
    unsorted += Disasm.disassembleOp(op);
  }
  checker.check(Disassembler(builder, options).disassemble() == unsorted && unsorted != Text,
                "declarations are sorted");
}

auto run() -> int {
  test::Checker checker;

  checkInstructions(checker);
  checkShader(checker);

  return checker.exitCode();
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::dxbc_spv::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
