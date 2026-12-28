/// @file spec_data.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Specialization constants and push data of the Direct3D 9 shaders
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_SPEC_DATA_HXX
#define SWVK_D3D9_SPEC_DATA_HXX

#include <core/config>

#include <array>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/include.hxx>
#include <swtor-vk/limits.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Shared push data
struct D3D9SharedPushData {
    static constexpr VkShaderStageFlags kStages          = VK_SHADER_STAGE_ALL_GRAPHICS;
    static constexpr uint32t            kOffset          = 0U;

    dakt::array<uint8t, 3>              fogColor         = {};
    uint8t                              alphaRef         = 0U;

    float                               fogDistanceScale = 0.0F;
    float                               fogDistanceEnd   = 0.0F;
    float                               fogDensity       = 0.0F;
};

/// @brief Vertex shader push data
struct D3D9VsPushData {
    static constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_VERTEX_BIT;
    static constexpr uint32t            kOffset = 0U;

    /// Dynamically indexed float count
    uint16t floatCount                          = 0U;
    /// Point size, as 13.3 fixed-point
    uint16t pointSize                           = 0U;
    uint16t pointSizeMin                        = 0U;
    uint16t pointSizeMax                        = 0U;
};

/// @brief Fixed-function vertex shader push data. Can theoretically use up to 32 bytes.
struct D3D9FfvsPushData {
    static constexpr VkShaderStageFlags kStages     = VK_SHADER_STAGE_VERTEX_BIT;
    static constexpr uint32t            kOffset     = sizeof(D3D9VsPushData);

    float                               pointScaleA = 0.0F;
    float                               pointScaleB = 0.0F;
    float                               pointScaleC = 0.0F;
};

/// @brief Fixed-function pixel shader push data
struct D3D9FfpsPushData {
    static constexpr VkShaderStageFlags kStages       = VK_SHADER_STAGE_FRAGMENT_BIT;
    static constexpr uint32t            kOffset       = 0U;

    uint32t                             textureFactor = 0U;
};

/// @brief Complete push data state. Note that the data layout inside this struct is different from
///        what it is in shaders.
struct D3D9PushData {
    D3D9SharedPushData shared;
    D3D9VsPushData     vs;
    D3D9FfvsPushData   ffvs;
    D3D9FfpsPushData   ffps;
};

/// @brief Sizes of the push data blocks in the shaders
inline constexpr usize kD3D9SharedPushDataSize = 16U;
inline constexpr usize kD3D9VsPushDataSize     = 8U;
inline constexpr usize kD3D9FfvsPushDataSize   = 12U;
inline constexpr usize kD3D9FfpsPushDataSize   = 4U;

static_assert(sizeof(D3D9SharedPushData) == kD3D9SharedPushDataSize);
static_assert(sizeof(D3D9VsPushData) == kD3D9VsPushDataSize);
static_assert(sizeof(D3D9FfvsPushData) == kD3D9FfvsPushDataSize);
static_assert(sizeof(D3D9FfpsPushData) == kD3D9FfpsPushDataSize);

/// @brief Sampler modes
enum class D3D9SamplerMode : uint8t {
  kDefault   = 0,
  kFetch4    = 1,
  kDref      = 2,
  kDrefClamp = 3,
};

/// @brief The operations and arguments of a texture stage
struct D3D9TextureStageOps {
    D3DTEXTUREOP colorOp            = D3DTOP_DISABLE;
    D3DTEXTUREOP alphaOp            = D3DTOP_DISABLE;
    DWORD        resultArg          = D3DTA_CURRENT;
    /// The arguments 0, 1 and 2
    dakt::array<DWORD, 3> colorArgs = {};
    dakt::array<DWORD, 3> alphaArgs = {};
};

/// @brief Specialization constant data
///
/// Each dword corresponds to one numbered spec constants inside shaders and in the backend.
///
/// Spec constants are packed in such a way that shaders can use only those constants that they
/// actually need, with minimal unrelated state. This helps keep the number of redundant pipeline
/// variants to a minimum, while requiring little normalization in the front-end.
///
/// Every setter returns whether the data has changed.
struct D3D9SpecData {
    /// Spec ID 0: Common parameters used by all pipelines. Alpha compare op is packed into the
    /// lower 4 bits of the alpha test byte, alpha precision into the upper 4 bits.
    uint8t alphaTest                                         = 0U;
    bool   enablePointSprite                                 = false;
    uint8t clipPlaneCount                                    = 0U;
    /// Only Direct3D 8 scales the depth reference. The shaders read this, so it stays, as 0.
    uint8t drefScale                                         = 0U;

