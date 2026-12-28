/// @file fixed_function_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the shaders of the fixed-function pipeline and their interface
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <span>
#include <string_view>

#include <d3d9/caps.hxx>
#include <d3d9/fixed_function.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/util.hxx>
#include <dxbc-spirv/sm3/io_map.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/include.hxx>
#include <support/check.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using dxbc_spv::sm3::SemanticUsage;

/// Offset of the push data of a stage in the shaders
constexpr uint32t kLocalOffset  = 32U;
/// Offset of the first sampler index, after the texture factor
constexpr uint32t kSamplerStart = 36U;

/// @returns The only descriptor of a shader with the given type and index
auto findBinding(SwvkShader& shader, VkDescriptorType type, uint32t index)
  -> const SwvkShaderDescriptor* {
  // The layout is a copy, so keep what the result points to
  static SwvkPipelineLayoutBuilder layout;
  layout              = shader.getLayout();

  const auto Bindings = layout.getBindings();
  const auto Iter =
    dakt::ranges::find_if(Bindings, [type, index](const SwvkShaderDescriptor& binding) -> bool {
      return binding.getDescriptorType() == type && binding.getResourceIndex() == index;
    });

  return Iter != Bindings.end() ? &*Iter : nullptr;
}

/// @returns Whether a shader has the given push data after the block that all stages share
auto hasPushData(const SwvkPipelineLayoutBuilder& layout,
                 VkShaderStageFlagBits            stage,
                 uint32t                          size,
                 uint64t                          resourceMask) -> bool {
  for (uint32t i = 0U; i < SwvkPushDataBlock::kMaxBlockCount; i++) {
    const SwvkPushDataBlock Block = layout.getPushDataBlock(i);

    if (Block.getStageMask() == static_cast<VkShaderStageFlags>(stage)) {
      return Block.getOffset()
             == kLocalOffset
             && Block.getSize()
             == size
             && Block.getResourceDwordMask()
             == resourceMask;
    }
  }

  return false;
}

