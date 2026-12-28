/// @file shader_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks shaders: conversion, where constants and states end up, and the module set
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/shader_converter.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/sm3_tokens.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <spirv/instruction.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <swtor-vk/shader_key.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace ir   = dxbc_spv::ir;
namespace sm3  = dxbc_spv::sm3;
namespace fake = test::fake::pipeline;

using sm3::OpCode;
using sm3::RegisterType;
using sm3::SemanticUsage;
using sm3::test::Bytecode;
using sm3::test::makeDst;
using sm3::test::makeSemantic;
using sm3::test::makeSrc;
using Bytes                   = dakt::vector<uint8t>;

constexpr uint32t kModel3     = 3U;
constexpr uint32t kRelative   = sm3::token::kRelativeAddressing.set(0U, 1U);
constexpr uint32t kVectorSize = 16U;

auto              toBytes(const Bytecode& code) -> Bytes {
  const auto Data = code.reader().getData();
  return {Data.begin(), Data.end()};
}

/// @brief Bytecode with its analysis, key and converter, as the device creates them
class Source {

  public:
    explicit Source(const Bytecode& code, const D3D9ShaderOptions& options = {})
        : m_bytes(toBytes(code))
        , m_analysis(dxbc_spv::util::ByteReader(m_bytes), false)
        , m_options(options) {}

    [[nodiscard]] auto type() const -> D3D9ShaderType {
      return m_analysis.getShaderInfo().getType() == sm3::ShaderType::kPixel
               ? D3D9ShaderType::kPixelShader
               : D3D9ShaderType::kVertexShader;
    }

    [[nodiscard]] auto analysis() const -> const D3D9ShaderAnalysis& { return m_analysis; }

    [[nodiscard]] auto code() const -> dakt::span<const uint8t> {
      return dakt::span(m_bytes).first(m_analysis.getLength());
    }

    [[nodiscard]] auto key() const -> SwvkShaderHash {
      return computeShaderKey(type(), code(), m_options);
    }

    [[nodiscard]] auto converter() const -> Rc<D3D9ShaderConverter> {
      return makeRc<D3D9ShaderConverter>(key(), m_options, code(), m_analysis);
    }

    [[nodiscard]] auto info() const -> D3D9ShaderCreateInfo {
      D3D9ShaderCreateInfo result;
      result.irCreateInfo.options.flags.set(SwvkShaderCompileFlag::kSupports16BitArithmetic,
                                            SwvkShaderCompileFlag::kSupportsSubDwordPushData,
                                            SwvkShaderCompileFlag::kSemanticIo);
      result.irCreateInfo.options.maxUniformBufferSize =
        static_cast<uint32t>(kMaxUniformBufferSize);
      result.irCreateInfo.options.minStorageBufferAlignment = 4U;
      result.irCreateInfo.flatShadingInputs                 = m_analysis.getFlatShadingMask();
      result.shaderOptions                                  = m_options;
      return result;
    }

    [[nodiscard]] auto shader() const -> Rc<SwvkIrShader> {
      return makeRc<SwvkIrShader>(info().irCreateInfo, converter());
    }

  private:
    Bytes              m_bytes;
    D3D9ShaderAnalysis m_analysis;
    D3D9ShaderOptions  m_options;
};

/// @brief A shader after the pass
class Lowered {

  public:
    explicit Lowered(const Source& source) { source.converter()->convertShader(m_builder); }

    [[nodiscard]] auto count(ir::OpCode opCode) const -> usize {
      usize result = 0U;

      for (const ir::Op& op : m_builder) {
        result += op.getOpCode() == opCode ? 1U : 0U;
      }

      return result;
    }

    /// @returns Declaration of the constant buffer at a slot, or an unknown instruction
    [[nodiscard]] auto findCbv(D3D9ConstantBufferIndex index) const -> const ir::Op& {
      for (const ir::Op& op : m_builder) {
        if (op.getOpCode()
            == ir::OpCode::kDclCbv
            && op.getOperand(2U).as<uint32t>()
            == dakt::to_underlying(index)) {
          return op;
        }
      }

      return m_builder.getOp(ir::SsaDef());
    }

