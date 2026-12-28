/// @file caps.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Limits of the Direct3D 9 implementation
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_CAPS_HXX
#define SWVK_D3D9_CAPS_HXX

#include <core/config>

#include <d3d9/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace caps {

inline constexpr uint32t kMaxClipPlanes                = 6U;
inline constexpr uint32t kMaxSamplers                  = 16U;
inline constexpr uint32t kMaxStreams                   = 16U;
inline constexpr uint32t kMaxSimultaneousTextures      = 8U;
inline constexpr uint32t kMaxTextureBlendStages        = kMaxSimultaneousTextures;
inline constexpr uint32t kMaxSimultaneousRenderTargets = D3D_MAX_SIMULTANEOUS_RENDERTARGETS;

inline constexpr uint32t kMaxFloatConstantsVs          = 256U;
inline constexpr uint32t kMaxSm1FloatConstantsPs       = 8U;
inline constexpr uint32t kMaxSm2FloatConstantsPs       = 32U;
inline constexpr uint32t kMaxSm3FloatConstantsPs       = 224U;
inline constexpr uint32t kMaxOtherConstants            = 16U;
inline constexpr uint32t kMaxFloatConstantsSoftware    = 8'192U;
inline constexpr uint32t kMaxOtherConstantsSoftware    = 2'048U;

inline constexpr uint32t kInputRegisterCount           = 16U;

inline constexpr uint32t kMaxTextureDimension          = 16'384U;
inline constexpr uint32t kMaxVolumeExtent              = 8'192U;
inline constexpr uint32t kMaxMipLevels                 = 15U;
/// The mip levels of the six faces of a cube texture
inline constexpr uint32t kMaxSubresources              = kMaxMipLevels * 6U;

inline constexpr uint32t kMaxPrimitiveCount            = 0x0055'5555U;
inline constexpr uint32t kMaxVertexIndex               = 0x00FF'FFFFU;
/// In bytes
inline constexpr uint32t kMaxStreamStride              = 508U;

/// View, projection and eight texture transforms, then the world matrices
inline constexpr uint32t kMaxTransforms                = 10U + 256U;

inline constexpr uint32t kTextureStageCount            = kMaxSimultaneousTextures;

inline constexpr uint32t kMaxEnabledLights             = 8U;

inline constexpr uint32t kMaxTexturesVs                = 4U;
inline constexpr uint32t kMaxTexturesPs                = 16U;
/// One additional texture for the displacement map sampler
inline constexpr uint32t kMaxTextures                  = kMaxTexturesVs + kMaxTexturesPs + 1U;

} // namespace caps

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_CAPS_HXX