void checkVertexShader(test::Checker& checker, const D3D9FfShaderModuleSet& modules) {
  constexpr uint32t               kSize  = 20U;

  SwvkShader&                     shader = *modules.getShader(D3D9ShaderType::kVertexShader);
  const SwvkShaderMetadata        Data   = shader.getShaderMetadata();
  const SwvkPipelineLayoutBuilder Layout = shader.getLayout();
  const uint32t                   Inputs = kFixedFunctionInputSignature.size();

  checker.check(Data.stage == VK_SHADER_STAGE_VERTEX_BIT && shader.debugName() == "FF VS",
                "vertex shader");
  checker.check(Data.inputs.getVarCount() == Inputs, "every input has a semantic");
  checker.check(Layout.getBindings().size() == 3U, "vertex shader buffers");

  const auto Buffer = [&shader](D3D9ConstantBufferIndex index, VkDescriptorType type) -> bool {
    const SwvkShaderDescriptor* pBinding = findBinding(shader, type, static_cast<uint32t>(index));
    return pBinding != nullptr && pBinding->isUniformBuffer();
  };
  checker.check(
    Buffer(D3D9ConstantBufferIndex::kVsClipPlanes, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
      && Buffer(D3D9ConstantBufferIndex::kVsFixedFunction, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
      && Buffer(D3D9ConstantBufferIndex::kVsVertexBlendData, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
    "clip planes, fixed-function data and blend matrices");

  checker.check(hasPushData(Layout, VK_SHADER_STAGE_VERTEX_BIT, kSize, 0U),
                "push data of the vertex shader");
}

void checkPixelShader(test::Checker& checker, const D3D9FfShaderModuleSet& modules) {
  constexpr uint32t kSize                      = 20U;
  // Four dwords with two samplers each, after the texture factor
  constexpr uint32t               kSamplerMask = 0b11110U;
  constexpr uint32t               kBindings    = 2U + caps::kTextureStageCount;

  SwvkShader&                     shader       = *modules.getShader(D3D9ShaderType::kPixelShader);
  const SwvkShaderMetadata        Data         = shader.getShaderMetadata();
  const SwvkPipelineLayoutBuilder Layout       = shader.getLayout();

  checker.check(Data.stage == VK_SHADER_STAGE_FRAGMENT_BIT && shader.debugName() == "FF FS",
                "pixel shader");
  uint32t inputs = 0U;

  for (uint32t i = 0U; i < Data.inputs.getVarCount(); i++) {
    inputs += Data.inputs.getVar(i).builtIn == spv::BuiltInMax ? 1U : 0U;
  }

  checker.check(inputs == dxbc_spv::sm3::IoMap::getFixedFunctionLocationCount(),
                "one input per reserved location");
  checker.check(Data.outputs.getVarCount() == 1U, "one render target");

  uint32t flatShading = 0U;

  for (const uint32t Index : {0U, 1U}) {
    flatShading |= 1U << dxbc_spv::sm3::IoMap::findFixedFunctionLocation(
                           {.usage = SemanticUsage::kColor, .index = Index})
                           .value_or(0U);
  }

  checker.check(Data.flatShadingInputs == flatShading, "flat shading applies to the colors");
  checker.check(Layout.getBindings().size() == kBindings, "bindings of the pixel shader");

  const SwvkShaderDescriptor* pTextures = findBinding(shader, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 0U);
  checker.check(pTextures != nullptr && pTextures->getDescriptorCount() == caps::kTextureStageCount,
                "one array with all textures");

  for (uint32t i = 0U; i < caps::kTextureStageCount; i++) {
    const SwvkShaderDescriptor* pSampler = findBinding(shader, VK_DESCRIPTOR_TYPE_SAMPLER, i);
    checker.check(pSampler
                    != nullptr
                    && !pSampler->usesDescriptor()
                    && pSampler->getBlockOffset()
                    == kSamplerStart
                    + (2U * i),
                  "sampler index in the push data");
  }

  checker.check(hasPushData(Layout, VK_SHADER_STAGE_FRAGMENT_BIT, kSize, kSamplerMask),
                "push data of the pixel shader");
}

void checkSampleRateShading(test::Checker& checker) {
  const auto IsPerSample = [](const D3D9FfShaderModuleSet& modules) -> bool {
    return modules.getShader(D3D9ShaderType::kPixelShader)
      ->getShaderMetadata()
      .flags.test(SwvkShaderFlag::kHasSampleRateShading);
  };

  checker.check(!IsPerSample(D3D9FfShaderModuleSet(false))
                  && IsPerSample(D3D9FfShaderModuleSet(true)),
                "sample rate shading is another shader");
}

void checkInputSignature(test::Checker& checker) {
  constexpr uint32t kInputs       = 18U;

  // The locations in fixed_function.vert
  constexpr uint32t kColor0       = 12U;
  constexpr uint32t kColor1       = 13U;
  constexpr uint32t kFog          = 14U;
  constexpr uint32t kPointSize    = 15U;
  constexpr uint32t kBlendWeight  = 16U;
  constexpr uint32t kBlendIndices = 17U;
  constexpr uint32t kTexCoord0    = 4U;
  constexpr uint32t kTexCoords    = 8U;

  const auto        Location      = [](SemanticUsage usage, uint32t index) -> uint32t {
    return kFixedFunctionInputSignature.find({.usage = usage, .index = index}).value_or(~0U);
  };

  checker.check(kFixedFunctionInputSignature.size() == kInputs, "number of inputs");
  checker.check(Location(SemanticUsage::kPosition, 0U)
                  == 0U
                  && Location(SemanticUsage::kNormal, 0U)
                  == 1U
                  && Location(SemanticUsage::kPosition, 1U)
                  == 2U
                  && Location(SemanticUsage::kNormal, 1U)
                  == 3U,
                "positions and normals, with the ones for tweening");

  for (uint32t i = 0U; i < kTexCoords; i++) {
    checker.check(Location(SemanticUsage::kTexCoord, i) == kTexCoord0 + i, "texture coordinates");
  }

  checker.check(Location(SemanticUsage::kColor, 0U)
                  == kColor0
                  && Location(SemanticUsage::kColor, 1U)
                  == kColor1
                  && Location(SemanticUsage::kFog, 0U)
                  == kFog
                  && Location(SemanticUsage::kPointSize, 0U)
                  == kPointSize
                  && Location(SemanticUsage::kBlendWeight, 0U)
                  == kBlendWeight
                  && Location(SemanticUsage::kBlendIndices, 0U)
                  == kBlendIndices,
                "other inputs");
}

void checkResourceMapping(test::Checker& checker) {
  checker.check(static_cast<uint32t>(D3D9ConstantBufferIndex::kPsStaticConstants)
                  + 1U
                  == kD3D9ConstantBufferCount,
                "number of constant buffers");

  for (uint32t i = 0U; i < caps::kMaxTexturesPs; i++) {
    const uint32t Binding = computeTextureBinding(D3D9ShaderType::kPixelShader, i);
    checker.check(Binding
                    == i
                    && getTextureSlot(Binding).stage
                    == VK_SHADER_STAGE_FRAGMENT_BIT
                    && getTextureSlot(Binding).index
                    == i,
                  "texture of a pixel shader");
  }

  for (uint32t i = 0U; i < caps::kMaxTexturesVs; i++) {
    const uint32t Binding = computeTextureBinding(D3D9ShaderType::kVertexShader, i);
    checker.check(Binding
                    == remapSamplerState(D3DVERTEXTEXTURESAMPLER0 + i)
                    && getTextureSlot(Binding).stage
                    == VK_SHADER_STAGE_VERTEX_BIT
                    && getTextureSlot(Binding).index
                    == Binding,
                  "texture of a vertex shader");
  }
}

auto run() -> int {
  test::Checker               checker;

  const D3D9FfShaderModuleSet Modules(false);

  checkVertexShader(checker, Modules);
  checkPixelShader(checker, Modules);
  checkSampleRateShading(checker);
  checkInputSignature(checker);
  checkResourceMapping(checker);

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
