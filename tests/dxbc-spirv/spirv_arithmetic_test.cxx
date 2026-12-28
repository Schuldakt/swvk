/// @file spirv_arithmetic_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks arithmetic and conversions of the SPIR-V back end
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <string_view>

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

/// @returns Whether there is an extended instruction
auto hasGlsl(const SpirvModule& module, GLSLstd450 op) -> bool {
  return module.has(
    spv::OpExtInst, 3U, {module.find(spv::OpExtInstImport).arg(1U), static_cast<uint32t>(op)});
}

void checkFloat(test::Checker& checker) {
  constexpr float kValue = 2.5F;

  SpirvShader     shader(ShaderStage::kPixel);
  const Type      Float(ScalarType::kF32);
  const Type      Vec2(BasicType(ScalarType::kF32, 2U));
  const SsaDef    Input =
    shader.add(Op::makeDclInput(Vec2, shader.entryPoint, 0U, 0U, InterpolationModes()));
  const SsaDef Vector = shader.add(Op::makeInputLoad(Vec2, Input, SsaDef()));
  const SsaDef Y =
    shader.add(Op::makeCompositeExtract(Float, Vector, shader.builder.makeConstant(1U)));
  const SsaDef Value = shader.builder.makeConstant(kValue);

  shader.add(Op::makeFMul(Float, Y, Value).setFlags(OpFlag::kPrecise));
  shader.add(Op::makeFMad(Float, Y, Value, Value));
  shader.add(Op::makeFRcp(Float, Y));
  shader.add(Op::makeFSqrt(Float, Y));
  shader.add(Op::makeFRound(Float, Y, RoundMode::kNegativeInf));
  shader.add(Op::makeDerivX(Float, Y, DerivativeMode::kFine));
  shader.add(Op::makeInterpolateAtCentroid(Vec2, Input, SsaDef()));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "float shader");
  checker.check(Module.find(spv::OpCompositeExtract).arg(4U) == 1U, "extracted component");

  const uint32t ProductId   = Module.find(spv::OpFMul).arg(2U);
  const auto    Decorations = Module.findAll(spv::OpDecorate);
  checker.check(Module.isDecorated(ProductId, spv::DecorationNoContraction)
                  && dakt::ranges::count_if(Decorations,
                                            [](const SpirvInstruction& instruction) -> bool {
                                              return instruction.arg(2U)
                                                     == spv::DecorationNoContraction;
                                            })
                  == 1,
                "only the precise instruction is decorated");
  checker.check(hasGlsl(Module, GLSLstd450Fma), "multiply and add");
  checker.check(hasGlsl(Module, GLSLstd450Sqrt), "square root");
  checker.check(hasGlsl(Module, GLSLstd450Floor), "round down");
  checker.check(hasGlsl(Module, GLSLstd450InterpolateAtCentroid)
                  && Module.hasCapability(spv::CapabilityInterpolationFunction),
                "interpolation");
  checker.check(Module.count(spv::OpExtInstImport) == 1U, "the import is shared");
  checker.check(Module.count(spv::OpFDiv) == 1U, "reciprocal is a division");
  checker.check(
    Module.count(spv::OpDPdxFine) == 1U && Module.hasCapability(spv::CapabilityDerivativeControl),
    "derivative");
}

void checkConversions(test::Checker& checker) {
  constexpr uint32t kSmallBits = 16U;

  SpirvShader       shader(ShaderStage::kCompute);
  const Type        Int(ScalarType::kI32);
  const Type        Uint(ScalarType::kU32);
  const SsaDef      Small  = shader.builder.makeUndef(Type(ScalarType::kU16));
  const SsaDef      Signed = shader.builder.makeUndef(Int);

  shader.add(Op::makeConvertItoI(Uint, Signed));
  shader.add(Op::makeConvertItoI(Type(ScalarType::kI64), Signed));
  shader.add(Op::makeConvertItoI(Int, Small));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "conversions");
  checker.check(Module.hasCapability(spv::CapabilityInt16)
                  && Module.has(spv::OpTypeInt, 2U, {kSmallBits, 0U}),
                "16-bit type");
  checker.check(Module.count(spv::OpSConvert) == 1U, "sign extension");

  // SPIR-V only zero-extends to unsigned types, so this takes a cast on top
  const SpirvInstruction Extend = Module.find(spv::OpUConvert);
  checker.check(
    Module.count(spv::OpBitcast) == 2U && Module.has(spv::OpBitcast, 3U, {Extend.arg(2U)}),
    "zero extension to a signed type");
}

void run(test::Checker& checker) {
  checkFloat(checker);
  checkConversions(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runSpirvTest(dakt::swvk::dxbc_spv::run);
}
