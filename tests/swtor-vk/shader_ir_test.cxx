/// @file shader_ir_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the whole way from Direct3D 9 bytecode to SPIR-V with metadata and bindings
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_shader_ir.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <util/error.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace ir = dxbc_spv::ir;

using test::shader_ir::ConverterState;
using test::shader_ir::makeCreateInfo;
using test::shader_ir::makeOldPixelShader;
using test::shader_ir::makePixelShader;
using test::shader_ir::makeShader;
using test::shader_ir::makeVertexShader;

constexpr uint32t kLocalPushData  = 32U;
constexpr uint32t kHeaderWords    = 5U;
constexpr uint32t kAllComponents  = 4U;

/// Slot of the constants of the pixel shader
constexpr uint32t kPixelConstants = test::shader_ir::kConstantSlot;

/// @brief Walks over a module
class Module {

  public:
    explicit Module(SpirvCodeBuffer code)
        : m_code(dakt::move(code)) {}

    /// @returns Whether the instructions fill the module exactly
    [[nodiscard]] auto isComplete() -> bool {
      uint32t words = kHeaderWords;

      for (const SpirvInstruction Ins : m_code) {
        words += Ins.length();
      }

      return m_code.dwords() > kHeaderWords && words == m_code.dwords();
    }

    /// @brief Counts instructions by opcode and first arguments
    [[nodiscard]] auto count(spv::Op opCode, dakt::initializer_list<uint32t> args = {}) -> usize {
      usize result = 0U;

      for (const SpirvInstruction Ins : m_code) {
        uint32t index = 1U;
        bool    match = Ins.opCode() == opCode;

        for (const uint32t Arg : args) {
          match = match && Ins.arg(index) == Arg;
          index++;
        }

        result += match ? 1U : 0U;
      }

      return result;
    }

    /// @returns Number of objects with a decoration that has a certain value
    [[nodiscard]] auto countDecorations(spv::Decoration decoration, uint32t value) -> usize {
      usize result = 0U;

      for (const SpirvInstruction Ins : m_code) {
        result +=
          Ins.opCode() == spv::OpDecorate && Ins.arg(2U) == decoration && Ins.arg(3U) == value ? 1U
                                                                                               : 0U;
      }

      return result;
    }

    /// @returns Number of objects with a decoration that has no value
    [[nodiscard]] auto countDecorations(spv::Decoration decoration) -> usize {
      usize result = 0U;

      for (const SpirvInstruction Ins : m_code) {
        result += Ins.opCode() == spv::OpDecorate && Ins.arg(2U) == decoration ? 1U : 0U;
      }

      return result;
    }

    /// @returns Number of pointer types with a storage class
    [[nodiscard]] auto countPointerTypes(spv::StorageClass storage) -> usize {
      usize result = 0U;

      for (const SpirvInstruction Ins : m_code) {
        result += Ins.opCode() == spv::OpTypePointer && Ins.arg(2U) == storage ? 1U : 0U;
      }

      return result;
    }

    [[nodiscard]] auto words() const -> dakt::vector<uint32t> {
      const dakt::span Words(m_code.data(), m_code.dwords());
      return {Words.begin(), Words.end()};
    }

  private:
    SpirvCodeBuffer m_code;
};

/// @returns The binding with a type, or a default one
auto findBinding(const SwvkPipelineLayoutBuilder& layout, VkDescriptorType type)
  -> SwvkShaderDescriptor {
  for (const SwvkShaderDescriptor& binding : layout.getBindings()) {
    if (binding.getDescriptorType() == type) {
      return binding;
    }
  }

  return {};
}

/// @returns Linkage of a pixel shader after the vertex shader of this test
auto makeLinkage(SwvkIrShader& vertexShader) -> SwvkShaderLinkage {
  SwvkShaderLinkage linkage;
  linkage.prevStage        = VK_SHADER_STAGE_VERTEX_BIT;
  linkage.prevStageOutputs = vertexShader.getShaderMetadata().outputs;
  return linkage;
}

template <typename Proc> auto throwsError(const Proc& proc) -> bool {
  try {
    proc();
  } catch (const SwvkError&) {
    return true;
  }

  return false;
}