    /// @returns IDs of the declared specialization constants
    [[nodiscard]] auto specMask() const -> uint32t {
      uint32t mask = 0U;

      for (const ir::Op& op : m_builder) {
        if (op.getOpCode() == ir::OpCode::kDclSpecConstant) {
          mask |= 1U << op.getOperand(1U).as<uint32t>();
        }
      }

      return mask;
    }

    /// @returns Number of instructions that give something this name
    [[nodiscard]] auto countNames(dakt::string_view name) const -> usize {
      usize result = 0U;

      for (const ir::Op& op : m_builder) {
        if (op.getOpCode() == ir::OpCode::kDebugName) {
          result += op.getLiteralString(1U) == name ? 1U : 0U;
        } else if (op.getOpCode() == ir::OpCode::kDebugMemberName) {
          result += op.getLiteralString(2U) == name ? 1U : 0U;
        }
      }

      return result;
    }

    /// @returns Whether nothing reads a constant or a render state as an input any more
    [[nodiscard]] auto isComplete() const -> bool {
      return dakt::ranges::none_of(m_builder, [this](const ir::Op& op) -> bool {
        if (op.getOpCode() != ir::OpCode::kInputLoad) {
          return false;
        }

        const ir::Op& input = m_builder.getOpForOperand(op, 0U);
        return input.getOpCode()
               == ir::OpCode::kDclInputBuiltIn
               && input.getOperand(1U).as<ir::BuiltIn>()
               >= ir::BuiltIn::kLegacyAlphaTest;
      });
    }

  private:
    ir::Builder m_builder;
};

/// @returns Whether the instructions of a module fill it exactly
auto isCompleteModule(SpirvCodeBuffer code) -> bool {
  constexpr uint32t kHeaderWords = 5U;

  uint32t           words        = kHeaderWords;

  for (const SpirvInstruction Ins : code) {
    words += Ins.length();
  }

  return code.dwords() > kHeaderWords && words == code.dwords();
}

/// @returns The binding of a type and slot, or a default one
auto findBinding(const SwvkPipelineLayoutBuilder& layout, VkDescriptorType type, uint32t slot)
  -> SwvkShaderDescriptor {
  for (const SwvkShaderDescriptor& binding : layout.getBindings()) {
    if (binding.getDescriptorType() == type && binding.getResourceIndex() == slot) {
      return binding;
    }
  }

  return {};
}

auto hasBinding(const SwvkPipelineLayoutBuilder& layout, VkDescriptorType type, uint32t slot)
  -> bool {
  const SwvkShaderDescriptor Binding = findBinding(layout, type, slot);
  return Binding.getDescriptorType() == type && Binding.getStageMask() == layout.getStageMask();
}

auto hasConstants(const SwvkPipelineLayoutBuilder& layout, D3D9ConstantBufferIndex index) -> bool {
  return hasBinding(layout, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, dakt::to_underlying(index));
}

template <typename Proc> auto throwsError(const Proc& proc) -> bool {
  try {
    proc();
  } catch (const SwvkError&) {
    return true;
  }

  return false;
}

/// @brief Starts a vertex shader 3.0 that copies its position
auto beginVertexShader() -> Bytecode {
  Bytecode code(sm3::ShaderType::kVertex, kModel3, 0U);
  code
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kPosition, 0U), makeDst(RegisterType::kOutput, 0U)})
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kTexCoord, 0U), makeDst(RegisterType::kOutput, 1U)})
    .add(OpCode::kMov, {makeDst(RegisterType::kOutput, 0U), makeSrc(RegisterType::kInput, 0U)});
  return code;
}

auto loadConstant(uint32t index, RegisterType dst = RegisterType::kOutput, uint32t dstIndex = 1U)
  -> dakt::array<uint32t, 2> {
  return {makeDst(dst, dstIndex), makeSrc(RegisterType::kConst, index)};
}

