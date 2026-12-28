/// @file shader_spirv_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks metadata and code patching of SPIR-V shaders
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <initializer_list>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <spirv/code_buffer.hxx>
#include <spirv/include.hxx>
#include <spirv/instruction.hxx>
#include <support/check.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/shader_spirv.hxx>
#include <swtor-vk/shaders/cursor_vert.hxx>
#include <swtor-vk/shaders/dummy_frag.hxx>
#include <swtor-vk/shaders/mipgen_comp.hxx>
#include <swtor-vk/shaders/present_frag.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// The words of one instruction
using Words                       = dakt::vector<uint32t>;

constexpr uint32t kSpirv10        = spvVersion(1U, 0U);
constexpr uint32t kSpirv16        = spvVersion(1U, 6U);

// IDs in the test modules
constexpr uint32t kMain           = 1U;
constexpr uint32t kSourceFile     = 2U;
constexpr uint32t kVoid           = 3U;
constexpr uint32t kFunctionType   = 4U;
constexpr uint32t kUint           = 5U;
constexpr uint32t kFloat          = 6U;
constexpr uint32t kVec2           = 7U;
constexpr uint32t kVec4           = 8U;
constexpr uint32t kSpecStruct     = 9U;
constexpr uint32t kPushStruct     = 10U;
constexpr uint32t kArray          = 11U;
constexpr uint32t kPtrSpec        = 12U;
constexpr uint32t kPtrPush        = 13U;
constexpr uint32t kPtrUniformUint = 14U;
constexpr uint32t kPtrInVec2      = 15U;
constexpr uint32t kPtrInVec4      = 16U;
constexpr uint32t kPtrInFloat     = 17U;
constexpr uint32t kPtrInArray     = 18U;
constexpr uint32t kPtrOutVec2     = 19U;
constexpr uint32t kPtrOutVec4     = 20U;
constexpr uint32t kPtrOutFloat    = 21U;
constexpr uint32t kUint0          = 22U;
constexpr uint32t kUint1          = 23U;
constexpr uint32t kUint2          = 24U;
constexpr uint32t kUint3          = 25U;
constexpr uint32t kInColor        = 26U;
constexpr uint32t kInCoord        = 27U;
constexpr uint32t kOutColor       = 28U;
constexpr uint32t kOutBlend       = 29U;
constexpr uint32t kOutDepth       = 30U;
constexpr uint32t kSpecData       = 31U;
constexpr uint32t kPushData       = 32U;
constexpr uint32t kLabel          = 33U;
constexpr uint32t kChain0         = 34U;
constexpr uint32t kChain1         = 35U;
constexpr uint32t kLoad0          = 37U;
constexpr uint32t kLoad1          = 38U;
constexpr uint32t kLoad2          = 39U;
constexpr uint32t kFirstFree      = 40U;

constexpr uint32t kSpecSet        = 2U;
constexpr uint32t kSpecBinding    = 4U;
constexpr uint32t kPushOffset     = 64U;
constexpr uint32t kScalarSize     = 32U;

/// @brief Writes a module one instruction at a time
class ModuleWriter {

  public:
    explicit ModuleWriter(uint32t version) { m_code.putHeader(version, kFirstFree); }

    auto add(spv::Op op, dakt::initializer_list<uint32t> args) -> ModuleWriter& {
      m_code.putIns(op, static_cast<uint16t>(args.size() + 1U));

      for (const uint32t Arg : args) {
        m_code.putWord(Arg);
      }

      return *this;
    }

    /// Adds an instruction with a string after the first arguments
    auto addWithString(spv::Op                         op,
                       dakt::initializer_list<uint32t> args,
                       dakt::string_view               text,
                       dakt::initializer_list<uint32t> moreArgs = {}) -> ModuleWriter& {
      m_code.putIns(
        op,
        static_cast<uint16t>(args.size() + SpirvCodeBuffer::strLen(text) + moreArgs.size() + 1U));

      for (const uint32t Arg : args) {
        m_code.putWord(Arg);
      }

      m_code.putStr(text);

      for (const uint32t Arg : moreArgs) {
        m_code.putWord(Arg);
      }

      return *this;
    }

    [[nodiscard]] auto code() const -> SpirvCodeBuffer { return m_code; }

  private:
    SpirvCodeBuffer m_code;
};

/// @returns The words of an instruction without a string
auto ins(spv::Op op, dakt::initializer_list<uint32t> args) -> Words {
  Words result = {op | (static_cast<uint32t>(args.size() + 1U) << spv::WordCountShift)};
  result.insert(result.end(), args.begin(), args.end());
  return result;
}

/// @returns Every instruction of a module
auto split(SpirvCodeBuffer code) -> dakt::vector<Words> {
  dakt::vector<Words> result;

  for (const SpirvInstruction Ins : code) {
    Words& words = result.emplace_back();

    for (uint32t i = 0U; i < Ins.length(); i++) {
      words.push_back(Ins.arg(i));
    }
  }

  return result;
}

