/// @file spirv_memory_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks buffers, pointers and atomics of the SPIR-V back end
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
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

/// @returns Definition of a descriptor that is not an array
auto loadDescriptor(SpirvShader& shader, ScalarType type, SsaDef declaration) -> SsaDef {
  return shader.add(
    Op::makeDescriptorLoad(Type(type), declaration, shader.builder.makeConstant(0U)));
}

/// @brief Loads from two constant buffers of 256 and 4096 vectors
void buildConstantBuffers(SpirvShader& shader) {
  constexpr dakt::array<uint32t, 2> kSizes     = {256U, 4096U};
  constexpr uint32t                 kAlignment = 16U;

  const Type                        Vec4(BasicType(ScalarType::kF32, 4U));

  for (uint32t i = 0U; i < kSizes.size(); i++) {
    const Type   Buffer     = Type(ScalarType::kF32, 4U).addArrayDimension(kSizes[i]);
    const SsaDef Cbv        = shader.add(Op::makeDclCbv(Buffer, shader.entryPoint, 0U, i, 1U));
    const SsaDef Descriptor = loadDescriptor(shader, ScalarType::kCbv, Cbv);
    shader.add(Op::makeDebugName(Cbv, "cbuffer"));
    shader.add(Op::makeBufferLoad(Vec4, Descriptor, shader.builder.makeConstant(3U), kAlignment));
  }

  shader.finish();
}

void checkConstantBuffers(test::Checker& checker) {
  constexpr uint32t kStride = 16U;
  constexpr uint32t kLimit  = 16384U;

  SpirvShader       shader(ShaderStage::kVertex);
  buildConstantBuffers(shader);

  const auto CountClass = [](const SpirvModule& module, spv::StorageClass storageClass) -> usize {
    return static_cast<usize>(dakt::ranges::count_if(
      module.findAll(spv::OpVariable), [storageClass](const SpirvInstruction& instruction) -> bool {
        return instruction.arg(3U) == static_cast<uint32t>(storageClass);
      }));
  };

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "constant buffers");
  checker.check(CountClass(Module, spv::StorageClassUniform) == 2U, "uniform buffers");
  checker.check(Module.has(spv::OpDecorate, 2U, {uint32t{spv::DecorationArrayStride}, kStride}),
                "stride");
  checker.check(Module.has(spv::OpAccessChain, 4U, {Module.constantId(0U), Module.constantId(3U)}),
                "the array is wrapped in a struct");

  SpirvModule::Options sizeLimit;
  sizeLimit.maxCbvSize = kLimit;

  const SpirvModule Small(shader.builder, sizeLimit);
  checker.check(Small.isWellFormed()
                  && CountClass(Small, spv::StorageClassUniform)
                  == 1U
                  && CountClass(Small, spv::StorageClassStorageBuffer)
                  == 1U,
                "size limit");

  SpirvModule::Options countLimit;
  countLimit.maxCbvCount = 0;

  const SpirvModule Storage(shader.builder, countLimit);
  checker.check(Storage.isWellFormed() && CountClass(Storage, spv::StorageClassStorageBuffer) == 2U,
                "count limit");
}

void checkRawBuffer(test::Checker& checker) {
  SpirvShader  shader(ShaderStage::kCompute);
  const Type   Uint(ScalarType::kU32);
  const Type   Vec2(BasicType(ScalarType::kU32, 2U));
  const Type   Raw   = Type(ScalarType::kU32).addArrayDimension(0U);
  const SsaDef Entry = shader.entryPoint;
  const SsaDef Uav =
    shader.add(Op::makeDclUav(Raw, Entry, 0U, 0U, 1U, ResourceKind::kBufferRaw, UavFlags()));
  const SsaDef Counter    = shader.add(Op::makeDclUavCounter(Entry, Uav));
  const SsaDef Descriptor = loadDescriptor(shader, ScalarType::kUav, Uav);
  const SsaDef Count      = shader.add(Op::makeCounterAtomic(
    AtomicOp::kDec, Uint, loadDescriptor(shader, ScalarType::kUavCounter, Counter)));
  const SsaDef Value      = shader.add(Op::makeBufferLoad(Vec2, Descriptor, Count, 4U));
  shader.add(Op::makeBufferStore(Descriptor, shader.builder.makeConstant(3U), Value, 4U));
  shader.add(Op::makeBufferAtomic(
    AtomicOp::kCompareExchange, Uint, Descriptor, Count, shader.builder.makeConstant(1U, 2U)));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "raw buffer");
  checker.check(Module.count(spv::OpLoad)
                  == 2U
                  && Module.count(spv::OpCompositeConstruct)
                  == 1U
                  && Module.count(spv::OpStore)
                  == 2U,
                "vectors are split into scalars");
  checker.check(Module.has(spv::OpISub,
                           3U,
                           {Module.find(spv::OpAtomicIDecrement).arg(2U), Module.constantId(1U)}),
                "a decrement returns the new value");

  constexpr uint32t      kValueArg = 7U;
  const SpirvInstruction Exchange  = Module.find(spv::OpAtomicCompareExchange);
  checker.check(Exchange.arg(kValueArg)
                  == Module.constantId(2U)
                  && Exchange.arg(kValueArg + 1U)
                  == Module.constantId(1U),
                "the comparison value comes last");

  SpirvModule::Options options;
  options.nvRawAccessChains = true;

  const SpirvModule Nvidia(shader.builder, options);
  checker.check(Nvidia.isWellFormed()
                  && Nvidia.hasExtension("SPV_NV_raw_access_chains")
                  && Nvidia.count(spv::OpRawAccessChainNV)
                  == 2U
                  && Nvidia.count(spv::OpLoad)
                  == 1U,
                "raw access chains load vectors");
}

void checkPointers(test::Checker& checker) {
  constexpr uint64t kAddress   = 0x1'0000'0000ULL;
  constexpr uint32t kAlignment = 16U;

  SpirvShader       shader(ShaderStage::kVertex);
  const Type        Vec4(BasicType(ScalarType::kF32, 4U));
  const Type        Array = Type(ScalarType::kF32, 4U).addArrayDimension(0U);
  const SsaDef      Pointer =
    shader.add(Op::makePointer(Array, shader.builder.makeConstant(kAddress), UavFlag::kReadOnly));
  shader.add(Op::makeMemoryLoad(Vec4, Pointer, shader.builder.makeConstant(2U), kAlignment));
  shader.finish();

  const SpirvModule Module(shader.builder);
  checker.check(Module.isWellFormed(), "pointer");
  checker.check(
    Module.has(spv::OpTypePointer, 2U, {uint32t{spv::StorageClassPhysicalStorageBuffer}}),
    "physical pointer type");
  checker.check(Module.has(spv::OpMemberDecorate, 2U, {0U, uint32t{spv::DecorationNonWritable}}),
                "read-only memory");
  checker.check(Module.has(spv::OpLoad, 4U, {uint32t{spv::MemoryAccessAlignedMask}, kAlignment}),
                "alignment");
}

void run(test::Checker& checker) {
  checkConstantBuffers(checker);
  checkRawBuffer(checker);
  checkPointers(checker);
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  return dakt::swvk::test::runSpirvTest(dakt::swvk::dxbc_spv::run);
}
