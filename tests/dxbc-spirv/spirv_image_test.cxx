/// @file spirv_image_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks sampling, loads, stores and queries of images in the SPIR-V back end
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

void checkSample(test::Checker& checker) {
  SpirvShader  shader(ShaderStage::kPixel);
  const Type   Float(ScalarType::kF32);
  const Type   Vec2(BasicType(ScalarType::kF32, 2U));
  const Type   Vec4(BasicType(ScalarType::kF32, 4U));
  const SsaDef Zero  = shader.builder.makeConstant(0U);
  const SsaDef One   = shader.builder.makeConstant(1.0F);
  const SsaDef Coord = shader.builder.makeConstant(0.0F, 1.0F);
  const SsaDef Srv =
    shader.add(Op::makeDclSrv(Float, shader.entryPoint, 0U, 0U, 1U, ResourceKind::kImage2DArray));
  const SsaDef SamplerDcl = shader.add(Op::makeDclSampler(shader.entryPoint, 0U, 0U, 1U));
  const SsaDef Image      = shader.add(Op::makeDescriptorLoad(Type(ScalarType::kSrv), Srv, Zero));
  const SsaDef Sampler =
    shader.add(Op::makeDescriptorLoad(Type(ScalarType::kSampler), SamplerDcl, Zero));
  const SsaDef None;

  shader.add(Op::makeImageSample(
    Vec4, Image, Sampler, One, Coord, None, None, None, None, None, None, None));
  shader.add(
    Op::makeImageSample(Vec4, Image, Sampler, One, Coord, None, One, None, None, None, None, None));
  shader.add(
    Op::makeImageSample(Float, Image, Sampler, One, Coord, None, None, One, None, None, None, One));
  shader.add(Op::makeImageSample(
    Vec4, Image, Sampler, One, Coord, None, None, None, None, Coord, Coord, None));
  shader.add(Op::makeImageGather(Vec4, Image, Sampler, One, Coord, None, None, 2U));
  shader.add(Op::makeImageComputeLod(Vec2, Image, Sampler, Coord));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "samples");
  checker.check(Module.count(spv::OpTypeSampledImage) == 1U, "type of the sampled image");

  // Opcode, result type, result, sampled image and coordinate
  constexpr uint32t kPlainLength = 5U;
  checker.check(Module.find(spv::OpImageSampleImplicitLod).length() == kPlainLength,
                "plain sample");

  const auto Explicit = Module.findAll(spv::OpImageSampleExplicitLod);
  checker.check(Explicit.size()
                  == 2U
                  && Explicit[0U].arg(kPlainLength)
                  == spv::ImageOperandsLodMask
                  && Explicit[0U].length()
                  == kPlainLength
                  + 2U
                  && Explicit[1U].arg(kPlainLength)
                  == spv::ImageOperandsGradMask
                  && Explicit[1U].length()
                  == kPlainLength
                  + 3U,
                "explicit level of detail");
  checker.check(Module.find(spv::OpImageSampleDrefImplicitLod).arg(kPlainLength + 1U)
                  == spv::ImageOperandsBiasMask,
                "depth comparison with a bias");
  checker.check(Module.find(spv::OpImageGather).arg(kPlainLength) == Module.constantId(2U),
                "gathered component");
  checker.check(Module.count(spv::OpImageQueryLod) == 1U, "level of detail query");
}

void checkStorage(test::Checker& checker) {
  SpirvShader  shader(ShaderStage::kCompute);
  const Type   Uint(ScalarType::kU32);
  const Type   Vec4(BasicType(ScalarType::kU32, 4U));
  const SsaDef Zero  = shader.builder.makeConstant(0U);
  const SsaDef Coord = shader.builder.makeConstant(1U, 2U);
  const SsaDef None;
  const SsaDef Uav =
    shader.add(Op::makeDclUav(Uint,
                              shader.entryPoint,
                              0U,
                              0U,
                              1U,
                              ResourceKind::kImage2D,
                              UavFlags(UavFlag::kFixedFormat, UavFlag::kCoherent)));
  const SsaDef Image = shader.add(Op::makeDescriptorLoad(Type(ScalarType::kUav), Uav, Zero));
  const SsaDef Texel = shader.add(Op::makeImageLoad(Vec4, Image, None, None, Coord, None, None));
  shader.add(Op::makeImageStore(Image, None, Coord, Texel));
  shader.add(Op::makeImageAtomic(AtomicOp::kAdd, Uint, Image, None, Coord, Zero));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "storage image");

  constexpr uint32t      kOperandsArg = 5U;
  const SpirvInstruction Read         = Module.find(spv::OpImageRead);
  const SpirvInstruction Write        = Module.find(spv::OpImageWrite);
  checker.check(Read.arg(kOperandsArg)
                  == spv::ImageOperandsNonPrivateTexelMask
                  && Write.arg(4U)
                  == spv::ImageOperandsNonPrivateTexelMask,
                "coherent access");
  checker.check(Write.arg(3U) == Read.arg(2U), "stored value");
  checker.check(Module.has(spv::OpAtomicIAdd, 3U, {Module.find(spv::OpImageTexelPointer).arg(2U)}),
                "atomic");
}

void checkQueries(test::Checker& checker) {
  SpirvShader shader(ShaderStage::kPixel);
  const Type  Uint(ScalarType::kU32);
  const Type  Size = Type().addStructMember(ScalarType::kU32, 2U).addStructMember(ScalarType::kU32);
  const SsaDef Zero  = shader.builder.makeConstant(0U);
  const SsaDef Srv   = shader.add(Op::makeDclSrv(
    Type(ScalarType::kF32), shader.entryPoint, 0U, 0U, 1U, ResourceKind::kImage2DArray));
  const SsaDef Image = shader.add(Op::makeDescriptorLoad(Type(ScalarType::kSrv), Srv, Zero));
  shader.add(Op::makeImageQuerySize(Size, Image, Zero));
  shader.add(Op::makeImageQueryMips(Uint, Image));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "queries");
  checker.check(Module.hasCapability(spv::CapabilityImageQuery), "query capability");
  checker.check(
    Module.count(spv::OpImageQuerySizeLod) == 1U && Module.count(spv::OpCompositeConstruct) == 1U,
    "size and layer count");
  checker.check(Module.count(spv::OpImageQueryLevels) == 1U, "mip levels");
}

void run(test::Checker& checker) {
  checkSample(checker);
  checkStorage(checker);
  checkQueries(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runSpirvTest(dakt::swvk::dxbc_spv::run);
}