/// @brief Vertex shader that reads c7 and c40, i2 as a loop counter, and b3
auto makeStaticVertexShader() -> Bytecode {
  constexpr uint32t kLow  = 7U;
  constexpr uint32t kHigh = 40U;

  const auto        Low   = loadConstant(kLow, RegisterType::kTemp, 0U);
  const uint32t     R0    = makeSrc(RegisterType::kTemp, 0U);

  Bytecode          code  = beginVertexShader();
  code.add(OpCode::kMov, {Low[0U], Low[1U]})
    .add(OpCode::kRep, {makeSrc(RegisterType::kConstInt, 2U)})
    .add(OpCode::kAdd, {Low[0U], R0, makeSrc(RegisterType::kConst, kHigh)})
    .add(OpCode::kEndRep)
    .add(OpCode::kIf, {makeSrc(RegisterType::kConstBool, 3U)})
    .add(OpCode::kMul, {Low[0U], R0, R0})
    .add(OpCode::kEndIf)
    .add(OpCode::kMov, {makeDst(RegisterType::kOutput, 1U), R0})
    .end();
  return code;
}

/// @brief Vertex shader that reads c[a0.x + 5]
auto makeIndexedVertexShader() -> Bytecode {
  constexpr uint32t kBase = 5U;

  Bytecode          code  = beginVertexShader();
  code
    .add(OpCode::kMova,
         {makeDst(RegisterType::kAddr, 0U, sm3::test::ComponentBit::kX),
          makeSrc(RegisterType::kInput, 0U)})
    .add(OpCode::kMov,
         {
          makeDst(RegisterType::kOutput, 1U),
          makeSrc(RegisterType::kConst, kBase) | kRelative,
          makeSrc(RegisterType::kAddr, 0U, dxbc_spv::util::Swizzle(sm3::test::Component::kX)),
         })
    .end();
  return code;
}

/// @brief Pixel shader 3.0 that multiplies a cube texture (s9) by c5
auto makePixelShader() -> Bytecode {
  constexpr uint32t kSampler  = 9U;
  constexpr uint32t kConstant = 5U;

  Bytecode          code(sm3::ShaderType::kPixel, kModel3, 0U);
  code
    .add(OpCode::kDcl,
         {makeSemantic(SemanticUsage::kTexCoord, 0U), makeDst(RegisterType::kInput, 0U)})
    .add(OpCode::kDcl,
         {sm3::test::makeTextureType(sm3::TextureType::kTextureCube),
          makeDst(RegisterType::kSampler, kSampler)})
    .add(OpCode::kTexLd,
         {
          makeDst(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kInput, 0U),
          makeSrc(RegisterType::kSampler, kSampler),
         })
    .add(OpCode::kMul,
         {
          makeDst(RegisterType::kColorOut, 0U),
          makeSrc(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kConst, kConstant),
         })
    .end();
  return code;
}