auto has(const dakt::vector<Words>& code, const Words& instruction) -> bool {
  return dakt::ranges::contains(code, instruction);
}

/// @returns The first instruction with an op code whose first arguments are @p args, or nothing
auto findIns(const dakt::vector<Words>& code, spv::Op op, dakt::initializer_list<uint32t> args = {})
  -> Words {
  for (const Words& words : code) {
    if ((words.front() & spv::OpCodeMask)
        == static_cast<uint32t>(op)
        && dakt::ranges::starts_with(dakt::span(words).subspan(1U), args)) {
      return words;
    }
  }

  return {};
}

auto isSame(const SpirvCodeBuffer& a, const SpirvCodeBuffer& b) -> bool {
  return dakt::ranges::equal(dakt::span(a.data(), a.dwords()), dakt::span(b.data(), b.dwords()));
}

/// @brief A fragment shader with interpolated inputs, two color outputs, push data and a spec data
///        buffer
auto makeFragment(uint32t version = kSpirv10) -> SpirvCodeBuffer {
  ModuleWriter module(version);
  module.add(spv::OpCapability, {spv::CapabilityShader})
    .add(spv::OpCapability, {spv::CapabilitySampleRateShading})
    .add(spv::OpMemoryModel, {spv::AddressingModelLogical, spv::MemoryModelGLSL450});

  if (version == kSpirv16) {
    module.addWithString(
      spv::OpEntryPoint,
      {spv::ExecutionModelFragment, kMain},
      "main",
      {kInColor, kInCoord, kSpecData, kOutColor, kOutBlend, kOutDepth, kPushData});
  } else {
    module.addWithString(spv::OpEntryPoint,
                         {spv::ExecutionModelFragment, kMain},
                         "main",
                         {kInColor, kInCoord, kOutColor, kOutBlend, kOutDepth});
  }

  module.add(spv::OpExecutionMode, {kMain, spv::ExecutionModeOriginUpperLeft})
    .addWithString(spv::OpString, {kSourceFile}, "test.frag")
    .add(spv::OpSource, {spv::SourceLanguageGLSL, 0U, kSourceFile})
    .addWithString(spv::OpName, {kSpecData}, "specData")
    .addWithString(spv::OpName, {kOutColor}, "color")
    .addWithString(spv::OpMemberName, {kSpecStruct, 0U}, "mode")
    .addWithString(spv::OpMemberName, {kSpecStruct, 1U}, "levels")
    .add(spv::OpDecorate, {kInColor, spv::DecorationLocation, 0U})
    .add(spv::OpDecorate, {kInCoord, spv::DecorationLocation, 1U})
    .add(spv::OpDecorate, {kInCoord, spv::DecorationCentroid})
    .add(spv::OpDecorate, {kOutColor, spv::DecorationLocation, 0U})
    .add(spv::OpDecorate, {kOutColor, spv::DecorationIndex, 0U})
    .add(spv::OpDecorate, {kOutBlend, spv::DecorationLocation, 1U})
    .add(spv::OpDecorate, {kOutBlend, spv::DecorationIndex, 0U})
    .add(spv::OpDecorate, {kOutDepth, spv::DecorationLocation, 2U})
    .add(spv::OpDecorate, {kSpecStruct, spv::DecorationBlock})
    .add(spv::OpMemberDecorate, {kSpecStruct, 0U, spv::DecorationOffset, 0U})
    .add(spv::OpMemberDecorate, {kSpecStruct, 1U, spv::DecorationOffset, 4U})
    .add(spv::OpDecorate, {kSpecData, spv::DecorationDescriptorSet, kSpecSet})
    .add(spv::OpDecorate, {kSpecData, spv::DecorationBinding, kSpecBinding})
    .add(spv::OpDecorate, {kPushStruct, spv::DecorationBlock})
    .add(spv::OpMemberDecorate, {kPushStruct, 0U, spv::DecorationOffset, 0U})
    .add(spv::OpMemberDecorate, {kPushStruct, 1U, spv::DecorationOffset, kPushOffset})
    .add(spv::OpTypeVoid, {kVoid})
    .add(spv::OpTypeFunction, {kFunctionType, kVoid})
    .add(spv::OpTypeInt, {kUint, kScalarSize, 0U})
    .add(spv::OpTypeFloat, {kFloat, kScalarSize})
    .add(spv::OpTypeVector, {kVec2, kFloat, 2U})
    .add(spv::OpTypeVector, {kVec4, kFloat, 4U})
    .add(spv::OpTypeStruct, {kSpecStruct, kUint, kUint})
    .add(spv::OpTypeStruct, {kPushStruct, kVec4, kFloat})
    .add(spv::OpTypePointer, {kPtrSpec, spv::StorageClassUniform, kSpecStruct})
    .add(spv::OpTypePointer, {kPtrPush, spv::StorageClassPushConstant, kPushStruct})
    .add(spv::OpTypePointer, {kPtrUniformUint, spv::StorageClassUniform, kUint})
    .add(spv::OpTypePointer, {kPtrInVec2, spv::StorageClassInput, kVec2})
    .add(spv::OpTypePointer, {kPtrInVec4, spv::StorageClassInput, kVec4})
    .add(spv::OpTypePointer, {kPtrInFloat, spv::StorageClassInput, kFloat})
    .add(spv::OpTypePointer, {kPtrOutVec2, spv::StorageClassOutput, kVec2})
    .add(spv::OpTypePointer, {kPtrOutVec4, spv::StorageClassOutput, kVec4})
    .add(spv::OpTypePointer, {kPtrOutFloat, spv::StorageClassOutput, kFloat})
    .add(spv::OpConstant, {kUint, kUint0, 0U})
    .add(spv::OpConstant, {kUint, kUint1, 1U})
    .add(spv::OpVariable, {kPtrInVec4, kInColor, spv::StorageClassInput})
    .add(spv::OpVariable, {kPtrInVec2, kInCoord, spv::StorageClassInput})
    .add(spv::OpVariable, {kPtrOutVec4, kOutColor, spv::StorageClassOutput})
    .add(spv::OpVariable, {kPtrOutVec2, kOutBlend, spv::StorageClassOutput})
    .add(spv::OpVariable, {kPtrOutFloat, kOutDepth, spv::StorageClassOutput})
    .add(spv::OpVariable, {kPtrSpec, kSpecData, spv::StorageClassUniform})
    .add(spv::OpVariable, {kPtrPush, kPushData, spv::StorageClassPushConstant})
    .add(spv::OpFunction, {kVoid, kMain, spv::FunctionControlMaskNone, kFunctionType})
    .add(spv::OpLabel, {kLabel})
    .add(spv::OpAccessChain, {kPtrUniformUint, kChain0, kSpecData, kUint1})
    .add(spv::OpAccessChain, {kPtrInFloat, kChain1, kInCoord, kUint0})
    .add(spv::OpLoad, {kUint, kLoad0, kChain0})
    .add(spv::OpLoad, {kFloat, kLoad1, kChain1})
    .add(spv::OpLoad, {kVec4, kLoad2, kInColor})
    .add(spv::OpStore, {kOutColor, kLoad2})
    .add(spv::OpStore, {kOutDepth, kLoad1})
    .add(spv::OpReturn, {})
    .add(spv::OpFunctionEnd, {});
  return module.code();
}