void checkVertexShader(test::Checker& checker) {
  constexpr uint32t        kInputs = 0x7U;

  const auto               Shader  = makeShader(makeVertexShader(), "vs");
  const SwvkShaderMetadata Data    = Shader->getShaderMetadata();

  checker.check(Data.stage == VK_SHADER_STAGE_VERTEX_BIT, "stage");
  checker.check(Data.inputs.getVarCount() == 3U && Data.inputs.computeMask() == kInputs,
                "vertex attributes");
  checker.check(Data.flags.test(SwvkShaderFlag::kExportsPosition), "exports the position");
  checker.check(!Data.flags.test(SwvkShaderFlag::kSemanticIo)
                  && Data.inputs.getVar(0U).semanticName.empty(),
                "no semantics unless asked for");
  checker.check(Data.inputTopology == VK_PRIMITIVE_TOPOLOGY_MAX_ENUM, "no topology");

  const SwvkPipelineLayoutBuilder Layout  = Shader->getLayout();
  const SwvkShaderDescriptor      Binding = findBinding(Layout, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);

  checker.check(Layout.getStageMask() == VK_SHADER_STAGE_VERTEX_BIT, "stage of the layout");
  checker.check(Binding.getResourceIndex()
                  == test::shader_ir::kConstantSlot
                  + 1U
                  && Binding.getAccess()
                  == VK_ACCESS_UNIFORM_READ_BIT
                  && Binding.isUniformBuffer()
                  && Binding.usesDescriptor()
                  && Binding.getSet()
                  == 1U,
                "constant buffer");
  checker.check(Layout.getSamplerHeapBindingCount() == 0U, "no samplers");
  checker.check(Layout.getSpecDataBindingCount()
                  == 1U
                  && Layout.getSpecDataBinding(0U).getSet()
                  == SwvkIrShader::kSpecDataSet,
                "spec data");

  Module code(Shader->getCode(nullptr, nullptr));
  checker.check(code.isComplete(), "module");
  checker.check(code.count(spv::OpEntryPoint, {spv::ExecutionModelVertex}) == 1U, "entry point");
}

