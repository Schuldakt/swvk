/// @file util.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Conversions from Direct3D 9 state to Vulkan and small state helpers
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_UTIL_HXX
#define SWVK_D3D9_UTIL_HXX

#include <core/config>

#include <array>
#include <bit>
#include <span>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <swtor-vk/constant_state.hxx>
#include <util/matrix.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief The samplers and render targets a shader uses
struct D3D9ShaderMasks {
    uint32t samplerMask     = 0U;
    uint32t rtMask          = 0U;
    /// Samplers that are read with a level of detail from the shader
    uint32t explicitLodMask = 0U;
};

struct D3D9BlendState {
    D3DBLEND   src = D3DBLEND_ONE;
    D3DBLEND   dst = D3DBLEND_ZERO;
    D3DBLENDOP op  = D3DBLENDOP_ADD;
};

/// @brief Replaces the source factors that set both factors, an old DirectX 6 hardware feature
///        that still exists, by the pair they stand for
constexpr void fixupBlendState(D3D9BlendState& state) noexcept {
  if (state.src == D3DBLEND_BOTHSRCALPHA) [[unlikely]] {
    state.src = D3DBLEND_SRCALPHA;
    state.dst = D3DBLEND_INVSRCALPHA;
  } else if (state.src == D3DBLEND_BOTHINVSRCALPHA) [[unlikely]] {
    state.src = D3DBLEND_INVSRCALPHA;
    state.dst = D3DBLEND_SRCALPHA;
  }
}

/// @brief Returns whether or not the sampler index is invalid
/// @param sampler Sampler index (according to the API)
[[nodiscard]] constexpr auto isInvalidSampler(DWORD sampler) noexcept -> bool {
  return (sampler >= caps::kMaxTexturesPs && sampler < D3DDMAPSAMPLER)
         || sampler
         > D3DVERTEXTEXTURESAMPLER3;
}

/// @brief The first sampler that belongs to the vertex shader according to our internal way of
///        storing samplers
inline constexpr uint32t kFirstVsSamplerSlot = caps::kMaxTexturesPs + 1U;

/// @brief Remaps a sampler index by the API to an internal one
///
/// The pixel shader samplers come first, then the displacement map sampler, then the vertex
/// shader samplers.
/// @param sampler Sampler index (according to the API)
/// @returns Sampler index (according to our internal way of storing samplers)
[[nodiscard]] constexpr auto remapSamplerState(DWORD sampler) noexcept -> DWORD {
  return sampler >= D3DDMAPSAMPLER ? caps::kMaxTexturesPs + (sampler - D3DDMAPSAMPLER) : sampler;
}

/// @brief Returns whether the sampler belongs to the vertex shader
///
/// The displacement map sampler is part of a fixed function feature, so it does not belong to the
/// vertex shader.
/// @param sampler Sampler index (according to our internal way of storing samplers)
[[nodiscard]] constexpr auto isVsSampler(uint32t sampler) noexcept -> bool {
  return sampler >= kFirstVsSamplerSlot;
}

/// @brief Returns whether the sampler belongs to the pixel shader. The displacement map sampler,
///        which directly follows the pixel shader samplers, counts as well.
/// @param sampler Sampler index (according to our internal way of storing samplers)
[[nodiscard]] constexpr auto isPsSampler(uint32t sampler) noexcept -> bool {
  return sampler <= caps::kMaxTexturesPs;
}

/// @brief Converts a sample count
/// @param multiSample Number of samples, or a request for the count given by the quality level
/// @param multisampleQuality Quality level: the base 2 logarithm of the sample count
/// @param [out] sampleCount The sample count, only set on success. May be @c nullptr.
/// @returns @c D3D_OK, @c D3DERR_INVALIDCALL for more samples than Direct3D 9 knows, or
///          @c D3DERR_NOTAVAILABLE if the number of samples is not a power of two
[[nodiscard]] auto decodeMultiSampleType(D3DMULTISAMPLE_TYPE    multiSample,
                                         DWORD                  multisampleQuality,
                                         VkSampleCountFlagBits* sampleCount) noexcept -> HRESULT;

/// @returns The format of depth-stencil data the way Direct3D 9 packs it into memory
[[nodiscard]] auto           getPackedDepthStencilFormat(D3D9Format format) noexcept -> VkFormat;

[[nodiscard]] constexpr auto pickSrgb(VkFormat format, VkFormat srgbFormat, bool srgb) noexcept
  -> VkFormat {
  return srgb ? srgbFormat : format;
}

[[nodiscard]] constexpr auto getShaderStage(D3D9ShaderType shaderType) noexcept
  -> VkShaderStageFlagBits {
  return shaderType == D3D9ShaderType::kVertexShader ? VK_SHADER_STAGE_VERTEX_BIT
                                                     : VK_SHADER_STAGE_FRAGMENT_BIT;
}