/// @brief A geometry shader that reads vertices 0 and 2 of a triangle
auto makeGeometry() -> SpirvCodeBuffer {
  ModuleWriter module(kSpirv10);
  module.add(spv::OpCapability, {spv::CapabilityGeometry})
    .add(spv::OpMemoryModel, {spv::AddressingModelLogical, spv::MemoryModelGLSL450})
    .addWithString(
      spv::OpEntryPoint, {spv::ExecutionModelGeometry, kMain}, "main", {kInColor, kOutColor})
    .add(spv::OpExecutionMode, {kMain, spv::ExecutionModeTriangles})
    .add(spv::OpExecutionMode, {kMain, spv::ExecutionModeOutputTriangleStrip})
    .add(spv::OpDecorate, {kInColor, spv::DecorationLocation, 0U})
    .add(spv::OpDecorate, {kOutColor, spv::DecorationBuiltIn, spv::BuiltInPosition})
    .add(spv::OpDecorate, {kOutBlend, spv::DecorationLocation, 1U})
    .add(spv::OpDecorate, {kOutBlend, spv::DecorationStream, 1U})
    .add(spv::OpTypeVoid, {kVoid})
    .add(spv::OpTypeFunction, {kFunctionType, kVoid})
    .add(spv::OpTypeInt, {kUint, kScalarSize, 0U})
    .add(spv::OpTypeFloat, {kFloat, kScalarSize})
    .add(spv::OpTypeVector, {kVec4, kFloat, 4U})
    .add(spv::OpConstant, {kUint, kUint0, 0U})
    .add(spv::OpConstant, {kUint, kUint2, 2U})
    .add(spv::OpConstant, {kUint, kUint3, 3U})
    .add(spv::OpTypeArray, {kArray, kVec4, kUint3})
    .add(spv::OpTypePointer, {kPtrInArray, spv::StorageClassInput, kArray})
    .add(spv::OpTypePointer, {kPtrInVec4, spv::StorageClassInput, kVec4})
    .add(spv::OpTypePointer, {kPtrOutVec4, spv::StorageClassOutput, kVec4})
    .add(spv::OpVariable, {kPtrInArray, kInColor, spv::StorageClassInput})
    .add(spv::OpVariable, {kPtrOutVec4, kOutColor, spv::StorageClassOutput})
    .add(spv::OpVariable, {kPtrOutVec4, kOutBlend, spv::StorageClassOutput})
    .add(spv::OpFunction, {kVoid, kMain, spv::FunctionControlMaskNone, kFunctionType})
    .add(spv::OpLabel, {kLabel})
    .add(spv::OpAccessChain, {kPtrInVec4, kChain0, kInColor, kUint0})
    .add(spv::OpAccessChain, {kPtrInVec4, kChain1, kInColor, kUint2})
    .add(spv::OpLoad, {kVec4, kLoad0, kChain0})
    .add(spv::OpLoad, {kVec4, kLoad1, kChain1})
    .add(spv::OpStore, {kOutColor, kLoad1})
    .add(spv::OpReturn, {})
    .add(spv::OpFunctionEnd, {});
  return module.code();
}