void checkStaticConstants(test::Checker& checker) {
  constexpr uint32t kVsBools = 1U << 3U;

  const Source      Vs(makeStaticVertexShader());
  const Lowered     Code(Vs);

  checker.check(static_cast<bool>(Vs.analysis()), "the vertex shader is valid");
  checker.check(Code.isComplete(), "no input is left");

  // Two floats, then one integer
  const ir::Type Type = Code.findCbv(D3D9ConstantBufferIndex::kVsStaticConstants).getType();
  checker.check(Type.isStructType()
                  && Type.getStructMemberCount()
                  == 3U
                  && Type.getBaseType(1U)
                  == ir::BasicType(ir::ScalarType::kF32, 4U)
                  && Type.getBaseType(2U)
                  == ir::BasicType(ir::ScalarType::kI32, 4U),
                "only the constants in use are in the buffer");
  checker.check(
    Code.countNames("c7") == 1U && Code.countNames("c40") == 1U && Code.countNames("i2") == 1U,
    "names of the constants");
  checker.check(!Code.findCbv(D3D9ConstantBufferIndex::kVsDynamicConstants), "nothing is indexed");
  checker.check((Code.specMask() & kVsBools) != 0U && Code.countNames("loadBoolConstant") == 1U,
                "booleans come from a specialization constant");

  const auto                      Shader = Vs.shader();
  const SwvkPipelineLayoutBuilder Layout = Shader->getLayout();
  checker.check(hasConstants(Layout, D3D9ConstantBufferIndex::kVsStaticConstants), "slot");
  checker.check(Shader->getShaderMetadata().specConstantMask == (kVsBools | 1U),
                "specialization constants: booleans, and clip planes with point size");
  checker.check(hasConstants(Layout, D3D9ConstantBufferIndex::kVsClipPlanes), "clip planes");
  checker.check(isCompleteModule(Shader->getCode(nullptr, nullptr)), "module");
  checker.check(
    Shader->debugName() == Vs.key().toString() && Shader->debugName().starts_with("vs."), "name");
}

void checkIndexedConstants(test::Checker& checker) {
  // One more than there are, to read zero
  constexpr uint32t kCount = sm3::kMaxFloatConstantsVs + 1U;

  const Source      Vs(makeIndexedVertexShader());
  const Lowered     Code(Vs);

  checker.check(Code.isComplete(), "no input is left");

  const ir::Type Type = Code.findCbv(D3D9ConstantBufferIndex::kVsDynamicConstants).getType();
  checker.check(Type.isArrayType()
                  && Type.getArraySize(0U)
                  == kCount
                  && Type.byteSize()
                  == kCount
                  * kVectorSize,
                "array of all constants");
  checker.check(!Code.findCbv(D3D9ConstantBufferIndex::kVsStaticConstants), "no other constants");
  checker.check(Code.count(ir::OpCode::kUMin) == 1U && Code.countNames("cFSize") == 1U,
                "the index is limited to the number of constants");

  const auto                      Shader = Vs.shader();
  const SwvkPipelineLayoutBuilder Layout = Shader->getLayout();
  checker.check(hasConstants(Layout, D3D9ConstantBufferIndex::kVsDynamicConstants), "slot");

  const auto Local =
    Layout.getPushDataBlock(SwvkPushDataBlock::computeIndex(VK_SHADER_STAGE_VERTEX_BIT));
  checker.check(Local.getStageMask()
                  == VK_SHADER_STAGE_VERTEX_BIT
                  && Local.getOffset()
                  == kMaxSharedPushDataSize,
                "push data of the vertex shader");
  checker.check(isCompleteModule(Shader->getCode(nullptr, nullptr)), "module");
}

void checkPixelShader(test::Checker& checker) {
  constexpr uint32t kSampler = 9U;

  const Source      Ps(makePixelShader());
  const Lowered     Code(Ps);

  checker.check(Code.isComplete(), "no input is left");
  checker.check(Code.findCbv(D3D9ConstantBufferIndex::kPsStaticConstants).getType()
                  == ir::BasicType(ir::ScalarType::kF32, 4U)
                  && Code.countNames("c5")
                  == 1U
                  && Code.countNames("c")
                  == 0U,
                "a single constant gives the buffer its name");

  const auto                      Shader = Ps.shader();
  const SwvkPipelineLayoutBuilder Layout = Shader->getLayout();
  const SwvkShaderDescriptor      Texture =
    findBinding(Layout, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSampler);

  checker.check(hasConstants(Layout, D3D9ConstantBufferIndex::kPsStaticConstants), "constants");
  checker.check(Texture.getViewType() == VK_IMAGE_VIEW_TYPE_CUBE, "texture");
  checker.check(hasBinding(Layout, VK_DESCRIPTOR_TYPE_SAMPLER, kSampler), "sampler");
  checker.check(Layout.getBindings().size() == 3U, "nothing else");
  checker.check(isCompleteModule(Shader->getCode(nullptr, nullptr)), "module");

  // Texture of any type
  const D3D9ShaderOptions Options = {
   .floatEmulation                = D3D9FloatEmulation::kEnabled,
   .forceSamplerTypeSpecConstants = true,
  };
  const auto Dynamic = Source(makePixelShader(), Options).shader();
  checker.check(
    findBinding(Dynamic->getLayout(), VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSampler).getViewType()
      == VK_IMAGE_VIEW_TYPE_MAX_ENUM,
    "option for the texture type");
  checker.check(Lowered(Source(makePixelShader(), Options)).count(ir::OpCode::kFMulLegacy)
                  == 0U
                  && Code.count(ir::OpCode::kFMulLegacy)
                  != 0U,
                "option for multiplication");
}

