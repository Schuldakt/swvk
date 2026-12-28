/// @file sm3_registers_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the registers of converted Direct3D 9 shaders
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

/// @returns Rounding mode of the instruction that writes the address register
auto getAddressRounding(uint32t major, OpCode opCode) -> ir::RoundMode {
  Bytecode code(ShaderType::kVertex, major, 1U);
  code
    .add(opCode,
         {
          makeDst(RegisterType::kAddr, 0U, ComponentBit::kX),
          makeSrc(RegisterType::kConst, 0U),
         })
    .add(OpCode::kMov,
         {makeDst(RegisterType::kRasterizerOut, 0U), makeSrc(RegisterType::kConst, 0U)})
    .end();
  const Converted Shader(code);

  for (const ir::Op& op : Shader.builder()) {
    if (op.getOpCode() == ir::OpCode::kFRound) {
      return op.getOperand(1U).as<ir::RoundMode>();
    }
  }

  return ir::RoundMode::kZero;
}

void checkAddress(swvk::test::Checker& checker) {
  checker.check(getAddressRounding(1U, OpCode::kMov) == ir::RoundMode::kNegativeInf,
                "vertex shader 1.1 rounds down");
  checker.check(getAddressRounding(2U, OpCode::kMova) == ir::RoundMode::kNearestEven,
                "mova rounds to nearest");
}

/// @returns Whether the second instruction reads r0 before the first one has written it
auto readsBeforeWrite(bool coissued) -> bool {
  const uint32t Source = makeSrc(RegisterType::kConst, 0U);
  Bytecode      code(ShaderType::kPixel, 1U, 1U);
  code.add(OpCode::kMov, {makeDst(RegisterType::kTemp, 0U, ComponentBit::kX), Source})
    .add(token::kOpCoissued.set(makeOp(OpCode::kMov), coissued ? 1U : 0U),
         {
          makeDst(RegisterType::kTemp, 1U, ComponentBit::kX),
          makeSrc(RegisterType::kTemp, 0U),
         })
    .end();
  const Converted  Shader(code, kNamed);
  const ir::SsaDef Register = Shader.findNamed("r0_x");

  for (const ir::Op& op : Shader.builder().getCode()) {
    const bool bLoad  = op.getOpCode() == ir::OpCode::kTmpLoad;
    const bool bStore = op.getOpCode() == ir::OpCode::kTmpStore;

    if ((bLoad || bStore) && op.getOperand(0U).as<ir::SsaDef>() == Register) {
      return bLoad;
    }
  }

  return false;
}

void checkCoissue(swvk::test::Checker& checker) {
  checker.check(!readsBeforeWrite(false), "instructions in order");
  checker.check(readsBeforeWrite(true), "coissued instructions");
}

auto run() -> int {
  swvk::test::Checker checker;

  checkAddress(checker);
  checkCoissue(checker);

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