auto makeSpecInfo() -> SwvkSpirvShaderCreateInfo {
  SwvkSpirvShaderCreateInfo info;
  info.specDataBuffer = SwvkShaderBinding(VK_SHADER_STAGE_FRAGMENT_BIT, kSpecSet, kSpecBinding);
  return info;
}

/// @returns Pipeline state in which the previous stage writes the locations in @p mask
auto makeLinkage(uint32t mask) -> SwvkShaderLinkage {
  SwvkShaderLinkage result;
  result.prevStageOutputs = SwvkShaderIo::forVertexBindings(mask);
  return result;
}

/// @returns The code of a shader without any changed bindings, one instruction per element
auto patch(SwvkSpirvShader& shader, const SwvkShaderLinkage& linkage) -> dakt::vector<Words> {
  const SwvkShaderBindingMap Bindings;
  return split(shader.getCode(&Bindings, &linkage));
}

void checkMetadata(test::Checker& checker) {
  SwvkSpirvShaderCreateInfo info = makeSpecInfo();
  info.flatShadingInputs         = 1U;
  info.patchVertexCount          = 3U;

  SwvkSpirvShader           fragment(info, makeFragment());
  const SwvkShaderMetadata& metadata = fragment.metadata();

  checker.check(metadata.stage
                  == VK_SHADER_STAGE_FRAGMENT_BIT
                  && metadata.flags
                  == SwvkShaderFlag::kHasSampleRateShading
                  && metadata.flatShadingInputs
                  == 1U
                  && metadata.patchVertexCount
                  == 3U,
                "stage, flags and values from the create info");
  checker.check(metadata.specConstantMask == 2U, "accessed members of the spec data buffer");
  checker.check(metadata.inputs.getVarCount()
                  == 2U
                  && metadata.inputs.computeMask()
                  == 3U
                  && metadata.inputs.getVar(0U).componentCount
                  == 4U
                  && metadata.inputs.getVar(1U).componentCount
                  == 2U,
                "inputs");
  checker.check(metadata.outputs.getVarCount()
                  == 3U
                  && metadata.outputs.getVar(2U).location
                  == 2U
                  && metadata.outputs.getVar(2U).componentCount
                  == 1U,
                "outputs");

  SwvkSpirvShader           geometry({}, makeGeometry());
  const SwvkShaderMetadata& gsMetadata = geometry.metadata();
  checker.check(gsMetadata.stage
                  == VK_SHADER_STAGE_GEOMETRY_BIT
                  && gsMetadata.inputTopology
                  == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
                  && gsMetadata.outputTopology
                  == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
                  && gsMetadata.flags
                  == SwvkShaderFlag::kExportsPosition,
                "topologies of a geometry shader");
  checker.check(gsMetadata.inputs.getVarCount()
                  == 1U
                  && gsMetadata.inputs.getVar(0U).componentCount
                  == 4U
                  && gsMetadata.outputs.getVarCount()
                  == 1U
                  && gsMetadata.outputs.getVar(0U).builtIn
                  == spv::BuiltInPosition,
                "one input per vertex, and only outputs of the first stream");
}

void checkBuiltInShaders(test::Checker& checker) {
  const auto StageOf = [](dakt::span<const uint32t> code) -> VkShaderStageFlagBits {
    return SwvkSpirvShader({}, SpirvCodeBuffer(code)).metadata().stage;
  };

  checker.check(StageOf(shaders::kCursorVert)
                  == VK_SHADER_STAGE_VERTEX_BIT
                  && StageOf(shaders::kPresentFrag)
                  == VK_SHADER_STAGE_FRAGMENT_BIT
                  && StageOf(shaders::kMipgenComp)
                  == VK_SHADER_STAGE_COMPUTE_BIT,
                "stages of built-in shaders");

  SwvkSpirvShader            dummy({}, SpirvCodeBuffer(shaders::kDummyFrag));
  const SwvkShaderBindingMap Bindings;
  const SwvkShaderLinkage    Linkage;
  dummy.compile();
  checker.check(isSame(dummy.getCode(&Bindings, &Linkage), SpirvCodeBuffer(shaders::kDummyFrag)),
                "a shader with nothing to patch");
}