void checkPixelShader(test::Checker& checker) {
  const auto               Shader = makeShader(makePixelShader(), "ps");
  const SwvkShaderMetadata Data   = Shader->getShaderMetadata();

  checker.check(Data.stage == VK_SHADER_STAGE_FRAGMENT_BIT, "stage");
  checker.check(Data.outputs.getVarCount()
                  == 1U
                  && Data.outputs.computeMask()
                  == 1U
                  && Data.outputs.getVar(0U).componentCount
                  == kAllComponents,
                "color output");
  checker.check(Data.specConstantMask == 2U, "specialization constant");
  checker.check(!Data.flags.test(SwvkShaderFlag::kHasSampleRateShading), "runs once per pixel");

  const SwvkPipelineLayoutBuilder Layout  = Shader->getLayout();
  const SwvkShaderDescriptor      Texture = findBinding(Layout, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
  const SwvkShaderDescriptor      Sampler = findBinding(Layout, VK_DESCRIPTOR_TYPE_SAMPLER);

  checker.check(Layout.getBindings().size() == 3U, "texture, sampler and constants");
  checker.check(Texture.getResourceIndex()
                  == 1U
                  && Texture.getViewType()
                  == VK_IMAGE_VIEW_TYPE_2D
                  && Texture.getAccess()
                  == VK_ACCESS_SHADER_READ_BIT
                  && Texture.usesDescriptor(),
                "texture");
  checker.check(Sampler.getResourceIndex()
                  == 1U
                  && !Sampler.usesDescriptor()
                  && Sampler.getBlockOffset()
                  == kLocalPushData,
                "sampler index in push data");
  checker.check(Layout.getSamplerHeapBindingCount() == 1U, "sampler heap");

  const SwvkPushDataBlock Local =
    Layout.getPushDataBlock(SwvkPushDataBlock::computeIndex(VK_SHADER_STAGE_FRAGMENT_BIT));

  checker.check(Local.getOffset()
                  == kLocalPushData
                  && Local.getSize()
                  == sizeof(uint32t)
                  && Local.getResourceDwordMask()
                  == 1U,
                "push data of the stage");

  Module code(Shader->getCode(nullptr, nullptr));
  checker.check(code.isComplete(), "module");
  checker.check(code.count(spv::OpSpecConstant)
                  == 0U
                  && code.countDecorations(spv::DecorationDescriptorSet, SwvkIrShader::kSpecDataSet)
                  == 1U,
                "states come from a buffer if the pipeline is not known");
}

void checkOldPixelShader(test::Checker& checker) {
  const auto                      Shader   = makeShader(makeOldPixelShader(), "old");
  const SwvkPipelineLayoutBuilder Layout   = Shader->getLayout();

  usize                           textures = 0U;

  for (const SwvkShaderDescriptor& binding : Layout.getBindings()) {
    textures += binding.getDescriptorType() == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ? 1U : 0U;
  }

  checker.check(textures
                  == 1U
                  && findBinding(Layout, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE).getViewType()
                  == VK_IMAGE_VIEW_TYPE_MAX_ENUM,
                "one binding for textures of any type");

  const SwvkPushDataBlock Shared = Layout.getPushDataBlock(0U);
  checker.check(Shared.getStageMask()
                  == VK_SHADER_STAGE_ALL_GRAPHICS
                  && Shared.getOffset()
                  == 0U
                  && Shared.getSize()
                  != 0U,
                "push data of all stages, for fog");

  Module code(Shader->getCode(nullptr, nullptr));
  checker.check(code.isComplete() && code.count(spv::OpTypeImage) == 3U, "all types of textures");
}

void checkLinkage(test::Checker& checker) {
  const auto        Vertex  = makeShader(makeVertexShader(), "vs");
  const auto        Pixel   = makeShader(makePixelShader(), "ps");

  SwvkShaderLinkage linkage = makeLinkage(*Vertex);
  Module            plain(Pixel->getCode(nullptr, &linkage));

  checker.check(plain.isComplete(), "module");
  checker.check(plain.count(spv::OpSpecConstant) == 1U, "states are specialization constants");
  checker.check(plain.countDecorations(spv::DecorationFlat) == 0U, "smooth shading");

  // Without the outputs, the color and the coordinates read zero
  const auto Inputs =
    static_cast<usize>(dakt::popcount(Pixel->getShaderMetadata().inputs.computeMask()));
  SwvkShaderLinkage empty;
  empty.prevStage = VK_SHADER_STAGE_VERTEX_BIT;
  Module undefined(Pixel->getCode(nullptr, &empty));
  checker.check(undefined.isComplete()
                  && undefined.countDecorations(spv::DecorationLocation)
                  == plain.countDecorations(spv::DecorationLocation)
                  - Inputs,
                "inputs that nothing writes");

  linkage.fsDualSrcBlend = true;
  Module dual(Pixel->getCode(nullptr, &linkage));
  checker.check(dual.countDecorations(spv::DecorationIndex) != 0U, "dual-source blending");
  linkage.fsDualSrcBlend   = false;

  linkage.rtSwizzles[0U].r = VK_COMPONENT_SWIZZLE_B;
  linkage.rtSwizzles[0U].b = VK_COMPONENT_SWIZZLE_R;
  Module swizzled(Pixel->getCode(nullptr, &linkage));
  checker.check(swizzled.isComplete() && swizzled.words() != plain.words(), "output swizzle");

  SwvkShaderLinkage attributes;
  Module            noAttributes(Vertex->getCode(nullptr, &attributes));
  attributes.prevStageOutputs =
    SwvkShaderIo::forVertexBindings(Vertex->getShaderMetadata().inputs.computeMask());
  Module allAttributes(Vertex->getCode(nullptr, &attributes));
  checker.check(allAttributes.countDecorations(spv::DecorationLocation)
                  == noAttributes.countDecorations(spv::DecorationLocation)
                  + 3U,
                "vertex attributes that are not bound");
}

void checkShading(test::Checker& checker) {
  const auto             Vertex = makeShader(makeVertexShader(), "vs");

  SwvkIrShaderCreateInfo info   = makeCreateInfo();
  info.flatShadingInputs        = ~0U;
  const auto        Flat        = makeShader(makePixelShader(), "flat", info);
  SwvkShaderLinkage linkage     = makeLinkage(*Vertex);
  linkage.fsFlatShading         = true;
  Module flat(Flat->getCode(nullptr, &linkage));

  checker.check(Flat->getShaderMetadata().flatShadingInputs
                  == Flat->getShaderMetadata().inputs.computeMask(),
                "inputs that support flat shading");
  checker.check(flat.countDecorations(spv::DecorationFlat) != 0U, "flat shading");

  linkage.fsFlatShading = false;
  info.options.flags.set(SwvkShaderCompileFlag::kEnableSampleRateShading);
  const auto Sample = makeShader(makePixelShader(), "sample", info);
  Module     sample(Sample->getCode(nullptr, &linkage));

  checker.check(Sample->getShaderMetadata().flags.test(SwvkShaderFlag::kHasSampleRateShading),
                "runs once per sample");
  checker.check(sample.countDecorations(spv::DecorationSample) != 0U, "sample interpolation");

  linkage.sampleLocations = true;
  Module locations(Sample->getCode(nullptr, &linkage));
  checker.check(locations.countDecorations(spv::DecorationSample) == 0U,
                "not with sample locations");
}

void checkBindingMap(test::Checker& checker) {
  constexpr uint32t               kSet       = 6U;
  constexpr uint32t               kBinding   = 25U;
  constexpr uint32t               kNewOffset = 128U;

  const auto                      Shader     = makeShader(makePixelShader(), "ps");
  const SwvkPipelineLayoutBuilder Layout     = Shader->getLayout();
  const SwvkShaderDescriptor      Texture = findBinding(Layout, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
  const uint32t        Index = SwvkPushDataBlock::computeIndex(VK_SHADER_STAGE_FRAGMENT_BIT);

  SwvkShaderBindingMap map;
  map.addBinding({VK_SHADER_STAGE_FRAGMENT_BIT, Texture.getSet(), Texture.getBinding()},
                 {VK_SHADER_STAGE_FRAGMENT_BIT, kSet, kBinding});
  map.addPushData(Layout.getPushDataBlock(0U), 0U);
  map.addPushData(Layout.getPushDataBlock(Index), kNewOffset);

  Module code(Shader->getCode(&map, nullptr));
  checker.check(code.countDecorations(spv::DecorationDescriptorSet, kSet)
                  == 1U
                  && code.countDecorations(spv::DecorationBinding, kBinding)
                  == 1U,
                "binding of the texture");

  bool moved = false;

  for (const uint32t Word : code.words()) {
    moved = moved || Word == kNewOffset;
  }

  checker.check(moved, "offset of the push data");
}

/// @returns Whether a module has pointers to buffer addresses
auto usesPointers(Module& code) -> bool {
  return code.countPointerTypes(spv::StorageClassPhysicalStorageBuffer) != 0U;
}

void checkDescriptorModels(test::Checker& checker) {
  constexpr uint32t      kAddressMask = 0xCU;
  constexpr uint32t      kAddress     = kLocalPushData + 8U;

  SwvkIrShaderCreateInfo info         = makeCreateInfo();
  info.options.flags.set(SwvkShaderCompileFlag::kLowerInBoundsCbvToBda);
  const auto Address = makeShader(makePixelShader(), "address", info);

  info               = makeCreateInfo();
  info.options.spirv.set(SwvkShaderSpirvFlag::kSupportsDescriptorHeap);
  const auto Heap = makeShader(makePixelShader(), "heap", info);

  for (const auto& shader : {Address, Heap}) {
    const SwvkPipelineLayoutBuilder Layout = shader->getLayout();
    const SwvkShaderDescriptor Constants   = findBinding(Layout, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    const SwvkPushDataBlock    Local =
      Layout.getPushDataBlock(SwvkPushDataBlock::computeIndex(VK_SHADER_STAGE_FRAGMENT_BIT));

    checker.check(!Constants.usesDescriptor()
                    && Constants.getBlockOffset()
                    == kAddress
                    && Constants.getResourceIndex()
                    == kPixelConstants,
                  "address in push data");
    checker.check(Local.getAlignment()
                    == sizeof(uint64t)
                    && Local.getResourceDwordMask()
                    == (1U | kAddressMask),
                  "push data with the sampler and the address");
  }

  Module address(Address->getCode(nullptr, nullptr));
  Module heap(Heap->getCode(nullptr, nullptr));

  checker.check(address.isComplete() && usesPointers(address),
                "constants are read through a pointer");
  checker.check(heap.isComplete() && !usesPointers(heap),
                "the driver maps the buffer to the address");

  // A constant buffer that is too large for the device
  info                              = makeCreateInfo();
  info.options.maxUniformBufferSize = kHeaderWords;
  const auto                 Small  = makeShader(makePixelShader(), "small", info);
  const SwvkShaderDescriptor Buffer =
    findBinding(Small->getLayout(), VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
  checker.check(Buffer.getResourceIndex()
                  == kPixelConstants
                  && Buffer.getAccess()
                  == VK_ACCESS_SHADER_READ_BIT
                  && Buffer.isUniformBuffer(),
                "large constant buffer");
}

void checkSmallPushData(test::Checker& checker) {
  const auto             Native = makeShader(makeOldPixelShader(), "native");

  SwvkIrShaderCreateInfo info   = makeCreateInfo();
  info.options.flags.clr(SwvkShaderCompileFlag::kSupportsSubDwordPushData);
  const auto Lowered = makeShader(makeOldPixelShader(), "lowered", info);

  Module     native(Native->getCode(nullptr, nullptr));
  Module     lowered(Lowered->getCode(nullptr, nullptr));

  // The index of the sampler and the fog color
  checker.check(native.isComplete()
                  && native.count(spv::OpCapability, {spv::CapabilityInt16})
                  == 1U
                  && native.count(spv::OpCapability, {spv::CapabilityInt8})
                  == 1U,
                "small types in push data");
  checker.check(lowered.isComplete()
                  && lowered.count(spv::OpBitFieldUExtract)
                  > native.count(spv::OpBitFieldUExtract),
                "bits of dwords");
  checker.check(
    dakt::ranges::equal(Native->getLayout().getBindings(),
                        Lowered->getLayout().getBindings(),
                        [](const auto& a, const auto& b) -> bool { return !a.lt(b) && !b.lt(a); }),
    "the layout is the same");
}

void checkSemantics(test::Checker& checker) {
  SwvkIrShaderCreateInfo info = makeCreateInfo();
  info.options.flags.set(SwvkShaderCompileFlag::kSemanticIo);
  const SwvkShaderMetadata Data = makeShader(makePixelShader(), "ps", info)->getShaderMetadata();

  checker.check(Data.flags.test(SwvkShaderFlag::kSemanticIo), "flag");

  bool named = Data.inputs.getVarCount() != 0U;

  for (uint32t i = 0U; i < Data.inputs.getVarCount(); i++) {
    const SwvkShaderIoVar& var = Data.inputs.getVar(i);
    named = named && (var.builtIn != spv::BuiltInMax || !var.semanticName.empty());
  }

  checker.check(named, "every input has a semantic");
}

void checkConversion(test::Checker& checker) {
  constexpr usize kThreads = 8U;

  ConverterState  state;
  const auto      Shader = makeShader(makePixelShader(), "shared", makeCreateInfo(), &state);

  checker.check(state.conversions.load() == 0U, "nothing happens before it is needed");
  checker.check(Shader->debugName() == "shared", "name");

  // The first conversion fails, and the next one starts again
  state.failures = 1U;
  checker.check(throwsError([&Shader]() -> void { Shader->compile(); }), "failed conversion");
  checker.check(state.alive.load() == 1U, "the source is still there");

  {
    dakt::vector<Thread> threads;
    threads.reserve(kThreads);

    for (usize i = 0U; i < kThreads; i++) {
      threads.emplace_back([&Shader]() -> void { Shader->compile(); });
    }

    for (Thread& thread : threads) {
      thread.join();
    }
  }

  checker.check(state.conversions.load() == 2U, "one thread converts for all");
  checker.check(state.alive.load() == 0U, "the source is released");
  checker.check(state.dumps.load() == 0U, "no dump without a path");

  const auto   Code = Module(Shader->getCode(nullptr, nullptr)).words();
  const auto   Ir   = Shader->getSerializedIr();

  SwvkIrShader copy(Shader->debugName(),
                    Shader->getShaderCreateInfo(),
                    Shader->getShaderMetadata(),
                    Shader->getLayout(),
                    {Ir.begin(), Ir.end()});
  checker.check(Module(copy.getCode(nullptr, nullptr)).words() == Code, "created from its parts");
  checker.check(copy.debugName() == "shared", "name of the copy");

  dakt::ostringstream stream;
  copy.dump(stream);
  dakt::vector<uint32t> dumped(stream.str().size() / sizeof(uint32t));
  dakt::memcpy(dumped.data(), stream.str().data(), dumped.size() * sizeof(uint32t));
  checker.check(dumped == Code, "dump");

  SwvkIrShader damaged("damaged",
                       Shader->getShaderCreateInfo(),
                       Shader->getShaderMetadata(),
                       Shader->getLayout(),
                       {Ir.begin(), Ir.begin() + kLocalPushData});
  checker.check(
    throwsError([&damaged]() -> void { static_cast<void>(damaged.getCode(nullptr, nullptr)); }),
    "damaged IR");
}

/// @brief Builds a shader that Direct3D 9 does not have
class IrConverter final : public SwvkIrShaderConverter {

  public:
    enum class Kind : uint8t {
      kSamplerArray,
      kUav,
      kCompute,
    };

    explicit IrConverter(Kind kind)
        : m_kind(kind) {}

    void convertShader(ir::Builder& builder) override {
      const ir::SsaDef Function = builder.add(ir::Op::makeFunction(ir::Type()));
      builder.add(ir::Op::makeFunctionEnd());
      const ir::SsaDef Entry = builder.add(ir::Op::makeEntryPoint(
        Function, m_kind == Kind::kCompute ? ir::ShaderStage::kCompute : ir::ShaderStage::kPixel));
      builder.setCursor(Function);

      if (m_kind == Kind::kCompute) {
        builder.add(ir::Op::makeSetCsWorkgroupSize(Entry, 1U, 1U, 1U));
      } else if (m_kind == Kind::kUav) {
        addUav(builder, Entry);
      } else {
        addSamplerArray(builder, Entry);
      }
    }

    [[nodiscard]] auto determineResourceIndex(ir::ShaderStage /*stage*/,
                                              ir::ScalarType /*type*/,
                                              uint32t /*regSpace*/,
                                              uint32t regIndex) const -> uint32t override {
      return regIndex;
    }

    void               dumpSource(const dakt::string& /*path*/) const override {}

    [[nodiscard]] auto getDebugName() const -> dakt::string override { return "ir"; }

  private:
    Kind        m_kind;

    static void addUav(ir::Builder& builder, ir::SsaDef entry) {
      const ir::Type   Float(ir::ScalarType::kF32);
      const ir::SsaDef Uav =
        builder.add(ir::Op::makeDclUav(ir::Type(ir::ScalarType::kF32).addArrayDimension(0U),
                                       entry,
                                       0U,
                                       0U,
                                       1U,
                                       ir::ResourceKind::kBufferRaw,
                                       ir::UavFlag::kWriteOnly));
      const ir::SsaDef Zero  = builder.makeConstant(0U);
      const ir::SsaDef Value = builder.makeConstant(1.0F);
      const ir::SsaDef Descriptor =
        builder.add(ir::Op::makeDescriptorLoad(ir::Type(ir::ScalarType::kUav), Uav, Zero));
      builder.add(ir::Op::makeBufferStore(Descriptor, Zero, Value, sizeof(float)));
    }

    /// @brief Samples a texture with an element of a sampler array that an input selects
    static void addSamplerArray(ir::Builder& builder, ir::SsaDef entry) {
      const ir::Type   Uint(ir::ScalarType::kU32);
      const ir::Type   Float4(ir::ScalarType::kF32, kAllComponents);

      const ir::SsaDef Input =
        builder.add(ir::Op::makeDclInput(Uint, entry, 0U, 0U, ir::InterpolationMode::kFlat));
      const ir::SsaDef Samplers = builder.add(ir::Op::makeDclSampler(entry, 0U, 2U, 3U));
      builder.add(ir::Op::makeDebugName(Samplers, "samplers"));
      const ir::SsaDef Texture = builder.add(ir::Op::makeDclSrv(
        ir::Type(ir::ScalarType::kF32), entry, 0U, 0U, 1U, ir::ResourceKind::kImage2D));
      const ir::SsaDef Output  = builder.add(ir::Op::makeDclOutput(Float4, entry, 0U, 0U));

      const ir::SsaDef Index   = builder.add(ir::Op::makeInputLoad(Uint, Input, {}));
      const ir::SsaDef Sampler = builder.add(
        ir::Op::makeDescriptorLoad(ir::Type(ir::ScalarType::kSampler), Samplers, Index));
      const ir::SsaDef Zero = builder.makeConstant(0U);
      const ir::SsaDef Descriptor =
        builder.add(ir::Op::makeDescriptorLoad(ir::Type(ir::ScalarType::kSrv), Texture, Zero));
      const ir::SsaDef Coord = builder.makeConstant(0.0F, 1.0F);
      const ir::SsaDef Color = builder.add(ir::Op::makeImageSample(
        Float4, Descriptor, Sampler, {}, Coord, {}, {}, {}, {}, {}, {}, {}));
      builder.add(ir::Op::makeOutputStore(Output, {}, Color));
    }
};

void checkOtherShaders(test::Checker& checker) {
  using Kind = IrConverter::Kind;

  const auto Array =
    makeRc<SwvkIrShader>(makeCreateInfo(), makeRc<IrConverter>(Kind::kSamplerArray));
  Module code(Array->getCode(nullptr, nullptr));
  usize  samplers = 0U;

  for (const SwvkShaderDescriptor& binding : Array->getLayout().getBindings()) {
    if (binding.getDescriptorType() == VK_DESCRIPTOR_TYPE_SAMPLER) {
      checker.check(binding.getResourceIndex()
                      == 2U
                      + samplers
                      && binding.getBlockOffset()
                      == kLocalPushData
                      + (samplers * sizeof(uint16t)),
                    "element of a sampler array");
      samplers++;
    }
  }

  checker.check(samplers == 3U, "bindings of a sampler array");
  checker.check(code.isComplete() && code.count(spv::OpFunctionCall) != 0U,
                "function that selects a sampler");

  for (const Kind ShaderKind : {Kind::kUav, Kind::kCompute}) {
    const auto Shader = makeRc<SwvkIrShader>(makeCreateInfo(), makeRc<IrConverter>(ShaderKind));
    checker.check(throwsError([&Shader]() -> void { Shader->compile(); }), "not supported");
  }
}

/// @brief Converts a shader once the thread that does it is sped up
class SlowConverter final : public SwvkIrShaderConverter {

  public:
    explicit SlowConverter(dakt::atomic<int>& firstPriority)
        : m_first_priority(&firstPriority) {}

    void convertShader(ir::Builder& builder) override {
      constexpr dakt::chrono::minutes kTimeout(5);
      const auto                      Deadline = dakt::chrono::steady_clock::now() + kTimeout;

      m_first_priority->store(getPriority());
      m_first_priority->notify_all();

      while (getPriority() != THREAD_PRIORITY_NORMAL) {
        if (dakt::chrono::steady_clock::now() > Deadline) {
          throw SwvkError("nobody has sped up the conversion");
        }

        this_thread::yield();
      }

      m_converter->convertShader(builder);
    }

    [[nodiscard]] auto determineResourceIndex(ir::ShaderStage stage,
                                              ir::ScalarType  type,
                                              uint32t         regSpace,
                                              uint32t         regIndex) const -> uint32t override {
      return m_converter->determineResourceIndex(stage, type, regSpace, regIndex);
    }

    void               dumpSource(const dakt::string& /*path*/) const override {}

    [[nodiscard]] auto getDebugName() const -> dakt::string override { return "slow"; }

  private:
    dakt::atomic<int>* m_first_priority;
    Rc<IrConverter>    m_converter = makeRc<IrConverter>(IrConverter::Kind::kSamplerArray);

    static auto getPriority() noexcept -> int { return ::GetThreadPriority(::GetCurrentThread()); }
};

/// A thread that needs the metadata of a shader speeds up the worker that converts it
void checkPriority(test::Checker& checker) {
  constexpr int     kUnknown      = THREAD_PRIORITY_ERROR_RETURN;
  dakt::atomic<int> firstPriority = {kUnknown};

  const auto Shader = makeRc<SwvkIrShader>(makeCreateInfo(), makeRc<SlowConverter>(firstPriority));

  Thread     worker([&Shader]() -> void {
    this_thread::setBackground();
    // The way of a worker that needs the metadata first, where two locks are involved
    static_cast<void>(Shader->metadata());
  });

  firstPriority.wait(kUnknown);
  checker.check(firstPriority.load() == THREAD_PRIORITY_LOWEST, "a worker has a low priority");

  bool converted = false;

  try {
    converted = Shader->metadata().stage == VK_SHADER_STAGE_FRAGMENT_BIT;
  } catch (const SwvkError&) {
    converted = false;
  }

  worker.join();
  checker.check(converted, "whoever waits for the conversion speeds it up");
}

void checkCreateInfo(test::Checker& checker) {
  const SwvkIrShaderCreateInfo Info             = makeCreateInfo();

  // One for each member
  constexpr usize                      kMembers = 7U;
  dakt::vector<SwvkIrShaderCreateInfo> others(kMembers, Info);
  usize                                index = 0U;
  others[index++].options.flags.set(SwvkShaderCompileFlag::kLowerItoF);
  others[index++].options.spirv.set(SwvkShaderSpirvFlag::kZeroScratchMemory);
  others[index++].options.maxUniformBufferSize      = 1U;
  others[index++].options.maxUniformBufferCount     = 1;
  others[index++].options.builtInPushDataOffset     = 1U;
  others[index++].options.minStorageBufferAlignment = 1U;
  others[index].flatShadingInputs                   = 1U;

  checker.check(Info.eq(makeCreateInfo()) && Info.hash() == makeCreateInfo().hash(), "equal");

  for (const SwvkIrShaderCreateInfo& other : others) {
    checker.check(!Info.eq(other) && Info.hash() != other.hash(), "every member counts");
  }

  // Padding between the members does not
  constexpr unsigned char kPadding = 0xFFU;

  struct alignas(SwvkIrShaderCreateInfo) Storage {
      dakt::array<unsigned char, sizeof(SwvkIrShaderCreateInfo)> bytes = {};
  };

  Storage zeros;
  Storage ones;
  ones.bytes.fill(kPadding);
  void*       pZeroBytes = zeros.bytes.data();
  void*       pOneBytes  = ones.bytes.data();
  const auto* pZeros     = dakt::construct_at(static_cast<SwvkIrShaderCreateInfo*>(pZeroBytes));
  const auto* pOnes      = dakt::construct_at(static_cast<SwvkIrShaderCreateInfo*>(pOneBytes));
  checker.check(pZeros->eq(*pOnes) && pZeros->hash() == pOnes->hash(), "padding");
}

auto run() -> int {
  test::Checker checker;

  checkVertexShader(checker);
  checkPixelShader(checker);
  checkOldPixelShader(checker);
  checkLinkage(checker);
  checkShading(checker);
  checkBindingMap(checker);
  checkDescriptorModels(checker);
  checkSmallPushData(checker);
  checkSemantics(checker);
  checkConversion(checker);
  checkOtherShaders(checker);
  checkPriority(checker);
  checkCreateInfo(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