/// @returns Index of a transform in the array of all transforms: view, projection, the eight
///          texture transforms, then the world matrices
[[nodiscard]] auto getTransformIndex(D3DTRANSFORMSTATETYPE type) noexcept -> uint32t;

/// @returns The state type of a world matrix, as @c D3DTS_WORLDMATRIX, which is outside the values
///          the enumeration lists
/// @param index Index of the matrix, less than 256. The first one is @c D3DTS_WORLD.
[[nodiscard]] constexpr auto worldMatrixState(uint32t index) noexcept -> D3DTRANSFORMSTATETYPE {
  constexpr uint32t kFirstWorldMatrix = 256U;
  return dakt::bit_cast<D3DTRANSFORMSTATETYPE>(kFirstWorldMatrix + index);
}

/// @param matrix The matrix, or @c nullptr for the identity
[[nodiscard]] auto convertMatrix(const D3DMATRIX* matrix) noexcept -> Matrix4;

/// @returns Number of vertices that a number of primitives is made of
[[nodiscard]] auto getVertexCount(D3DPRIMITIVETYPE type, UINT count) noexcept -> uint32t;

/// @returns The topology for a primitive type. Primitive restart is off, Direct3D 9 has none.
[[nodiscard]] auto decodeInputAssemblyState(D3DPRIMITIVETYPE type) noexcept
  -> SwvkInputAssemblyState;

[[nodiscard]] auto decodeBlendFactor(D3DBLEND blendFactor, bool isAlpha) noexcept -> VkBlendFactor;

[[nodiscard]] auto decodeBlendOp(D3DBLENDOP blendOp) noexcept -> VkBlendOp;

[[nodiscard]] constexpr auto decodeFilter(D3DTEXTUREFILTERTYPE filter) noexcept -> VkFilter {
  return filter > D3DTEXF_POINT ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
}

[[nodiscard]] constexpr auto decodeMipFilter(D3DTEXTUREFILTERTYPE filter) noexcept
  -> VkSamplerMipmapMode {
  return filter > D3DTEXF_POINT ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
}

/// @returns The address mode, or @c VK_SAMPLER_ADDRESS_MODE_REPEAT for an unsupported value
[[nodiscard]] constexpr auto decodeAddressMode(D3DTEXTUREADDRESS mode) noexcept
  -> VkSamplerAddressMode {
  switch (mode) {
    case D3DTADDRESS_MIRROR    : return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case D3DTADDRESS_CLAMP     : return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case D3DTADDRESS_BORDER    : return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case D3DTADDRESS_MIRRORONCE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default                    : return VK_SAMPLER_ADDRESS_MODE_REPEAT;
  }
}

[[nodiscard]] auto           decodeCompareOp(D3DCMPFUNC func) noexcept -> VkCompareOp;

[[nodiscard]] auto           decodeStencilOp(D3DSTENCILOP op) noexcept -> VkStencilOp;

[[nodiscard]] auto           decodeCullMode(D3DCULL mode) noexcept -> VkCullModeFlags;

[[nodiscard]] auto           decodeFillMode(D3DFILLMODE mode) noexcept -> VkPolygonMode;

[[nodiscard]] constexpr auto decodeIndexType(D3D9Format format) noexcept -> VkIndexType {
  return format == D3D9Format::kIndex16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
}

/// @returns The format of a vertex element, or @c VK_FORMAT_UNDEFINED for an unused one
[[nodiscard]] auto decodeDecltype(D3DDECLTYPE type) noexcept -> VkFormat;

/// @returns Size of a vertex element in bytes, 0 for an unused one
[[nodiscard]] auto getDecltypeSize(D3DDECLTYPE type) noexcept -> uint32t;

/// @returns Number of components of a vertex element, 0 for an unused one
[[nodiscard]] auto getDecltypeCount(D3DDECLTYPE type) noexcept -> uint32t;

void               convertBox(const D3DBOX& box, VkOffset3D& offset, VkExtent3D& extent) noexcept;

/// @brief Converts a rectangle to a box with a depth of 1
void convertRect(const RECT& rect, VkOffset3D& offset, VkExtent3D& extent) noexcept;

/// @copybrief convertBox
void convertRect(const RECT& rect, VkOffset2D& offset, VkExtent2D& extent) noexcept;

/// @brief Computes the factor that a depth bias is given in multiples of the inverse of
/// @param format Format of the depth buffer
/// @param vendorId PCI vendor ID of the adapter
/// @param exact Whether the driver uses the exact precision of the format
/// @param forceUnorm Whether a float format is treated like the 24-bit one it stands in for
[[nodiscard]] auto
getDepthBufferRValue(VkFormat format, uint32t vendorId, bool exact, bool forceUnorm) noexcept
  -> float;