void checkInvalid(test::Checker& checker) {
  const auto ErrorOf = [](SpirvCodeBuffer code) -> dakt::string {
    try {
      const SwvkSpirvShader Shader({}, dakt::move(code));
    } catch (const SwvkError& error) {
      return error.msg();
    }

    return {};
  };

  checker.check(ErrorOf(ModuleWriter(kSpirv10).code()) == "No OpEntryPoint found in SPIR-V shader",
                "module without an entry point");
  checker.check(
    ErrorOf(ModuleWriter(kSpirv10)
              .addWithString(spv::OpEntryPoint, {spv::ExecutionModelKernel, kMain}, "main")
              .code())
      == "Invalid execution model: 6",
    "stage that does not exist in Vulkan");

  // The index of the member is not a constant
  ModuleWriter module(kSpirv10);
  module.addWithString(spv::OpEntryPoint, {spv::ExecutionModelFragment, kMain}, "main")
    .add(spv::OpDecorate, {kSpecData, spv::DecorationDescriptorSet, kSpecSet})
    .add(spv::OpDecorate, {kSpecData, spv::DecorationBinding, kSpecBinding})
    .add(spv::OpTypeInt, {kUint, kScalarSize, 0U})
    .add(spv::OpTypeStruct, {kSpecStruct, kUint, kUint})
    .add(spv::OpTypePointer, {kPtrSpec, spv::StorageClassUniform, kSpecStruct})
    .add(spv::OpVariable, {kPtrSpec, kSpecData, spv::StorageClassUniform})
    .add(spv::OpAccessChain, {kPtrUniformUint, kChain0, kSpecData, kLoad0});
  checker.check(SwvkSpirvShader(makeSpecInfo(), module.code()).metadata().specConstantMask == 0U,
                "a dynamic index into the spec data buffer is only reported");
}

void checkNames(test::Checker& checker) {
  SwvkSpirvShaderCreateInfo info;
  SwvkSpirvShader           fromSource(info, makeFragment());
  SwvkSpirvShader           fromCookie(info, makeGeometry());

  info.debugName = "name";
  SwvkSpirvShader     fromInfo(info, makeFragment());

  dakt::ostringstream stream;
  fromSource.dump(stream);
  const SpirvCodeBuffer Code = makeFragment();

  checker.check(fromInfo.debugName() == "name", "name from the create info");
  checker.check(fromSource.debugName() == "test.frag", "name of the source file");
  checker.check(fromCookie.debugName() == dakt::to_string(fromCookie.getCookie()),
                "shader without a name");
  checker.check(stream.view().size() == Code.size(), "size of a dumped shader");

  dakt::istringstream input(stream.str());
  checker.check(isSame(SpirvCodeBuffer(input), Code), "dumped shader");
}

void checkLayout(test::Checker& checker) {
  constexpr uint32t               kPushSize = 32U;
  constexpr VkShaderStageFlagBits kStage    = VK_SHADER_STAGE_FRAGMENT_BIT;

  SwvkSpirvShaderCreateInfo       info      = makeSpecInfo();
  info.sharedPushData                       = SwvkPushDataBlock(0U, kPushSize, 4U, 0U);
  info.localPushData = SwvkPushDataBlock(kStage, kPushOffset, kPushSize, 4U, 1U);
  // For another stage only
  info.samplerHeap   = SwvkShaderBinding(VK_SHADER_STAGE_VERTEX_BIT, 1U, 0U);

  dakt::array<SwvkBindingInfo, 2U> bindings;
  bindings[0U].binding        = 3U;
  bindings[0U].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  bindings[1U].binding        = 1U;
  bindings[1U].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  info.bindings               = bindings;

  SwvkSpirvShader                 shader(info, makeFragment());
  const SwvkPipelineLayoutBuilder Layout = shader.getLayout();

  checker.check(Layout.getStageMask()
                  == kStage
                  && Layout.getBindings().size()
                  == 2U
                  && Layout.getBindings()[0U].getStageMask()
                  == kStage,
                "bindings");
  checker.check(
    Layout.getSamplerHeapBindingCount()
      == 0U
      && Layout.getSpecDataBindingCount()
      == 1U
      && Layout.getSpecDataBinding(0U).eq(SwvkShaderBinding(kStage, kSpecSet, kSpecBinding)),
    "global bindings for this stage");

  const uint32t SharedIndex = SwvkPushDataBlock::computeIndex(VK_SHADER_STAGE_ALL_GRAPHICS);
  const uint32t LocalIndex  = SwvkPushDataBlock::computeIndex(kStage);
  checker.check(Layout.getPushDataMask()
                  == ((1U << SharedIndex) | (1U << LocalIndex))
                  && Layout.getPushDataBlock(SharedIndex).getStageMask()
                  == VK_SHADER_STAGE_ALL_GRAPHICS
                  && Layout.getPushDataBlock(LocalIndex).getOffset()
                  == kPushOffset
                  && Layout.getPushDataBlock(LocalIndex).getResourceDwordMask()
                  == 1U,
                "push data blocks");

  info.sharedPushData = {};
  info.localPushData  = {};
  checker.check(SwvkSpirvShader(info, makeFragment()).getLayout().getPushDataMask() == 0U,
                "empty push data blocks are left out");
}

