/// @file fixed_function.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shaders that stand in for the fixed-function pipeline
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_FIXED_FUNCTION_HXX
#define SWVK_D3D9_FIXED_FUNCTION_HXX

#include <core/config>
#include <core/flags>

#include <d3d9/include.hxx>
#include <d3d9/shader_analysis.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/shader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief How the vertex shader blends vertices. The values are part of its constant data.
enum class D3D9FfVertexBlendMode : uint8t {
  kDisabled = 0,
  kNormal   = 1,
  kTween    = 2,
};

/// @brief What the operations of a texture stage read
enum class D3D9TextureStageStateFlag : uint8t {
  kUsesTexture = 1U << 0U,
  kUsesCurrent = 1U << 1U,
  kUsesTemp    = 1U << 2U,
};

using D3D9TextureStageStateFlags    = dakt::Flags<D3D9TextureStageStateFlag>;

/// @brief Position of the @c D3DTSS_TCI_* flags in the value of @c D3DTSS_TEXCOORDINDEX
inline constexpr uint32t kTciOffset = 16U;
/// @brief Mask of the @c D3DTSS_TCI_* flags in the value of @c D3DTSS_TEXCOORDINDEX
inline constexpr uint32t kTciMask   = 0b111U << kTciOffset;

/// @brief Inputs of the fixed-function vertex shader, in the order of their locations
inline constexpr D3D9InputSignature kFixedFunctionInputSignature = []() -> D3D9InputSignature {
  using enum dxbc_spv::sm3::SemanticUsage;

  constexpr uint32t  kTexCoordCount = 8U;

  D3D9InputSignature result;
  result.add({.usage = kPosition, .index = 0U});
  result.add({.usage = kNormal, .index = 0U});
  result.add({.usage = kPosition, .index = 1U});
  result.add({.usage = kNormal, .index = 1U});

  for (uint32t i = 0U; i < kTexCoordCount; i++) {
    result.add({.usage = kTexCoord, .index = i});
  }

  result.add({.usage = kColor, .index = 0U});
  result.add({.usage = kColor, .index = 1U});
  result.add({.usage = kFog, .index = 0U});
  result.add({.usage = kPointSize, .index = 0U});
  result.add({.usage = kBlendWeight, .index = 0U});
  result.add({.usage = kBlendIndices, .index = 0U});
  return result;
}();

/// @brief The two shaders of the fixed-function pipeline
///
/// The state is passed in specialization constants and buffers, so there is only one shader per
/// stage.
class D3D9FfShaderModuleSet {

  public:
    /// @param sampleRateShading Whether the pixel shader runs for every sample, see
    ///                          @c D3D9Options::forceSampleRateShading
    explicit D3D9FfShaderModuleSet(bool sampleRateShading);

    [[nodiscard]] auto getShader(D3D9ShaderType stage) const noexcept -> const Rc<SwvkShader>& {
      return stage == D3D9ShaderType::kVertexShader ? m_vs : m_ps;
    }

  private:
    Rc<SwvkShader> m_vs;
    Rc<SwvkShader> m_ps;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_FIXED_FUNCTION_HXX
