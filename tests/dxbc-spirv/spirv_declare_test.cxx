/// @file spirv_declare_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks resource, input and output declarations of the SPIR-V back end
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <string_view>

#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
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

/// @brief Mapping that depends on all of its arguments
class TestMapping final : public spirv::ResourceMapping {
  public:
    static constexpr uint32t kSpaceStride    = 100U;
    static constexpr uint32t kPushDataOffset = 16U;

    [[nodiscard]] auto       mapDescriptor(ScalarType type, uint32t regSpace, uint32t regIndex)
      -> spirv::DescriptorBinding override {
      return {.set     = type == ScalarType::kSampler ? 0U : 1U,
              .binding = (regSpace * kSpaceStride) + regIndex};
    }

    [[nodiscard]] auto mapPushData(ShaderStageMask stages) -> uint32t override {
      return stages.test(ShaderStage::kPixel) ? kPushDataOffset : 0U;
    }
};

void checkDescriptors(test::Checker& checker) {
  constexpr uint32t kRegister = 7U;
  constexpr uint32t kCount    = 5U;

  SpirvShader       shader(ShaderStage::kPixel);
  const Type        Float(ScalarType::kF32);
  const SsaDef      Entry = shader.entryPoint;
  shader.add(Op::makeDclSampler(Entry, 0U, kRegister, 1U));
  shader.add(Op::makeDclSrv(Float, Entry, 2U, kRegister, kCount, ResourceKind::kImageCubeArray));
  shader.add(Op::makeDclSrv(Float, Entry, 3U, 0U, 0U, ResourceKind::kImage2DMS));
  shader.add(Op::makeDclUav(
    Type(ScalarType::kU32), Entry, 0U, 1U, 1U, ResourceKind::kImage2D, UavFlag::kFixedFormat));
  shader.finish();

  TestMapping       mapping;
  const SpirvModule Module(shader.builder, mapping);
  checker.check(Module.isWellFormed(), "descriptors");

  const auto Variables = Module.findAll(spv::OpVariable);
  checker.check(Variables.size() == 4U, "one variable for each");

  const auto CheckBinding =
    [&checker, &Module, &Variables](usize index, uint32t set, uint32t binding) -> void {
    const uint32t Id = Variables[index].arg(2U);
    checker.check(
      Module.has(spv::OpDecorate, 1U, {Id, uint32t{spv::DecorationDescriptorSet}, set})
        && Module.has(spv::OpDecorate, 1U, {Id, uint32t{spv::DecorationBinding}, binding}),
      "set and binding");
  };
  CheckBinding(0U, 0U, kRegister);
  CheckBinding(1U, 1U, (2U * TestMapping::kSpaceStride) + kRegister);
  CheckBinding(2U, 1U, 3U * TestMapping::kSpaceStride);
  CheckBinding(3U, 1U, 1U);

  checker.check(Module.has(spv::OpTypeArray, 3U, {Module.constantId(kCount)}), "descriptor array");
  checker.check(Module.count(spv::OpTypeRuntimeArray)
                  == 1U
                  && Module.hasCapability(spv::CapabilityRuntimeDescriptorArray),
                "unbounded descriptor array");

  // Dimension, depth, arrayed, multisampled, sampled and format
  checker.check(
    Module.has(spv::OpTypeImage,
               3U,
               {uint32t{spv::DimCube}, 0U, 1U, 0U, 1U, uint32t{spv::ImageFormatUnknown}}),
    "cube array");
  checker.check(Module.has(spv::OpTypeImage,
                           3U,
                           {uint32t{spv::Dim2D}, 0U, 0U, 1U, 1U, uint32t{spv::ImageFormatUnknown}}),
                "multisampled image");
  checker.check(Module.has(spv::OpTypeImage,
                           3U,
                           {uint32t{spv::Dim2D}, 0U, 0U, 0U, 2U, uint32t{spv::ImageFormatR32ui}}),
                "storage image");
}