void checkBindings(test::Checker& checker) {
  constexpr VkShaderStageFlagBits kStage      = VK_SHADER_STAGE_FRAGMENT_BIT;
  constexpr uint32t               kNewSet     = 1U;
  constexpr uint32t               kNewBinding = 77U;
  constexpr uint32t               kNewOffset  = 128U;

  SwvkSpirvShader                 shader(makeSpecInfo(), makeFragment());
  const SwvkShaderBindingMap      Empty;
  checker.check(isSame(shader.getCode(&Empty, nullptr), makeFragment()),
                "bindings without a mapping stay as they are");

  SwvkShaderBindingMap bindings;
  bindings.addBinding(SwvkShaderBinding(kStage, kSpecSet, kSpecBinding),
                      SwvkShaderBinding(kStage, kNewSet, kNewBinding));
  bindings.addPushData(SwvkPushDataBlock(kStage, kPushOffset, 4U, 4U, 0U), kNewOffset);

  // Everything else is unchanged
  dakt::vector<Words> expected = split(makeFragment());
  dakt::ranges::replace(expected,
                        ins(spv::OpDecorate, {kSpecData, spv::DecorationDescriptorSet, kSpecSet}),
                        ins(spv::OpDecorate, {kSpecData, spv::DecorationDescriptorSet, kNewSet}));
  dakt::ranges::replace(expected,
                        ins(spv::OpDecorate, {kSpecData, spv::DecorationBinding, kSpecBinding}),
                        ins(spv::OpDecorate, {kSpecData, spv::DecorationBinding, kNewBinding}));
  dakt::ranges::replace(
    expected,
    ins(spv::OpMemberDecorate, {kPushStruct, 1U, spv::DecorationOffset, kPushOffset}),
    ins(spv::OpMemberDecorate, {kPushStruct, 1U, spv::DecorationOffset, kNewOffset}));

  checker.check(split(shader.getCode(&bindings, nullptr)) == expected,
                "sets, bindings and push data offsets are mapped");
  checker.check(split(shader.getCode(&bindings, nullptr)) == expected, "the original code is kept");
}

void checkDualSourceBlending(test::Checker& checker) {
  SwvkSpirvShader   shader({}, makeFragment());
  SwvkShaderLinkage linkage = makeLinkage(3U);
  linkage.fsDualSrcBlend    = true;

  const auto Code           = patch(shader, linkage);
  checker.check(has(Code, ins(spv::OpDecorate, {kOutBlend, spv::DecorationLocation, 0U}))
                  && has(Code, ins(spv::OpDecorate, {kOutBlend, spv::DecorationIndex, 1U})),
                "output 1 becomes the second source of output 0");
  checker.check(has(Code, ins(spv::OpDecorate, {kOutColor, spv::DecorationIndex, 0U}))
                  && has(Code, ins(spv::OpDecorate, {kInCoord, spv::DecorationLocation, 1U})),
                "other variables are left alone");
}

void checkSpecConstants(test::Checker& checker) {
  constexpr uint32t kFirstConstant = kFirstFree;

  SwvkSpirvShader   shader(makeSpecInfo(), makeFragment(kSpirv16));
  const auto        Code = patch(shader, makeLinkage(3U));

  checker.check(
    has(Code, ins(spv::OpDecorate, {kFirstConstant, spv::DecorationSpecId, 0U}))
      && has(Code, ins(spv::OpDecorate, {kFirstConstant + 1U, spv::DecorationSpecId, 1U}))
      && has(Code, ins(spv::OpSpecConstant, {kUint, kFirstConstant, 0U}))
      && has(Code, ins(spv::OpSpecConstant, {kUint, kFirstConstant + 1U, 0U})),
    "one constant for each member");
  checker.check(has(Code, ins(spv::OpCopyObject, {kUint, kLoad0, kFirstConstant + 1U})),
                "loads are replaced");
  checker.check(findIns(Code, spv::OpName, {kFirstConstant}).size()
                  == 4U
                  && findIns(Code, spv::OpMemberName).empty(),
                "constants have the names of the members");

  // The types remain
  const bool bGone = dakt::ranges::none_of(Code, [](const Words& words) -> bool {
    const uint32t Op = words.front() & spv::OpCodeMask;
    return Op != spv::OpTypePointer && dakt::ranges::contains(words, kSpecData);
  });
  checker.check(bGone && findIns(Code, spv::OpAccessChain, {kPtrUniformUint}).empty(),
                "nothing refers to the buffer");

  // Without the buffer in the create info
  SwvkSpirvShader plain({}, makeFragment(kSpirv16));
  checker.check(patch(plain, makeLinkage(3U)) == split(makeFragment(kSpirv16)),
                "other buffers are not replaced");
}

