/// @file fixed_function_state.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lights, clip planes and the constant buffers of the fixed-function shaders
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_FIXED_FUNCTION_STATE_HXX
#define SWVK_D3D9_FIXED_FUNCTION_STATE_HXX

#include <core/config>

#include <array>

#include <d3d9/caps.hxx>
#include <d3d9/include.hxx>
#include <util/matrix.hxx>
#include <util/vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Clip plane. Compares bit by bit.
struct D3D9ClipPlane {
    dakt::array<float, 4> coeff = {};

    [[nodiscard]] auto    operator==(const D3D9ClipPlane& other) const noexcept -> bool;
};

/// @brief Moves window coordinates to clip space
///
/// This is needed in fixed function for POSITION_T support. These are constants we need to * and
/// add to move Window Coords -> Real Coords w/ respect to the viewport.
struct D3D9ViewportInfo {
    Vector4 inverseOffset;
    Vector4 inverseExtent;
};

/// @brief A light the way the fixed-function vertex shader reads it
struct D3D9Light {
    D3D9Light() = default;

    /// @param light The light, in world space
    /// @param viewMtx View matrix. The shader works in view space.
    D3D9Light(const D3DLIGHT9& light, const Matrix4& viewMtx) noexcept;

    Vector4      diffuse;
    Vector4      specular;
    Vector4      ambient;

    Vector4      position;
    Vector4      direction;

    D3DLIGHTTYPE type         = D3DLIGHT_POINT;
    float        range        = 0.0F;
    float        falloff      = 0.0F;
    float        attenuation0 = 0.0F;
    float        attenuation1 = 0.0F;
    float        attenuation2 = 0.0F;
    /// Cosine of half the angle of the inner cone
    float theta               = 0.0F;
    /// Cosine of half the angle of the outer cone
    float phi                 = 0.0F;
};

/// @brief A light that is enabled before the application has set it
inline constexpr D3DLIGHT9 kDefaultLight = {
 .Type         = D3DLIGHT_DIRECTIONAL,
 .Diffuse      = {.r = 1.0F, .g = 1.0F, .b = 1.0F, .a = 0.0F},
 .Specular     = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F},
 .Ambient      = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F},
 .Position     = {.x = 0.0F, .y = 0.0F, .z = 0.0F},
 .Direction    = {.x = 0.0F, .y = 0.0F, .z = 1.0F},
 .Range        = 0.0F,
 .Falloff      = 0.0F,
 .Attenuation0 = 0.0F,
 .Attenuation1 = 0.0F,
 .Attenuation2 = 0.0F,
 .Theta        = 0.0F,
 .Phi          = 0.0F,
};

struct D3D9LightState {
    bool      isValid   = false;
    bool      isEnabled = false;
    D3DLIGHT9 light     = kDefaultLight;
};

/// @brief Constant buffer of the fixed-function vertex shader
///
/// Copied to the buffer as it is, so the layout has to match the one in the shader.
struct D3D9FixedFunctionVs {
    Matrix4                                         worldView;
    Matrix4                                         normalMatrix;
    Matrix4                                         inverseView;
    Matrix4                                         projection;
    Matrix4                                         worldViewProj;

    dakt::array<Matrix4, caps::kTextureStageCount>  texcoordMatrices;

    D3D9ViewportInfo                                viewportInfo;

    dakt::array<D3D9Light, caps::kMaxEnabledLights> lights;
    D3DMATERIAL9                                    material                 = {};
    uint32t                                         globalAmbient            = 0U;
    float                                           tweenFactor              = 0.0F;

    // The shader reads what follows as dwords and unpacks it

    dakt::array<uint8t, caps::kMaxTextureBlendStages> texcoordIndices        = {};
    dakt::array<uint8t, caps::kMaxTextureBlendStages> texcoordFlags          = {};
    dakt::array<uint8t, caps::kMaxTextureBlendStages> texcoordTransformFlags = {};

    /// How many vector components does each texcoord have
    uint32t vertexTexcoordDeclMask                                           = 0U;

    // Vertex Decl
    bool vertexHasPositionT                                                  = false;
    /// Diffuse
    bool vertexHasColor0                                                     = false;
    /// Specular
    bool vertexHasColor1                                                     = false;
    bool vertexHasPointSize                                                  = false;
    bool vertexHasFog                                                        = false;

    // Blending
    uint8t vertexBlendMode                                                   = 0U;
    bool   vertexBlendIndexed                                                = false;
    uint8t vertexBlendCount                                                  = 0U;

    // Misc
    bool vertexClipping                                                      = false;
    bool normalizeNormals                                                    = false;
    bool localViewer                                                         = false;
    bool rangeFog                                                            = false;

    // Lighting
    bool   useLighting                                                       = false;
    uint8t lightCount                                                        = 0U;
    uint8t diffuseSource                                                     = 0U;
    uint8t ambientSource                                                     = 0U;
    uint8t specularSource                                                    = 0U;
    uint8t emissiveSource                                                    = 0U;
};

inline constexpr uint32t kD3D9MaxVertexBlendTransformsHw = 8U;
inline constexpr uint32t kD3D9MaxVertexBlendTransformsSw = 256U;

/// @brief Constant buffer with the texture stage constants that all pixel shaders can use
///
/// Copied to the buffer as it is, so the layout has to match the one in the shader.
struct D3D9SharedPs {
    struct Stage {
        uint32t constant                                     = 0U;
        uint32t padding                                      = 0U;
        /// The matrix, row by row
        dakt::array<dakt::array<float, 2>, 2> bumpEnvMat     = {};
        float                                 bumpEnvLScale  = 0.0F;
        float                                 bumpEnvLOffset = 0.0F;
    };

    dakt::array<Stage, caps::kTextureStageCount> stages = {};
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_FIXED_FUNCTION_STATE_HXX
