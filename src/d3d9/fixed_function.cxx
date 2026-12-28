/// @file fixed_function.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shaders that stand in for the fixed-function pipeline
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <span>
#include <utility>

#include <d3d9/caps.hxx>
#include <d3d9/fixed_function.hxx>
#include <d3d9/include.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/shaders/fixed_function_frag.hxx>
#include <d3d9/shaders/fixed_function_sample_frag.hxx>
#include <d3d9/shaders/fixed_function_vert.hxx>
#include <d3d9/spec_data.hxx>
#include <dxbc-spirv/sm3/io_map.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_spirv.hxx>
#include <util/small_vector.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

// Descriptor sets, as numbered in fixed_function_common.glsl
constexpr uint32t kSamplerSet        = 0U;
constexpr uint32t kSrvSet            = 1U;
constexpr uint32t kCbvSet            = 2U;
constexpr uint32t kSpecDataSet       = 3U;

constexpr uint32t kPushDataAlignment = 4U;
/// Offset of the push data of one stage in the shaders, after the shared block
constexpr auto kLocalPushDataOffset  = uint32t{kMaxSharedPushDataSize};

constexpr SwvkPushDataBlock
  kSharedPushData(0U, uint32t{sizeof(D3D9SharedPushData)}, kPushDataAlignment, 0U);

/// @returns Offset of a 16-bit sampler index in the push data of the pixel shader. The indices
///          come directly after the data that the frontend sets.
constexpr auto getPushSamplerOffset(uint32t sampler) noexcept -> uint32t {
  return kLocalPushDataOffset
         + uint32t{sizeof(D3D9FfpsPushData)}
         + (uint32t{sizeof(uint16t)} * sampler);
}

constexpr auto makeConstantBuffer(D3D9ConstantBufferIndex index,
                                  VkDescriptorType        type,
                                  VkAccessFlags           access) noexcept -> SwvkBindingInfo {
  SwvkBindingInfo result;
  result.set            = kCbvSet;
  result.binding        = dakt::to_underlying(index);
  result.resourceIndex  = dakt::to_underlying(index);
  result.descriptorType = type;
  result.access         = access;
  result.flags.set(SwvkDescriptorFlag::kUniformBuffer);
  return result;
}

/// @returns Mask with the location of a color input
constexpr auto getColorLocationMask(uint32t index) noexcept -> uint32t {
  const auto Location = dxbc_spv::sm3::IoMap::findFixedFunctionLocation(
    {.usage = dxbc_spv::sm3::SemanticUsage::kColor, .index = index});
  return Location ? 1U << *Location : 0U;
}

auto createVertexShader() -> Rc<SwvkShader> {
  constexpr dakt::array kBindings = {
   makeConstantBuffer(D3D9ConstantBufferIndex::kVsFixedFunction,
                      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                      VK_ACCESS_UNIFORM_READ_BIT),
   makeConstantBuffer(D3D9ConstantBufferIndex::kVsVertexBlendData,
                      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                      VK_ACCESS_SHADER_READ_BIT),
   makeConstantBuffer(D3D9ConstantBufferIndex::kVsClipPlanes,
                      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                      VK_ACCESS_UNIFORM_READ_BIT),
  };

  SwvkSpirvShaderCreateInfo info;
  info.bindings       = kBindings;
  info.sharedPushData = kSharedPushData;
  info.localPushData =
    SwvkPushDataBlock(VK_SHADER_STAGE_VERTEX_BIT,
                      kLocalPushDataOffset,
                      D3D9FfvsPushData::kOffset + uint32t{sizeof(D3D9FfvsPushData)},
                      kPushDataAlignment,
                      0U);
  info.specDataBuffer = SwvkShaderBinding(VK_SHADER_STAGE_VERTEX_BIT, kSpecDataSet, 0U);
  info.debugName      = "FF VS";

  return makeRc<SwvkSpirvShader>(info, SpirvCodeBuffer(shaders::kD3d9FixedFunctionVert));
}

auto createPixelShader(bool sampleRateShading) -> Rc<SwvkShader> {
  constexpr usize                             kBindingCount = 2U + caps::kTextureStageCount;

  SmallVector<SwvkBindingInfo, kBindingCount> bindings;
  bindings.push_back(makeConstantBuffer(D3D9ConstantBufferIndex::kPsShared,
                                        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                        VK_ACCESS_SHADER_READ_BIT));

  constexpr uint32t kFirstTexture = computeTextureBinding(D3D9ShaderType::kPixelShader, 0U);

  SwvkBindingInfo&  textures      = bindings.emplace_back();
  textures.set                    = kSrvSet;
  textures.binding                = kFirstTexture;
  textures.resourceIndex          = kFirstTexture;
  textures.descriptorType         = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  textures.access                 = VK_ACCESS_SHADER_READ_BIT;
  textures.descriptorCount        = caps::kTextureStageCount;

  for (uint32t i = 0U; i < caps::kTextureStageCount; i++) {
    SwvkBindingInfo& sampler = bindings.emplace_back();
    sampler.resourceIndex    = computeTextureBinding(D3D9ShaderType::kPixelShader, i);
    sampler.descriptorType   = VK_DESCRIPTOR_TYPE_SAMPLER;
    sampler.blockOffset      = getPushSamplerOffset(i);
    sampler.flags.set(SwvkDescriptorFlag::kPushData);
  }

  // Two sampler indices share a dword
  constexpr uint32t kSamplerDwords = (caps::kTextureStageCount + 1U) / 2U;
  constexpr uint32t kFirstSamplerDword =
    (getPushSamplerOffset(0U) - kLocalPushDataOffset) / uint32t{sizeof(uint32t)};
  constexpr uint32t         kSamplerDwordMask = ((1U << kSamplerDwords) - 1U) << kFirstSamplerDword;

  SwvkSpirvShaderCreateInfo info;
  info.bindings          = {bindings.data(), bindings.size()};
  info.flatShadingInputs = getColorLocationMask(0U) | getColorLocationMask(1U);
  info.sharedPushData    = kSharedPushData;
  info.localPushData =
    SwvkPushDataBlock(VK_SHADER_STAGE_FRAGMENT_BIT,
                      kLocalPushDataOffset,
                      getPushSamplerOffset(caps::kTextureStageCount) - kLocalPushDataOffset,
                      kPushDataAlignment,
                      kSamplerDwordMask);
  info.samplerHeap    = SwvkShaderBinding(VK_SHADER_STAGE_FRAGMENT_BIT, kSamplerSet, 0U);
  info.specDataBuffer = SwvkShaderBinding(VK_SHADER_STAGE_FRAGMENT_BIT, kSpecDataSet, 0U);
  info.debugName      = "FF FS";

  const dakt::span<const uint32t> Code =
    sampleRateShading ? dakt::span<const uint32t>(shaders::kD3d9FixedFunctionSampleFrag)
                      : dakt::span<const uint32t>(shaders::kD3d9FixedFunctionFrag);

  return makeRc<SwvkSpirvShader>(info, SpirvCodeBuffer(Code));
}

} // namespace

D3D9FfShaderModuleSet::D3D9FfShaderModuleSet(bool sampleRateShading)
    : m_vs(createVertexShader())
    , m_ps(createPixelShader(sampleRateShading)) {
}

DAKTLIB_END_NAMESPACE_SWVK