void checkUndefinedInputs(test::Checker& checker) {
  // Declared in front of the variable: pointers to the vector and the scalar, then the zeros
  constexpr uint32t kPtrVec   = kFirstFree;
  constexpr uint32t kPtrFloat = kPtrVec + 1U;
  constexpr uint32t kZero     = kPtrFloat + 1U;
  constexpr uint32t kZeroVec  = kZero + 1U;

  SwvkSpirvShader   shader({}, makeFragment());
  const auto        Code     = patch(shader, makeLinkage(1U));

  const auto        Expected = dakt::to_array<Words>({
   ins(spv::OpTypePointer, {kPtrVec, spv::StorageClassPrivate, kVec2}),
   ins(spv::OpTypePointer, {kPtrFloat, spv::StorageClassPrivate, kFloat}),
   ins(spv::OpConstant, {kFloat, kZero, 0U}),
   ins(spv::OpConstantComposite, {kVec2, kZeroVec, kZero, kZero}),
   ins(spv::OpVariable, {kPtrVec, kInCoord, spv::StorageClassPrivate, kZeroVec}),
  });
  checker.check(!dakt::ranges::search(Code, Expected).empty(), "a variable with the value zero");
  checker.check(findIns(Code, spv::OpDecorate, {kInCoord}).empty(), "input decorations are gone");
  checker.check(has(Code, ins(spv::OpAccessChain, {kPtrFloat, kChain1, kInCoord, kUint0})),
                "access chains have the new pointer type");
  checker.check(!dakt::ranges::contains(findIns(Code, spv::OpEntryPoint), kInCoord)
                  && dakt::ranges::contains(findIns(Code, spv::OpEntryPoint), kInColor),
                "private variables are not part of the interface");
  checker.check(has(Code, ins(spv::OpVariable, {kPtrInVec4, kInColor, spv::StorageClassInput})),
                "inputs that are written stay inputs");

  SwvkSpirvShader newer({}, makeFragment(kSpirv16));
  const auto      NewerCode = patch(newer, makeLinkage(1U));
  checker.check(has(NewerCode, Expected.back())
                  && dakt::ranges::contains(findIns(NewerCode, spv::OpEntryPoint), kInCoord),
                "from SPIR-V 1.4 on, the interface has all variables");

  // Only scalars, vectors and arrays of them can be replaced
  ModuleWriter module(kSpirv10);
  module.addWithString(spv::OpEntryPoint, {spv::ExecutionModelFragment, kMain}, "main", {kInColor})
    .add(spv::OpDecorate, {kInColor, spv::DecorationLocation, 0U})
    .add(spv::OpTypeFloat, {kFloat, kScalarSize})
    .add(spv::OpTypeStruct, {kPushStruct, kFloat})
    .add(spv::OpTypePointer, {kPtrInVec4, spv::StorageClassInput, kPushStruct})
    .add(spv::OpVariable, {kPtrInVec4, kInColor, spv::StorageClassInput});
  SwvkSpirvShader block({}, module.code());
  checker.check(patch(block, makeLinkage(0U)) == split(module.code()), "blocks stay as they are");
}

void checkSwizzles(test::Checker& checker) {
  SwvkSpirvShader   shader({}, makeFragment());
  SwvkShaderLinkage linkage = makeLinkage(3U);
  checker.check(patch(shader, linkage) == split(makeFragment()), "identity swizzles");

  linkage.rtSwizzles[0U] = {
   .r = VK_COMPONENT_SWIZZLE_B,
   .g = VK_COMPONENT_SWIZZLE_G,
   .b = VK_COMPONENT_SWIZZLE_R,
   .a = VK_COMPONENT_SWIZZLE_A,
  };
  // Not written by the shader
  linkage.rtSwizzles[3U].r = VK_COMPONENT_SWIZZLE_A;

  constexpr uint32t kLoad  = kFirstFree;
  constexpr uint32t kValue = kLoad + 1U;
  const auto        Swap   = dakt::to_array<Words>({
   ins(spv::OpStore, {kOutDepth, kLoad1}),
   ins(spv::OpLoad, {kVec4, kLoad, kOutColor}),
   ins(spv::OpVectorShuffle, {kVec4, kValue, kLoad, kLoad, 2U, 1U, 0U, 3U}),
   ins(spv::OpStore, {kOutColor, kValue}),
   ins(spv::OpReturn, {}),
  });
  const auto        Code   = patch(shader, linkage);
  checker.check(
    !dakt::ranges::search(Code, Swap).empty() && Code.size() == split(makeFragment()).size() + 3U,
    "components are swapped at the end of the main function");

  // An output with two components that reads the alpha channel, and one with a single component
  linkage.rtSwizzles         = {};
  linkage.rtSwizzles[1U].g   = VK_COMPONENT_SWIZZLE_A;
  linkage.rtSwizzles[2U].r   = VK_COMPONENT_SWIZZLE_G;

  constexpr uint32t kZero0   = kFirstFree;
  constexpr uint32t kBlend   = kZero0 + 1U;
  constexpr uint32t kRed     = kBlend + 1U;
  constexpr uint32t kResult  = kRed + 1U;
  constexpr uint32t kZero1   = kResult + 1U;
  const auto        Missing  = dakt::to_array<Words>({
   ins(spv::OpLoad, {kVec2, kBlend, kOutBlend}),
   ins(spv::OpCompositeExtract, {kFloat, kRed, kBlend, 0U}),
   ins(spv::OpCompositeConstruct, {kVec2, kResult, kRed, kZero0}),
   ins(spv::OpStore, {kOutBlend, kResult}),
   ins(spv::OpStore, {kOutDepth, kZero1}),
   ins(spv::OpReturn, {}),
  });
  const auto        ZeroCode = patch(shader, linkage);
  checker.check(!dakt::ranges::search(ZeroCode, Missing).empty()
                  && has(ZeroCode, ins(spv::OpConstant, {kFloat, kZero0, 0U}))
                  && has(ZeroCode, ins(spv::OpConstant, {kFloat, kZero1, 0U})),
                "components that an output does not have are zero");
}