/// @brief Pixel shader 1.1 with a bump map, which uses fog, alpha test, texture stages and all of
///        the sampler state
void checkRenderStates(test::Checker& checker) {
  Bytecode code(sm3::ShaderType::kPixel, 1U, 1U);
  code.add(OpCode::kTexLd, {makeDst(RegisterType::kTexture, 0U)})
    .add(OpCode::kTexBem,
         {makeDst(RegisterType::kTexture, 1U), makeSrc(RegisterType::kTexture, 0U)})
    .add(OpCode::kMul,
         {
          makeDst(RegisterType::kTemp, 0U),
          makeSrc(RegisterType::kTexture, 1U),
          makeSrc(RegisterType::kInput, 0U),
         })
    .end();

  const Source  Ps(code);
  const Lowered Code(Ps);

  checker.check(Code.isComplete(), "no input is left");

  // All but the one of vertex shaders
  constexpr uint32t kStates = 0b111'0111U;
  checker.check(Code.specMask() == kStates, "specialization constants of a pixel shader");

  for (const dakt::string_view Name : {"alphaCompareOp",
                                       "alphaPrecisionBits",
                                       "fogEnable",
                                       "fogUseZ",
                                       "fogMode",
                                       "samplerProjection",
                                       "samplerType",
                                       "samplerMode",
                                       "samplerDrefScaleBits"}) {
    checker.check(Code.countNames(Name) == 1U, Name);
  }

  constexpr uint32t kStageSize  = 32U;
  constexpr uint32t kStageCount = 8U;
  const ir::Type    Type        = Code.findCbv(D3D9ConstantBufferIndex::kPsShared).getType();
  checker.check(Type.byteSize() == kStageSize * kStageCount, "texture stages");

  const auto                      Shader = Ps.shader();
  const SwvkPipelineLayoutBuilder Layout = Shader->getLayout();
  checker.check(hasConstants(Layout, D3D9ConstantBufferIndex::kPsShared), "slot of the stages");

  const SwvkPushDataBlock Shared = Layout.getPushDataBlock(0U);
  checker.check(Shared.getStageMask() == VK_SHADER_STAGE_ALL_GRAPHICS && Shared.getOffset() == 0U,
                "push data that both stages share");

  const uint32t FlatShading = Shader->getShaderMetadata().flatShadingInputs;
  checker.check(
    FlatShading == Ps.analysis().getFlatShadingMask() && dakt::has_single_bit(FlatShading),
    "flat shading of the color");
  checker.check(isCompleteModule(Shader->getCode(nullptr, nullptr)), "module");
}

void checkVertexTexture(test::Checker& checker) {
  Bytecode code = beginVertexShader();
  code
    .add(OpCode::kDcl,
         {sm3::test::makeTextureType(sm3::TextureType::kTexture2D),
          makeDst(RegisterType::kSampler, 2U)})
    .add(OpCode::kTexLdl,
         {
          makeDst(RegisterType::kOutput, 1U),
          makeSrc(RegisterType::kInput, 0U),
          makeSrc(RegisterType::kSampler, 2U),
         })
    .end();

  const auto     Shader = Source(code).shader();
  constexpr auto kSlot  = computeTextureBinding(D3D9ShaderType::kVertexShader, 2U);

  checker.check(hasBinding(Shader->getLayout(), VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSlot)
                  && hasBinding(Shader->getLayout(), VK_DESCRIPTOR_TYPE_SAMPLER, kSlot),
                "vertex textures have slots after those of the pixel shader");
}