/// @returns Red, green, blue and alpha of a color, from 0 to 1
[[nodiscard]] auto           unpackColor(D3DCOLOR color) noexcept -> dakt::array<float, 4>;

[[nodiscard]] constexpr auto isPoolManaged(D3DPOOL pool) noexcept -> bool {
  return pool == D3DPOOL_MANAGED || pool == kD3DPoolManagedEx;
}

/// @returns The render state with the color write mask of a render target
/// @param index Render target index, less than 4
[[nodiscard]] constexpr auto colorWriteIndex(uint32t index) noexcept -> D3DRENDERSTATETYPE {
  return index != 0U ? static_cast<D3DRENDERSTATETYPE>(
                         static_cast<uint32t>(D3DRS_COLORWRITEENABLE1) + index - 1U)
                     : D3DRS_COLORWRITEENABLE;
}

/// @returns Whether data can be copied between two formats without a conversion
[[nodiscard]] constexpr auto areFormatsSimilar(D3D9Format srcFormat, D3D9Format dstFormat) noexcept
  -> bool {
  return srcFormat
         == dstFormat
         || (srcFormat == D3D9Format::kA8B8G8R8 && dstFormat == D3D9Format::kX8B8G8R8)
         || (srcFormat == D3D9Format::kA8R8G8B8 && dstFormat == D3D9Format::kX8R8G8B8)
         || (srcFormat == D3D9Format::kA1R5G5B5 && dstFormat == D3D9Format::kX1R5G5B5)
         || (srcFormat == D3D9Format::kA4R4G4B4 && dstFormat == D3D9Format::kX4R4G4B4);
}

/// @brief Checks whether a blit region is inverted or not inside the image
/// @param offsets The two corners of the region
/// @param extent Size of the image
[[nodiscard]] auto isBlitRegionInvalid(dakt::span<const VkOffset3D, 2> offsets,
                                       VkExtent3D                      extent) noexcept -> bool;

/// @brief Mirrors @c D3DTEXTURESTAGESTATETYPE but starts at 0
enum class D3D9TextureStageStateType : uint8t {
  kColorOp               = 0,
  kColorArg1             = 1,
  kColorArg2             = 2,
  kAlphaOp               = 3,
  kAlphaArg1             = 4,
  kAlphaArg2             = 5,
  kBumpEnvMat00          = 6,
  kBumpEnvMat01          = 7,
  kBumpEnvMat10          = 8,
  kBumpEnvMat11          = 9,
  kTexCoordIndex         = 10,
  kBumpEnvLScale         = 21,
  kBumpEnvLOffset        = 22,
  kTextureTransformFlags = 23,
  kColorArg0             = 25,
  kAlphaArg0             = 26,
  kResultArg             = 27,
  kConstant              = 31,
};

/// @brief Size of an array that is indexed with @ref D3D9TextureStageStateType
inline constexpr usize kD3D9TextureStageStateCount = 32U;

/// @brief Remaps a texture stage state type by the API to an internal one
/// @param type Texture stage state type according to the API
/// @returns Texture stage state type according to our internal way of storing them
[[nodiscard]] constexpr auto remapTextureStageStateType(D3DTEXTURESTAGESTATETYPE type) noexcept
  -> D3D9TextureStageStateType {
  return static_cast<D3D9TextureStageStateType>(static_cast<uint32t>(type) - 1U);
}

DAKTLIB_END_NAMESPACE_SWVK

// Declared in the global namespace, where the structures live, so that they are found from any
// namespace. The != forms are synthesized.

[[nodiscard]] constexpr auto operator==(const D3DVIEWPORT9& a, const D3DVIEWPORT9& b) noexcept
  -> bool {
  return a.X
         == b.X
         && a.Y
         == b.Y
         && a.Width
         == b.Width
         && a.Height
         == b.Height
         && a.MinZ
         == b.MinZ
         && a.MaxZ
         == b.MaxZ;
}

[[nodiscard]] constexpr auto operator==(const RECT& a, const RECT& b) noexcept -> bool {
  return a.left == b.left && a.right == b.right && a.top == b.top && a.bottom == b.bottom;
}

[[nodiscard]] constexpr auto operator==(const POINT& a, const POINT& b) noexcept -> bool {
  return a.x == b.x && a.y == b.y;
}

[[nodiscard]] constexpr auto operator==(const D3DDISPLAYMODEEX& a,
                                        const D3DDISPLAYMODEEX& b) noexcept -> bool {
  return a.Size
         == b.Size
         && a.Width
         == b.Width
         && a.Height
         == b.Height
         && a.RefreshRate
         == b.RefreshRate
         && a.Format
         == b.Format
         && a.ScanLineOrdering
         == b.ScanLineOrdering;
}

#endif // SWVK_D3D9_UTIL_HXX