void checkFlatShading(test::Checker& checker) {
  SwvkSpirvShaderCreateInfo info;
  info.flatShadingInputs    = 3U;

  SwvkShaderLinkage linkage = makeLinkage(3U);
  linkage.fsFlatShading     = true;

  SwvkSpirvShader shader(info, makeFragment());
  const auto      Code = patch(shader, linkage);
  checker.check(has(Code, ins(spv::OpDecorate, {kInCoord, spv::DecorationFlat}))
                  && !has(Code, ins(spv::OpDecorate, {kInCoord, spv::DecorationCentroid})),
                "interpolation decorations are replaced");
  checker.check(has(Code, ins(spv::OpDecorate, {kInColor, spv::DecorationFlat}))
                  && Code.size()
                  == split(makeFragment()).size()
                  + 1U,
                "inputs without a decoration get one");

  SwvkSpirvShader smooth({}, makeFragment());
  checker.check(patch(smooth, linkage) == split(makeFragment()),
                "only the inputs in the create info are changed");
}

void checkInputTopology(test::Checker& checker) {
  constexpr uint32t kNewArray    = kFirstFree;
  constexpr uint32t kLength      = kNewArray + 1U;
  constexpr uint32t kNullVar     = kLength + 1U;
  constexpr uint32t kNullValue   = kNullVar + 1U;
  constexpr uint32t kNullPointer = kNullValue + 1U;

  SwvkSpirvShader   shader({}, makeGeometry());
  SwvkShaderLinkage linkage = makeLinkage(1U);
  linkage.inputTopology     = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;

  const auto Code           = patch(shader, linkage);
  checker.check(
    has(Code, ins(spv::OpExecutionMode, {kMain, spv::ExecutionModeInputPoints}))
      && has(Code, ins(spv::OpExecutionMode, {kMain, spv::ExecutionModeOutputTriangleStrip})),
    "execution mode of the input");
  checker.check(
    has(Code, ins(spv::OpConstant, {kUint, kLength, 1U}))
      && has(Code, ins(spv::OpTypeArray, {kNewArray, kVec4, kLength}))
      && has(Code, ins(spv::OpTypePointer, {kPtrInArray, spv::StorageClassInput, kNewArray})),
    "size of the input arrays");
  checker.check(has(Code, ins(spv::OpLoad, {kVec4, kLoad0, kChain0}))
                  && has(Code, ins(spv::OpLoad, {kVec4, kLoad1, kNullVar}))
                  && findIns(Code, spv::OpAccessChain, {kPtrInVec4, kChain1}).empty(),
                "vertices that do not exist");

  const auto Null = dakt::to_array<Words>({
   ins(spv::OpConstantNull, {kVec4, kNullValue}),
   ins(spv::OpTypePointer, {kNullPointer, spv::StorageClassPrivate, kVec4}),
   ins(spv::OpVariable, {kNullPointer, kNullVar, spv::StorageClassPrivate, kNullValue}),
  });
  checker.check(!dakt::ranges::search(Code, Null).empty()
                  && findIns(Code, spv::OpEntryPoint).back()
                  == kNullVar,
                "null variable");

  linkage.inputTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
  checker.check(patch(shader, linkage) == split(makeGeometry()), "only list topologies are used");
  linkage.inputTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  checker.check(patch(shader, linkage) == split(makeGeometry()), "the topology of the shader");
}

auto run() -> int {
  test::Checker checker;

  checkMetadata(checker);
  checkBuiltInShaders(checker);
  checkInvalid(checker);
  checkNames(checker);
  checkLayout(checker);
  checkBindings(checker);
  checkDualSourceBlending(checker);
  checkSpecConstants(checker);
  checkUndefinedInputs(checker);
  checkSwizzles(checker);
  checkFlatShading(checker);
  checkInputTopology(checker);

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