void checkInvalidShaders(test::Checker& checker) {
  const auto Convert = [](const Bytecode& code) -> bool {
    const Source Shader(code);
    return Shader.analysis() && !throwsError([&Shader]() -> void { const Lowered Code(Shader); });
  };

  checker.check(Convert(makeIndexedVertexShader()), "a valid shader");

  // Only vertex shaders have an address register
  Bytecode indexed(sm3::ShaderType::kPixel, kModel3, 0U);
  indexed
    .add(OpCode::kMov,
         {
          makeDst(RegisterType::kColorOut, 0U),
          makeSrc(RegisterType::kConst, 0U) | kRelative,
          makeSrc(RegisterType::kLoop, 0U, dxbc_spv::util::Swizzle(sm3::test::Component::kX)),
         })
    .end();
  checker.check(!Convert(indexed), "pixel shader with indexed constants");

  constexpr uint32t kTooMany = ir::Type::kMaxStructMembers + 1U;
  Bytecode          large    = beginVertexShader();
  large.add(OpCode::kMov, {makeDst(RegisterType::kTemp, 0U), makeSrc(RegisterType::kInput, 0U)});

  for (uint32t i = 0U; i < kTooMany; i++) {
    large.add(OpCode::kAdd,
              {
               makeDst(RegisterType::kTemp, 0U),
               makeSrc(RegisterType::kTemp, 0U),
               makeSrc(RegisterType::kConst, i),
              });
  }

  large.end();
  checker.check(!Convert(large), "more constants than there are");

  // The analysis does not look at control flow
  Bytecode broken(sm3::ShaderType::kPixel, kModel3, 0U);
  broken.add(OpCode::kElse).end();
  checker.check(static_cast<bool>(Source(broken).analysis()) && !Convert(broken),
                "error in the bytecode");
}

void checkConverter(test::Checker& checker) {
  constexpr uint32t             kIndex     = 3U;
  constexpr uint32t             kVsTexture = kFirstVsSamplerSlot + kIndex;

  const Source                  Ps(makePixelShader());
  const Rc<D3D9ShaderConverter> Converter = Ps.converter();
  const auto Find = [&Converter](ir::ShaderStage stage, ir::ScalarType type) -> uint32t {
    return Converter->determineResourceIndex(stage, type, 0U, kIndex);
  };

  checker.check(Find(ir::ShaderStage::kPixel, ir::ScalarType::kCbv)
                  == kIndex
                  && Find(ir::ShaderStage::kVertex, ir::ScalarType::kCbv)
                  == kIndex,
                "slots of constant buffers");
  checker.check(Find(ir::ShaderStage::kPixel, ir::ScalarType::kSrv)
                  == kIndex
                  && Find(ir::ShaderStage::kPixel, ir::ScalarType::kSampler)
                  == kIndex
                  && Find(ir::ShaderStage::kVertex, ir::ScalarType::kSrv)
                  == kVsTexture
                  && Find(ir::ShaderStage::kVertex, ir::ScalarType::kSampler)
                  == kVsTexture,
                "slots of textures");
  checker.check(Find(ir::ShaderStage::kPixel, ir::ScalarType::kUav) == ~0U, "no other resources");
  checker.check(Converter->getDebugName() == Ps.key().toString(), "name");

  namespace fs            = dakt::filesystem;

  const fs::path Folder   = fs::temp_directory_path();
  const fs::path FileName = Folder / (Ps.key().toString() + ".sm3_dxbc");
  Converter->dumpSource(Folder.string());

  {
    dakt::ifstream     file(FileName, dakt::ios_base::binary);
    const dakt::string Contents{dakt::istreambuf_iterator<char>(file),
                                dakt::istreambuf_iterator<char>()};
    checker.check(dakt::ranges::equal(dakt::as_bytes(dakt::span(Contents)),
                                      dakt::as_bytes(dakt::span(Ps.code()))),
                  "dump");
  }

  fs::remove(FileName);
}