void checkPushData(test::Checker& checker) {
  constexpr uint32t kLateOffset = 32U;

  SpirvShader       shader(ShaderStage::kPixel);
  const Type        Uint(ScalarType::kU32);
  const Type Pair = Type().addStructMember(ScalarType::kF32, 2U).addStructMember(ScalarType::kU32);
  const SsaDef Late =
    shader.add(Op::makeDclPushData(Pair, shader.entryPoint, kLateOffset, ShaderStage::kPixel));
  const SsaDef Early =
    shader.add(Op::makeDclPushData(Uint, shader.entryPoint, 4U, ShaderStage::kVertex));
  shader.add(Op::makePushDataLoad(Uint, Late, shader.builder.makeConstant(1U)));
  shader.add(Op::makePushDataLoad(Uint, Early, SsaDef()));
  shader.add(Op::makeDebugName(Early, "early"));
  shader.add(Op::makeDebugMemberName(Late, 1U, "late"));
  shader.finish();

  TestMapping       mapping;
  const SpirvModule Module(shader.builder, mapping);
  checker.check(Module.isWellFormed(), "push data");

  // Members are in the order of their offsets, no matter which variable they are from
  const auto        Members       = Module.findAll(spv::OpMemberDecorate);
  constexpr uint32t kPairOffset   = kLateOffset + TestMapping::kPushDataOffset;
  constexpr uint32t kSecondOffset = kPairOffset + 8U;
  checker.check(Members.size()
                  == 3U
                  && Members[0U].arg(4U)
                  == 4U
                  && Members[1U].arg(4U)
                  == kPairOffset
                  && Members[2U].arg(4U)
                  == kSecondOffset,
                "offsets");
  checker.check(Module.has(spv::OpInBoundsAccessChain, 4U, {Module.constantId(2U)})
                  && Module.has(spv::OpInBoundsAccessChain, 4U, {Module.constantId(0U)}),
                "members that are loaded");

  const auto Names = Module.findAll(spv::OpMemberName);
  checker.check(Names.size() == 2U && Names[0U].arg(2U) == 0U && Names[1U].arg(2U) == 2U,
                "names of the members");
}

void checkBuiltIns(test::Checker& checker) {
  SpirvShader  shader(ShaderStage::kVertex);
  const Type   Uint(ScalarType::kU32);
  const Type   Vec4(BasicType(ScalarType::kF32, 4U));
  const SsaDef VertexId =
    shader.add(Op::makeDclInputBuiltIn(Uint, shader.entryPoint, BuiltIn::kVertexId));
  shader.add(Op::makeInputLoad(Uint, VertexId, SsaDef()));
  shader.add(Op::makeDclOutputBuiltIn(Vec4, shader.entryPoint, BuiltIn::kPosition));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "built-ins");

  for (const auto Semantic :
       {spv::BuiltInVertexIndex, spv::BuiltInBaseVertex, spv::BuiltInPosition}) {
    checker.check(Module.has(spv::OpDecorate,
                             2U,
                             {uint32t{spv::DecorationBuiltIn}, static_cast<uint32t>(Semantic)}),
                  "built-in variable");
  }

  checker.check(Module.count(spv::OpISub) == 1U && Module.count(spv::OpLoad) == 2U,
                "vertex index is relative to the first vertex");
}

void checkSpecConstants(test::Checker& checker) {
  constexpr uint32t kId    = 11U;
  constexpr uint32t kValue = 77U;

  SpirvShader       shader(ShaderStage::kPixel);
  shader.add(Op::makeDclSpecConstant(Type(ScalarType::kU32), shader.entryPoint, kId, kValue));
  shader.add(Op::makeDclSpecConstant(Type(ScalarType::kBool), shader.entryPoint, 0U, true));
  shader.finish();

  const SpirvModule Module(shader.builder);
  const uint32t     Id = Module.find(spv::OpSpecConstant).arg(2U);
  checker.check(Module.isWellFormed(), "specialization constants");
  checker.check(Module.find(spv::OpSpecConstant).arg(3U)
                  == kValue
                  && Module.has(spv::OpDecorate, 1U, {Id, uint32t{spv::DecorationSpecId}, kId}),
                "value and ID");
  checker.check(Module.count(spv::OpSpecConstantTrue) == 1U, "boolean");
}

void run(test::Checker& checker) {
  checkDescriptors(checker);
  checkPushData(checker);
  checkBuiltIns(checker);
  checkSpecConstants(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runSpirvTest(dakt::swvk::dxbc_spv::run);
}
