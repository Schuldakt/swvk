/// @file shader_resource_mapping.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resource indices that the shaders and the device agree on
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_SHADER_RESOURCE_MAPPING_HXX
#define SWVK_D3D9_SHADER_RESOURCE_MAPPING_HXX

#include <core/config>

#include <d3d9/include.hxx>
#include <d3d9/util.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Constant buffers of the shaders
///
/// The values are binding slots, and the fixed-function shaders in GLSL contain them as numbers.
enum class D3D9ConstantBufferIndex : uint8t {
  kVsClipPlanes       = 0,
  kVsFixedFunction    = 1,
  kVsVertexBlendData  = 2,
  kVsStaticConstants  = 3,
  kVsDynamicConstants = 4,
  kPsShared           = 5,
  kPsStaticConstants  = 6,
};

/// @brief Number of values of @ref D3D9ConstantBufferIndex
inline constexpr uint32t kD3D9ConstantBufferCount = 7U;

/// @brief A texture slot of the backend
struct D3D9TextureSlot {
    VkShaderStageFlagBits stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    uint32t               index = 0U;
};

/// @brief Computes the binding slot for a texture and its sampler
/// @param shaderType Shader that uses the texture
/// @param index Index of the sampler register
[[nodiscard]] constexpr auto computeTextureBinding(D3D9ShaderType shaderType,
                                                   uint32t        index) noexcept -> uint32t {
  return shaderType == D3D9ShaderType::kVertexShader ? kFirstVsSamplerSlot + index : index;
}

/// @brief Queries where a texture is bound
/// @param sampler Sampler index (according to our internal way of storing samplers). It is the
///                same as the binding slot, see @ref computeTextureBinding.
[[nodiscard]] constexpr auto getTextureSlot(uint32t sampler) noexcept -> D3D9TextureSlot {
  return {
   .stage = isVsSampler(sampler) ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT,
   .index = sampler,
  };
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_SHADER_RESOURCE_MAPPING_HXX