void checkKeys(test::Checker& checker) {
  const auto IsEqual = [](const SwvkShaderHash& a, const SwvkShaderHash& b) -> bool {
    return a.eq(b) && a.toString() == b.toString();
  };

  const Source         Ps(makePixelShader());
  const SwvkShaderHash Key = Ps.key();

  checker.check(Key.stage() == VK_SHADER_STAGE_FRAGMENT_BIT, "stage of a key");
  checker.check(IsEqual(Key, Source(makePixelShader()).key()), "same shader");
  checker.check(!IsEqual(Key, computeShaderKey(D3D9ShaderType::kVertexShader, Ps.code(), {})),
                "other stage");
  checker.check(!IsEqual(Key, Source(makeIndexedVertexShader()).key()), "other shader");

  const D3D9ShaderOptions Fast  = {.floatEmulation = D3D9FloatEmulation::kEnabled};
  const D3D9ShaderOptions Force = {.forceSamplerTypeSpecConstants = true};
  checker.check(!IsEqual(Key, Source(makePixelShader(), Fast).key())
                  && !IsEqual(Key, Source(makePixelShader(), Force).key()),
                "other options");
}

void checkModuleSet(test::Checker& checker) {
  const Rc<SwvkDevice> Device = fake::makeDevice();
  D3D9ShaderModuleSet  modules;

  const auto           Get = [&modules, &Device](const Source& source) -> D3D9CommonShader {
    return modules.getShaderModule(
      *Device, source.key(), source.analysis(), source.info(), source.code());
  };

  const Source           Vs(makeStaticVertexShader());
  const Source           Ps(makePixelShader());
  const D3D9CommonShader Vertex = Get(Vs);
  const D3D9CommonShader Pixel  = Get(Ps);

  checker.check(Vertex.getShader() != nullptr && Vertex.getShader() != Pixel.getShader(),
                "a module for each shader");
  checker.check(Get(Vs).getShader()
                  == Vertex.getShader()
                  && Get(Source(makePixelShader())).getShader()
                  == Pixel.getShader(),
                "one module for the same bytecode");
  checker.check(Get(Source(makePixelShader(), {.forceSamplerTypeSpecConstants = true})).getShader()
                  != Pixel.getShader(),
                "another module for other options");

  checker.check(Vertex.getName() == Vs.key().toString(), "name");
  checker.check(Vertex.getShader()->metadata().stage == VK_SHADER_STAGE_VERTEX_BIT, "stage");
  checker.check(Vertex.getInputSignature().size()
                  == 1U
                  && Vertex.getConstantLayout()
                  == Vs.analysis().getConstantLayout()
                  && Vertex.getConstantsInfo().boolMask
                  == 1U
                  << 3U
                  && Vertex.getImmediateConstants().floatCount
                  == 0U
                  && Vertex.getInfo().getType()
                  == sm3::ShaderType::kVertex,
                "results of the analysis");

  constexpr uint32t kSamplerMask = 1U << 9U;
  checker.check(
    Pixel.getShaderMask().samplerMask == kSamplerMask && Pixel.getShaderMask().rtMask == 1U,
    "samplers and render targets");
}

auto run() -> int {
  test::Checker checker;

  // Keeps devices away from the shader cache of the user
  ::SetEnvironmentVariableA("SWVK_SHADER_CACHE", "0");
  fake::install();

  checkStaticConstants(checker);
  checkIndexedConstants(checker);
  checkPixelShader(checker);
  checkRenderStates(checker);
  checkVertexTexture(checker);
  checkInvalidShaders(checker);
  checkConverter(checker);
  checkKeys(checker);
  checkModuleSet(checker);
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