    /// Spec ID 1: Fog. Used in fixed-function pipelines as well as pixel shaders with Shader
    /// Model 2 and below.
    bool   fogEnable                                         = false;
    uint8t fogModeVertex                                     = 0U;
    uint8t fogModePixel                                      = 0U;
    bool   fogUseZ                                           = false;

    /// Spec ID 2: Parameters used in fixed-function pipelines. The projection mask is also used in
    /// shader model 1 pixel shaders.
    uint8t samplerProjMask                                   = 0U;
    bool   enableGlobalSpecular                              = false;
    bool   enablePointScale                                  = false;
    bool   psIsShaderModel3                                  = false;

    /// Spec ID 3: Vertex shader sampler info and bool constants. Used in programmable shaders only.
    uint8t  vsSamplerTypes                                   = 0U;
    uint8t  vsSamplerModes                                   = 0U;
    uint16t vsBoolConstants                                  = 0U;

    /// Spec ID 4: Pixel shader sampler types, two bits per sampler. Fixed-function will only use
    /// the lower 16 bits.
    uint32t psSamplerTypes                                   = 0U;

    /// Spec ID 5: Pixel shader sampler modes, two bits per sampler. Fixed-function will only use
    /// the lower 16 bits.
    uint32t psSamplerModes                                   = 0U;

    /// Spec ID 6: Pixel shader boolean constants. Programmable shaders only. 16 bits used.
    uint16t psBoolConstants                                  = 0U;
    uint16t spec6Pad                                         = 0U;

    /// Spec ID 7: Reserved
    uint32t spec7Pad                                         = 0U;

    /// Spec ID 8..11: Texture stage ops for fixed function. Each stage is packed as follows:
    /// - Bits 0..4: Color op
    /// - Bits 5..7: Unused
    /// - Bits 8..12: Alpha op
    /// - Bits 13..14: Unused
    /// - Bit 15: Whether to store result in temp
    dakt::array<uint16t, caps::kTextureStageCount> stageOps  = {};

    /// Spec ID 12..19: Arguments for each texture stage:
    /// - Bits 0..4: Color arg 0, with flags packed into bits 3..4
    /// - Bits 5..9: Color arg 1
    /// - Bits 10..14: Color arg 2
    /// - Bit 15: Unused
    /// - Bits 16..20: Alpha arg 0
    /// - Bits 21..25: Alpha arg 1
    /// - Bits 26..30: Alpha arg 2
    /// - Bit 31: Unused
    dakt::array<uint32t, caps::kTextureStageCount> stageArgs = {};

    auto setAlphaCompareOp(VkCompareOp op) noexcept -> bool;
    auto setAlphaPrecision(uint32t precision) noexcept -> bool;
    auto setClipPlaneCount(uint32t count) noexcept -> bool;
    auto setPointScale(bool enable) noexcept -> bool;
    auto setPointSprite(bool enable) noexcept -> bool;
    auto setGlobalSpecular(bool enable) noexcept -> bool;

    /// @param enable Whether fog is enabled. Without it, all other parameters are ignored.
    /// @param zFog Whether pixel fog uses the depth instead of the reciprocal of w
    /// @param vertexFog Vertex fog mode, only used if there is no pixel fog
    /// @param pixelFog Pixel fog mode
    auto setFogMode(bool enable, bool zFog, D3DFOGMODE vertexFog, D3DFOGMODE pixelFog) noexcept
      -> bool;

    /// @param mask Bit mask of samplers with projected texture coordinates
    auto setSamplerProjectionMask(uint32t mask) noexcept -> bool;

    /// @param textureTypes Texture types, two bits per sampler. Only the pixel shader samplers,
    ///                     which come first, are used.
    /// @param nullMask Bit mask of samplers without a texture
    /// @param fetch4Mask Bit mask of samplers that gather
    /// @param drefMask Bit mask of samplers that compare depth
    /// @param drefClampMask Bit mask of samplers that clamp the depth reference
    auto setPsSamplers(uint64t textureTypes,
                       uint32t nullMask,
                       uint32t fetch4Mask,
                       uint32t drefMask,
                       uint32t drefClampMask) noexcept -> bool;

    /// @copydoc setPsSamplers
    auto setVsSamplers(uint32t nullMask, uint32t drefMask, uint32t drefClampMask) noexcept -> bool;

    auto setPsShaderModel(uint32t majorVersion) noexcept -> bool;
    auto setVsBoolConstants(uint32t bits) noexcept -> bool;
    auto setPsBoolConstants(uint32t bits) noexcept -> bool;

    auto setTextureStage(uint32t stage, const D3D9TextureStageOps& ops) noexcept -> bool;
    auto disableTextureStage(uint32t stage) noexcept -> bool;
};

static_assert(sizeof(D3D9SpecData) == sizeof(uint32t) * kMaxNumSpecConstants);

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_SPEC_DATA_HXX
