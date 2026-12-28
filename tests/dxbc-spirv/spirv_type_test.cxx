/// @file spirv_type_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks types and constants of the SPIR-V back end
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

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

void checkConstants(test::Checker& checker) {
  constexpr uint64t kWide     = 0x0123'4567'89AB'CDEFULL;
  constexpr uint32t kWideLow  = 0x89AB'CDEFU;
  constexpr uint32t kWideHigh = 0x0123'4567U;

  SpirvShader       shader(ShaderStage::kCompute);
  shader.builder.makeConstant(1.0F, 1.0F, 1.0F);
  shader.builder.makeConstant(kWide);
  shader.builder.makeConstant(int16t{-1});
  shader.builder.makeConstant(true);
  shader.builder.makeUndef(Type(ScalarType::kF32));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "constants");

  const SpirvInstruction One = Module.find(spv::OpConstant);
  checker.check(Module.has(spv::OpConstantComposite, 3U, {One.arg(2U), One.arg(2U), One.arg(2U)}),
                "components are shared");
  checker.check(Module.has(spv::OpConstant, 3U, {kWideLow, kWideHigh}), "64-bit constant");
  checker.check(Module.has(spv::OpConstant, 3U, {~0U}), "small signed integers are extended");
  checker.check(Module.count(spv::OpConstantTrue) == 1U, "boolean");
  checker.check(Module.count(spv::OpConstantNull) == 1U && Module.count(spv::OpUndef) == 0U,
                "undefined values are zero");
}

void checkTypes(test::Checker& checker) {
  constexpr uint32t kSize        = 6U;
  constexpr uint32t kStructSize  = 20U;
  constexpr uint32t kThirdOffset = 16U;

  SpirvShader       shader(ShaderStage::kCompute);
  const Type        Struct = Type()
                               .addStructMember(ScalarType::kF32, 3U)
                               .addStructMember(ScalarType::kU32)
                               .addStructMember(ScalarType::kI32);
  const Type        Buffer = Type(Struct).addArrayDimension(kSize);
  const SsaDef      Srv    = shader.add(Op::makeDclCbv(Buffer, shader.entryPoint, 0U, 0U, 1U));
  shader.add(Op::makeDebugMemberName(Srv, 1U, "count"));
  shader.add(Op::makeDebugName(Srv, "items"));
  shader.add(Op::makeDclLds(Type(ScalarType::kU32).addArrayDimension(kSize), shader.entryPoint));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "types");

  const uint32t StructId = Module.find(spv::OpTypeStruct).arg(1U);
  checker.check(Module.has(spv::OpMemberDecorate,
                           1U,
                           {StructId, 2U, uint32t{spv::DecorationOffset}, kThirdOffset}),
                "member offset");
  checker.check(Module.has(spv::OpMemberName, 1U, {StructId, 1U}), "member name");

  // Only the array in the buffer has a layout
  const auto Arrays = Module.findAll(spv::OpTypeArray);
  checker.check(
    Arrays.size()
      == 2U
      && Arrays[0U].arg(2U)
      == StructId
      && Module.has(
        spv::OpDecorate, 1U, {Arrays[0U].arg(1U), uint32t{spv::DecorationArrayStride}, kStructSize})
      && !Module.isDecorated(Arrays[1U].arg(1U), spv::DecorationArrayStride),
    "array stride");
  checker.check(Module.has(spv::OpTypeInt, 3U, {0U}) && Module.has(spv::OpTypeInt, 3U, {1U}),
                "signed and unsigned integers");
}

void run(test::Checker& checker) {
  checkConstants(checker);
  checkTypes(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runSpirvTest(dakt::swvk::dxbc_spv::run);
}
