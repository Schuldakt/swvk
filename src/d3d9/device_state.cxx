/// @file device_state.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The methods of the device that set and get its state
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <utility>

#include <com/include.hxx>
#include <com/object.hxx>
#include <com/pointer.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/constant_buffer.hxx>
#include <d3d9/constant_copy.hxx>
#include <d3d9/constant_layout.hxx>
#include <d3d9/constant_set.hxx>
#include <d3d9/device.hxx>
#include <d3d9/fixed_function_state.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/names.hxx>
#include <d3d9/object_lookup.hxx>
#include <d3d9/options.hxx>
#include <d3d9/query.hxx>
#include <d3d9/shader.hxx>
#include <d3d9/shader_analysis.hxx>
#include <d3d9/shader_converter.hxx>
#include <d3d9/shader_resource_mapping.hxx>
#include <d3d9/state.hxx>
#include <d3d9/stateblock.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <d3d9/texture_object.hxx>
#include <d3d9/util.hxx>
#include <d3d9/vertex_declaration.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/constant_state.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/frame_diagnostics.hxx>
#include <swtor-vk/frame_log.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/shader.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/flush.hxx>
#include <util/matrix.hxx>
#include <util/string.hxx>
#include <util/vector.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

using enum D3D9DeviceDirtyFlag;

constexpr uint32t kAllSlots = dakt::numeric_limits<uint32t>::max();

// Values that applications write to unrelated render states to talk to the driver

/// Resolves the depth buffer. No format, unlike the others.
constexpr DWORD kResolveZ   = 0x7FA0'5000U;

constexpr DWORD kFetch4On   = MAKEFOURCC('G', 'E', 'T', '4');
constexpr DWORD kFetch4Off  = MAKEFOURCC('G', 'E', 'T', '1');

constexpr auto  isValue(DWORD value, D3D9Format format) noexcept -> bool {
  return value == static_cast<DWORD>(format);
}

constexpr auto isVendor(uint32t vendorId, SwvkGpuVendor vendor) noexcept -> bool {
  return vendorId == static_cast<uint32t>(vendor);
}

/// @returns Whether a render state can be written. Only 0 and 7 to 255 can be read.
constexpr auto isRenderState(D3DRENDERSTATETYPE state) noexcept -> bool {
  const auto State = static_cast<uint32t>(state);
  return State == 0U || (State >= D3DRS_ZENABLE && State < kD3D9RenderStateCount);
}

constexpr auto isEnabled(DWORD value) noexcept -> bool {
  return value != 0U;
}

/// @returns What a change of a render state always makes dirty
constexpr auto getDirtyFlags(D3DRENDERSTATETYPE state) noexcept -> D3D9DeviceDirtyFlags {
  switch (state) {
    case D3DRS_SEPARATEALPHABLENDENABLE:
    case D3DRS_ALPHABLENDENABLE:
    case D3DRS_BLENDOP:
    case D3DRS_BLENDOPALPHA:
    case D3DRS_DESTBLEND:
    case D3DRS_DESTBLENDALPHA:
    case D3DRS_SRCBLEND:
    case D3DRS_SRCBLENDALPHA:
    case D3DRS_COLORWRITEENABLE:
    case D3DRS_COLORWRITEENABLE1:
    case D3DRS_COLORWRITEENABLE2:
    case D3DRS_COLORWRITEENABLE3       : return kBlendState;

    case D3DRS_ALPHAFUNC               : return kAlphaTestState;

    case D3DRS_ZFUNC                   :
    case D3DRS_TWOSIDEDSTENCILMODE     :
    case D3DRS_STENCILFAIL             :
    case D3DRS_STENCILZFAIL            :
    case D3DRS_STENCILPASS             :
    case D3DRS_STENCILFUNC             :
    case D3DRS_CCW_STENCILFAIL         :
    case D3DRS_CCW_STENCILZFAIL        :
    case D3DRS_CCW_STENCILPASS         :
    case D3DRS_CCW_STENCILFUNC         :
    case D3DRS_STENCILMASK             :
    case D3DRS_STENCILWRITEMASK        : return kDepthStencilState;

    case D3DRS_SCISSORTESTENABLE       : return kViewportScissor;

    case D3DRS_SRGBWRITEENABLE         : return kFramebuffer;

    case D3DRS_DEPTHBIAS               :
    case D3DRS_SLOPESCALEDEPTHBIAS     : return kDepthBias;

    case D3DRS_CULLMODE                :
    case D3DRS_FILLMODE                :
    case D3DRS_MULTISAMPLEANTIALIAS    :
    case D3DRS_SHADEMODE               : return kRasterizerState;

    case D3DRS_CLIPPLANEENABLE         : return kClipPlanes;

    case D3DRS_DIFFUSEMATERIALSOURCE   :
    case D3DRS_AMBIENTMATERIALSOURCE   :
    case D3DRS_SPECULARMATERIALSOURCE  :
    case D3DRS_EMISSIVEMATERIALSOURCE  :
    case D3DRS_COLORVERTEX             :
    case D3DRS_LIGHTING                :
    case D3DRS_NORMALIZENORMALS        :
    case D3DRS_LOCALVIEWER             :
    case D3DRS_AMBIENT                 :
    case D3DRS_RANGEFOGENABLE          :
    case D3DRS_TWEENFACTOR             :
    case D3DRS_VERTEXBLEND             :
    case D3DRS_INDEXEDVERTEXBLENDENABLE: return kFfVertexData;

    case D3DRS_FOGENABLE               :
    case D3DRS_FOGVERTEXMODE           :
    case D3DRS_FOGTABLEMODE            :
    case D3DRS_FOGCOLOR                :
    case D3DRS_FOGSTART                :
    case D3DRS_FOGEND                  :
    case D3DRS_FOGDENSITY              : return kFog;

    case D3DRS_ALPHAREF                : return kPushDataShared;

    case D3DRS_TEXTUREFACTOR           : return kPushDataFfps;

    case D3DRS_POINTSIZE_MIN           :
    case D3DRS_POINTSIZE_MAX           : return kPushDataVs;

    case D3DRS_POINTSCALE_A            :
    case D3DRS_POINTSCALE_B            :
    case D3DRS_POINTSCALE_C            : return kPointScale;

    default                            : return {};
  }
}

/// @returns What a change of a texture stage state makes dirty
constexpr auto getDirtyFlags(D3D9TextureStageStateType type) noexcept -> D3D9DeviceDirtyFlags {
  using enum D3D9TextureStageStateType;

  switch (type) {
    case kColorOp:
    case kColorArg0:
    case kColorArg1:
    case kColorArg2:
    case kAlphaOp:
    case kAlphaArg0:
    case kAlphaArg1:
    case kAlphaArg2:
    case kResultArg            : return kFfPixelShader;

    case kTexCoordIndex        : return kFfVertexData;

    case kTextureTransformFlags: return {kFfVertexData, kFfPixelShader};

    case kBumpEnvMat00         :
    case kBumpEnvMat01         :
    case kBumpEnvMat10         :
    case kBumpEnvMat11         :
    case kBumpEnvLScale        :
    case kBumpEnvLOffset       :
    case kConstant             : return kSharedPixelShaderData;

    default                    : return {};
  }
}

/// @brief Converts a texture stage state of the API, and clamps it to those that there are
///
/// Clamp values instead of checking and returning INVALID_CALL. Matches tests + Dawn of Magic 2
/// relies on it.
constexpr auto toStageState(D3DTEXTURESTAGESTATETYPE type) noexcept -> D3D9TextureStageStateType {
  constexpr uint32t kLastType = kD3D9TextureStageStateCount - 1U;
  const uint32t     Type      = dakt::min(static_cast<uint32t>(type) - 1U, kLastType);
  return dakt::bit_cast<D3D9TextureStageStateType>(static_cast<uint8t>(Type));
}

/// @copydoc toStageState
constexpr auto clampStage(DWORD stage) noexcept -> uint32t {
  return dakt::min(uint32t{stage}, caps::kTextureStageCount - 1U);
}

/// @returns A point size as the shaders read it
auto encodePointSize(DWORD value) noexcept -> uint16t {
  // Basically 13.3 fixed point, highest value is 8191.875
  constexpr float kScale = 8.0F;
  constexpr float kMax   = 65'535.0F;
  return static_cast<uint16t>(dakt::clamp(dakt::bit_cast<float>(value) * kScale, 0.0F, kMax));
}

/// @returns The components of a color in the format A8R8G8B8
constexpr auto decodeColor(D3DCOLOR color) noexcept -> SwvkBlendConstants {
  constexpr uint32t kRedShift   = 16U;
  constexpr uint32t kGreenShift = 8U;
  constexpr uint32t kAlphaShift = 24U;

  const auto        Component   = [color](uint32t shift) -> float {
    constexpr uint32t kMask = 0xFFU;
    constexpr float   kMax  = 255.0F;
    return static_cast<float>((color >> shift) & kMask) / kMax;
  };

  return {
   .r = Component(kRedShift),
   .g = Component(kGreenShift),
   .b = Component(0U),
   .a = Component(kAlphaShift),
  };
}

/// @returns How precise the alpha test is, as the shaders read it: the number of bits above 8
auto getAlphaTestPrecision(const D3D9Surface* renderTarget) noexcept -> uint32t {
  constexpr uint32t k10Bit = 0x2U;
  constexpr uint32t k15Bit = 0x7U;
  constexpr uint32t k16Bit = 0x8U;
  constexpr uint32t kFloat = 0xFU;

  if (renderTarget == nullptr) [[unlikely]] {
    return 0U;
  }

  switch (renderTarget->getCommonTexture()->desc().format) {
    case D3D9Format::kA2B10G10R10:
    case D3D9Format::kA2R10G10B10:
    case D3D9Format::kA2W10V10U10:
    case D3D9Format::kA2B10G10R10XrBias: return k10Bit;

    case D3D9Format::kR16F             :
    case D3D9Format::kG16R16F          :
    case D3D9Format::kA16B16G16R16F    : return k15Bit;

    case D3D9Format::kG16R16           :
    case D3D9Format::kA16B16G16R16     :
    case D3D9Format::kV16U16           :
    case D3D9Format::kL16              :
    case D3D9Format::kQ16W16V16U16     : return k16Bit;

    case D3D9Format::kR32F             :
    case D3D9Format::kG32R32F          :
    case D3D9Format::kA32B32G32R32F    : return kFloat;

    default                            : return 0U;
  }
}

/// @brief The values of w at the near and the far plane
struct DepthRange {
    float wNear = 1.0F;
    float wFar  = 1.0F;
};

auto computeWNearFar(const Matrix4& projection) noexcept -> DepthRange {
  const Matrix4& m = projection;

  if (m[2].z() == 0.0F || m[2].z() == m[2].w()) {
    return {};
  }

  return {
   .wNear = m[3].w() - (m[3].z() / m[2].z() * m[2].w()),
   .wFar  = ((m[3].w() - m[3].z()) / (m[2].z() - m[2].w()) * m[2].w()) + m[3].w(),
  };
}

/// @returns Number of constants there is room for. Everything above is an error.
template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType>
constexpr auto getMaxRegisterCount() noexcept -> uint32t {
  constexpr bool kFloat = ConstantType == D3D9ConstantType::kFloat;

  // Calls have to succeed for as many constants as software vertex processing has
  if constexpr (ShaderType == D3D9ShaderType::kVertexShader) {
    return kFloat ? caps::kMaxFloatConstantsSoftware : caps::kMaxOtherConstantsSoftware;
  } else {
    return kFloat ? caps::kMaxSm3FloatConstantsPs : caps::kMaxOtherConstants;
  }
}

/// @returns Number of constants that shaders can access
template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType>
constexpr auto getRegisterCount() noexcept -> uint32t {
  if constexpr (ConstantType != D3D9ConstantType::kFloat) {
    return caps::kMaxOtherConstants;
  } else if constexpr (ShaderType == D3D9ShaderType::kVertexShader) {
    return caps::kMaxFloatConstantsVs;
  } else {
    return caps::kMaxSm3FloatConstantsPs;
  }
}

/// @brief Clamps a range of constants to those that shaders can access
/// @returns Number of constants that are left, 0 if there are none
template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType>
constexpr auto clampRegisterCount(UINT startRegister, UINT count) noexcept -> uint32t {
  constexpr uint32t kCount = getRegisterCount<ShaderType, ConstantType>();
  return startRegister < kCount ? dakt::min(kCount - startRegister, uint32t{count}) : 0U;
}

/// @returns Whether the constants from a range exist
template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType>
constexpr auto isValidRegisterRange(UINT startRegister, UINT count) noexcept -> bool {
  constexpr uint32t kCount = getMaxRegisterCount<ShaderType, ConstantType>();
  return startRegister <= kCount && count <= kCount - startRegister;
}

/// @returns Whether the device can run a shader of this version
auto isSupportedVersion(D3D9ShaderType               type,
                        dxbc_spv::sm3::ShaderVersion version,
                        uint32t                      maxModel) noexcept -> bool {
  constexpr uint32t kMaxMinorPs1 = 4U;

  const bool        bVertex      = type == D3D9ShaderType::kVertexShader;

  // Late fixed-function capable hardware exposed support for VS 1.1
  if (version.major > (bVertex ? dakt::max(1U, maxModel) : maxModel)) {
    return false;
  }

  switch (version.major) {
    case 1U: return version.minor <= (bVertex ? 1U : kMaxMinorPs1);
    case 3U: return version.minor == 0U;
    // Skip checking the SM2 minor version, as it has a 2_x mode apparently
    default: return true;
  }
}

/// @brief Checks the numbers of constants that a shader defines
/// @returns An error message, or @c nullptr
auto checkVertexShaderConstants(const D3D9ImmediateConstantsInfo& constants) noexcept -> const
  char* {
  if (constants.floatCount > caps::kMaxFloatConstantsVs) {
    return "Invalid VS float constant index";
  }

  if (constants.intCount > caps::kMaxOtherConstants) {
    return "Invalid VS int constant index";
  }

  if (constants.boolCount > caps::kMaxOtherConstants) {
    return "Invalid VS bool constant index";
  }

  return nullptr;
}

/// @copydoc checkVertexShaderConstants
auto checkPixelShaderConstants(const D3D9ImmediateConstantsInfo& constants,
                               dxbc_spv::sm3::ShaderVersion      version) noexcept -> const char* {
  uint32t maxFloats = caps::kMaxSm1FloatConstantsPs;

  if (version.major == 3U) {
    maxFloats = caps::kMaxSm3FloatConstantsPs;
  } else if (version.major == 2U) {
    // Pixel shader model version 2_x has the same limits here as version 2_0
    maxFloats = caps::kMaxSm2FloatConstantsPs;
  }

  // Pixel shaders below version 2_x can not use integer and bool constants
  const bool    bHasOthers = version.major == 3U || (version.major == 2U && version.minor != 0U);
  const uint32t MaxOthers  = bHasOthers ? caps::kMaxOtherConstants : 0U;

  if (constants.floatCount > maxFloats) {
    return "Invalid PS float constant index";
  }

  if (constants.intCount > MaxOthers) {
    return "Invalid PS int constant index";
  }

  if (constants.boolCount > MaxOthers) {
    return "Invalid PS bool constant index";
  }

  return nullptr;
}

/// @brief Prepares the constants of a stage for another shader
/// @param constants The constants
/// @param oldShader The shader before, or @c nullptr
/// @param newShader The shader from now on, or @c nullptr
void replaceShader(D3D9ConstantSets&       constants,
                   const D3D9CommonShader* oldShader,
                   const D3D9CommonShader* newShader) noexcept {
  const auto* pOldLayout = oldShader != nullptr ? oldShader->getConstantLayout() : nullptr;
  const auto* pNewLayout = newShader != nullptr ? newShader->getConstantLayout() : nullptr;

  const D3D9ShaderConstantsInfo NewInfo =
    newShader != nullptr ? newShader->getConstantsInfo() : D3D9ShaderConstantsInfo();

  // Shaders with the same layout can share the buffer, unless the old one needed fewer constants
  const bool bNeedsMore         = NewInfo.floatsAccessedDynamically
                                  && NewInfo.floatLimit
                                  > constants.shaderConstantsInfo.floatLimit;

  constants.dirty               = constants.dirty || pOldLayout != pNewLayout || bNeedsMore;
  constants.shaderConstantsInfo = NewInfo;
}

/// @returns The layers of one subresource
constexpr auto toLayers(const VkImageSubresource& subresource) noexcept
  -> VkImageSubresourceLayers {
  return {
   .aspectMask     = subresource.aspectMask,
   .mipLevel       = subresource.mipLevel,
   .baseArrayLayer = subresource.arrayLayer,
   .layerCount     = 1U,
  };
}

/// @returns Whether a sampler of a texture of this kind can use all of its filters
auto hasMultipleMips(const D3D9CommonTexture* texture) noexcept -> bool {
  return texture != nullptr && texture->desc().mipLevels > 1U;
}

auto isCube(const D3D9CommonTexture* texture) noexcept -> bool {
  return texture != nullptr && texture->isCube();
}

auto isVolume(const D3D9CommonTexture* texture) noexcept -> bool {
  return texture != nullptr && texture->isVolume();
}

auto getUsage(const D3D9CommonTexture* texture) noexcept -> DWORD {
  return texture != nullptr ? texture->desc().usage : 0U;
}

} // namespace

// Set-up

void D3D9DeviceEx::initState() {
  // Without software vertex processing. These are also the constants that state blocks have.
  getConstantSet(D3D9ShaderType::kVertexShader).layout = {
   .floatCount   = caps::kMaxFloatConstantsVs,
   .intCount     = caps::kMaxOtherConstants,
   .boolCount    = caps::kMaxOtherConstants,
   .bitmaskCount = 1U,
  };

  getConstantSet(D3D9ShaderType::kPixelShader).layout = {
   .floatCount   = caps::kMaxSm3FloatConstantsPs,
   .intCount     = caps::kMaxOtherConstants,
   .boolCount    = caps::kMaxOtherConstants,
   .bitmaskCount = 1U,
  };

  m_shader_options = {
   .floatEmulation                = m_options.d3d9FloatEmulation,
   .forceSamplerTypeSpecConstants = m_options.forceSamplerTypeSpecConstants,
  };

  m_backend_shader_options = m_device->getShaderCompileOptions();
  m_backend_shader_options.flags.set(SwvkShaderCompileFlag::kSemanticIo);

  if (m_options.forceSampleRateShading) {
    m_backend_shader_options.flags.set(SwvkShaderCompileFlag::kEnableSampleRateShading);
  }

  if (!m_options.useFp16) {
    m_backend_shader_options.flags.clr(SwvkShaderCompileFlag::kSupports16BitArithmetic);
  }

  if (m_backend_shader_options.flags.test(SwvkShaderCompileFlag::kSupports16BitArithmetic)) {
    Logger::info("D3D9: Using FP16 for partial precision shader instructions.");
  }

  // Check for VK_EXT_depth_bias_control and set up initial state
  const VkPhysicalDeviceDepthBiasControlFeaturesEXT& control =
    m_device->features().extDepthBiasControl;

  if (control.depthBiasControl != VK_FALSE) {
    m_depth_bias_representation.depthBiasExact =
      control.depthBiasExact != VK_FALSE ? VK_TRUE : VK_FALSE;

    if (control.floatRepresentation != VK_FALSE) {
      m_depth_bias_representation.depthBiasRepresentation = VK_DEPTH_BIAS_REPRESENTATION_FLOAT_EXT;
      m_depth_bias_scale                                  = 1.0F;
    } else if (control.leastRepresentableValueForceUnormRepresentation != VK_FALSE) {
      m_depth_bias_representation.depthBiasRepresentation =
        VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORCE_UNORM_EXT;
    }
  }

  emitCs([cRepresentation = m_depth_bias_representation](SwvkContext* context) -> void {
    context->setDepthBiasRepresentation(cRepresentation);
  });

  // Initially set all the dirty flags so we always end up giving the backend *something* to work
  // with
  m_dirty.set(kFramebuffer,
              kClipPlanes,
              kDepthStencilState,
              kBlendState,
              kRasterizerState,
              kDepthBias,
              kAlphaTestState,
              kInputLayout,
              kViewportScissor,
              kMultiSampleState,
              kFog,
              kFfVertexData,
              kFfVertexBlend,
              kFfPixelShader,
              kFfViewport,
              kSharedPixelShaderData,
              kDepthBounds,
              kPointScale,
              kSpecializationEntries);

  bindFfUbershader(D3D9ShaderType::kVertexShader);
  bindFfUbershader(D3D9ShaderType::kPixelShader);
}

// Render targets

auto STDMETHODCALLTYPE D3D9DeviceEx::SetRenderTarget(DWORD              renderTargetIndex,
                                                     IDirect3DSurface9* pRenderTarget) -> HRESULT {
  const auto Lock = lockDevice();

  if (pRenderTarget == nullptr && renderTargetIndex == 0U) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3D9Surface* pSurface = getSurface(pRenderTarget);

  // We need to make sure the render target was created using this device
  if (pSurface != nullptr && pSurface->parent() != this) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (renderTargetIndex >= caps::kMaxSimultaneousRenderTargets) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (pSurface != nullptr && !pSurface->getCommonTexture()->isRenderTarget()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  setRenderTargetInternal(renderTargetIndex, pSurface);
  return D3D_OK;
}

void D3D9DeviceEx::setRenderTargetInternal(uint32t index, D3D9Surface* renderTarget) {
  D3D9CommonTexture* pTexture =
    renderTarget != nullptr ? renderTarget->getCommonTexture() : nullptr;

  if (index == 0U) {
    // Setting Render target 0 changes viewport & scissor even if it gets changed to the one that's
    // already bound
    resetViewport(renderTarget);

    if (m_spec_data.setAlphaPrecision(getAlphaTestPrecision(renderTarget))) {
      m_dirty.set(kSpecializationEntries);
    }
  }

  if (m_state.renderTargets[index] == renderTarget) {
    return;
  }

  m_state.renderTargets[index] = renderTarget;

  // Do a strong flush if the first render target is changed
  if (index == 0U) {
    considerFlush(GpuFlushType::kImplicitStrongHint, SwvkFrameFlush::kRenderTarget);
  } else {
    considerFlush(GpuFlushType::kImplicitWeakHint);
  }

  m_dirty.set(kFramebuffer);

  // Update tracking bitmasks
  const uint8t  OldAlphaSwizzle = m_rt_slot_tracking.hasAlphaSwizzle;
  const uint32t Bit             = 1U << index;
  uint32t       canBeSampled    = m_rt_slot_tracking.canBeSampled & ~Bit;
  uint32t       hasAlphaSwizzle = OldAlphaSwizzle & ~Bit;

  if (pTexture != nullptr) {
    // Update render target sampling usage bitmask for hazard tracking
    if (!pTexture->isNull() && renderTarget->getBaseTexture() != nullptr) {
      canBeSampled |= Bit;
    }

    // Update render target alpha swizzle bitmask if we need to fix up the alpha channel for XRGB
    // formats
    if (pTexture->getFormatMapping().swizzle.a == VK_COMPONENT_SWIZZLE_ONE) {
      hasAlphaSwizzle |= Bit;
    }

    if (pTexture->isAutomaticMip()) {
      pTexture->setNeedsMipGen(true);
    }
  }

  m_rt_slot_tracking = {
   .canBeSampled    = static_cast<uint8t>(canBeSampled),
   .hasAlphaSwizzle = static_cast<uint8t>(hasAlphaSwizzle),
  };

  // Update hazards now that the RT has changed
  updateActiveHazardsRt(kAllSlots);

  // The blend factors need to get adjusted to the swizzle
  if (OldAlphaSwizzle != m_rt_slot_tracking.hasAlphaSwizzle) {
    m_dirty.set(kBlendState);
  }

  if (index == 0U) {
    updateMainRenderTarget(pTexture);
  }
}

void D3D9DeviceEx::resetViewport(const D3D9Surface* renderTarget) {
  const VkExtent2D Extent =
    renderTarget != nullptr ? renderTarget->getSurfaceExtent() : VkExtent2D{};

  const D3DVIEWPORT9 Viewport = {
   .X      = 0U,
   .Y      = 0U,
   .Width  = Extent.width,
   .Height = Extent.height,
   .MinZ   = 0.0F,
   .MaxZ   = 1.0F,
  };

  const RECT ScissorRect = {
   .left   = 0,
   .top    = 0,
   .right  = static_cast<LONG>(Extent.width),
   .bottom = static_cast<LONG>(Extent.height),
  };

  if (m_state.viewport != Viewport) {
    m_dirty.set(kFfViewport, kPointScale, kViewportScissor);
    m_state.viewport = Viewport;
  }

  if (m_state.scissorRect != ScissorRect) {
    m_dirty.set(kViewportScissor);
    m_state.scissorRect = ScissorRect;
  }
}

void D3D9DeviceEx::updateMainRenderTarget(const D3D9CommonTexture* texture) {
  // Changing RT0 can disable ATOC and potentially enable alpha test, so we need to keep track of
  // the state
  updateAlphaToCoverageAndAlphaTest();

  if (texture != nullptr) [[likely]] {
    // We need to recalculate the alpha test precision for the potentially changed RT format.
    // Updating the precision is cheap, so there's no need to compare the previous format to the
    // new one.
    if (m_alpha_test_enabled) {
      m_dirty.set(kAlphaTestState);
    }

    // We need to update the multisample state to account for the changed sample mask
    const bool bValidSampleMask = texture->desc().multiSample
                                  > D3DMULTISAMPLE_NONMASKABLE
                                  && texture->getSampleCount()
                                  != VK_SAMPLE_COUNT_1_BIT;

    if (m_valid_sample_mask != bValidSampleMask) {
      m_valid_sample_mask = bValidSampleMask;
      m_dirty.set(kMultiSampleState);
    }
  } else {
    m_valid_sample_mask = false;
    m_dirty.set(kMultiSampleState, kAlphaTestState);
  }

  // FFPS may optimize out color ops if unused
  m_dirty.set(kFfPixelShader);

  // The game has one target with this format, which it binds along with the shadow map. It never
  // asks for anisotropic filtering of the cut-outs that it draws there, so they are left as they
  // are. All samplers may have to change.
  const bool bIsData = texture != nullptr && texture->desc().format == D3D9Format::kR32F;

  if (m_is_data_target != bIsData) {
    m_is_data_target = bIsData;

    if (getMinAnisotropy() != 0U || m_dlaa_lod_bias != 0.0F) {
      m_texture_slot_tracking.samplerStateDirty = (1U << kD3D9SamplerCount) - 1U;
    }
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetRenderTarget(DWORD               renderTargetIndex,
                                                     IDirect3DSurface9** ppRenderTarget)
  -> HRESULT {
  const auto Lock = lockDevice();

  initReturnPtr(ppRenderTarget);

  if (ppRenderTarget == nullptr || renderTargetIndex >= caps::kMaxSimultaneousRenderTargets)
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const Com<D3D9Surface, false>& surface = m_state.renderTargets[renderTargetIndex];

  if (surface == nullptr) {
    return D3DERR_NOTFOUND;
  }

  *ppRenderTarget = surface.ref();
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetDepthStencilSurface(IDirect3DSurface9* pNewZStencil)
  -> HRESULT {
  const auto   Lock     = lockDevice();

  D3D9Surface* pSurface = getSurface(pNewZStencil);

  if (pSurface != nullptr && !pSurface->getCommonTexture()->isDepthStencil()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (m_state.depthStencil == pSurface) {
    return D3D_OK;
  }

  considerFlush(GpuFlushType::kImplicitWeakHint);
  m_dirty.set(kFramebuffer);

  // Update depth bias if necessary
  const VkDepthBiasRepresentationEXT Representation =
    m_depth_bias_representation.depthBiasRepresentation;

  if (pSurface != nullptr && Representation != VK_DEPTH_BIAS_REPRESENTATION_FLOAT_EXT) {
    const float fScale = getDepthBufferRValue(
      pSurface->getCommonTexture()->getFormatMapping().format(),
      m_device->properties().core.properties.vendorID,
      m_depth_bias_representation.depthBiasExact != VK_FALSE,
      Representation == VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORCE_UNORM_EXT);

    if (m_depth_bias_scale != fScale) {
      m_depth_bias_scale = fScale;
      m_dirty.set(kDepthBias);
    }
  }

  m_state.depthStencil = pSurface;

  updateActiveHazardsDs(kAllSlots);

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetDepthStencilSurface(IDirect3DSurface9** ppZStencilSurface)
  -> HRESULT {
  const auto Lock = lockDevice();

  initReturnPtr(ppZStencilSurface);

  if (ppZStencilSurface == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (m_state.depthStencil == nullptr) {
    return D3DERR_NOTFOUND;
  }

  *ppZStencilSurface = m_state.depthStencil.ref();
  return D3D_OK;
}

// Transforms, viewport, material, lights and clip planes

auto STDMETHODCALLTYPE D3D9DeviceEx::SetTransform(D3DTRANSFORMSTATETYPE state,
                                                  const D3DMATRIX*      pMatrix) -> HRESULT {
  const uint32t Index = getTransformIndex(state);

  if (Index >= caps::kMaxTransforms) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  setStateTransform(Index, pMatrix);
  return D3D_OK;
}

void D3D9DeviceEx::setStateTransform(uint32t index, const D3DMATRIX* matrix) {
  const auto Lock = lockDevice();

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setStateTransform(index, matrix);
    return;
  }

  m_state.transforms[index] = convertMatrix(matrix);

  m_dirty.set(kFfVertexData);

  if (index == getTransformIndex(D3DTS_VIEW) || index >= getTransformIndex(worldMatrixState(0U))) {
    m_dirty.set(kFfVertexBlend);
  }

  if (index == getTransformIndex(D3DTS_PROJECTION)) {
    m_dirty.set(kFog);
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetTransform(D3DTRANSFORMSTATETYPE state, D3DMATRIX* pMatrix)
  -> HRESULT {
  const auto    Lock  = lockDevice();

  const uint32t Index = getTransformIndex(state);

  if (pMatrix == nullptr || Index >= caps::kMaxTransforms) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pMatrix = dakt::bit_cast<D3DMATRIX>(m_state.transforms[Index]);

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::MultiplyTransform(D3DTRANSFORMSTATETYPE type,
                                                       const D3DMATRIX*      value) -> HRESULT {
  const auto    Lock  = lockDevice();

  const uint32t Index = getTransformIndex(type);

  if (Index >= caps::kMaxTransforms) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Not recorded by state blocks. Fog depends on the projection as well, but upstream only looks at
  // it again after SetTransform.
  m_state.transforms[Index] = m_state.transforms[Index] * convertMatrix(value);

  m_dirty.set(kFfVertexData);

  if (Index == getTransformIndex(D3DTS_VIEW) || Index >= getTransformIndex(worldMatrixState(0U))) {
    m_dirty.set(kFfVertexBlend);
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetViewport(const D3DVIEWPORT9* pViewport) -> HRESULT {
  // The smallest depth range, used if the given one is empty
  constexpr float kMinDepthRange = 0.001F;

  const auto      Lock           = lockDevice();

  // Outright crashes on native, but let's be somewhat more elegant about it
  if (pViewport == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setViewport(*pViewport);
    return D3D_OK;
  }

  if (m_state.viewport == *pViewport) {
    return D3D_OK;
  }

  m_state.viewport = *pViewport;

  if (!(pViewport->MinZ < pViewport->MaxZ)) {
    m_state.viewport.MaxZ = pViewport->MinZ + kMinDepthRange;
  }

  m_dirty.set(kViewportScissor, kFfViewport, kPointScale);
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetViewport(D3DVIEWPORT9* pViewport) -> HRESULT {
  const auto Lock = lockDevice();

  if (pViewport == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pViewport = m_state.viewport;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetScissorRect(const RECT* pRect) -> HRESULT {
  const auto Lock = lockDevice();

  if (pRect == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setScissorRect(*pRect);
    return D3D_OK;
  }

  if (m_state.scissorRect == *pRect) {
    return D3D_OK;
  }

  m_state.scissorRect = *pRect;

  m_dirty.set(kViewportScissor);

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetScissorRect(RECT* pRect) -> HRESULT {
  const auto Lock = lockDevice();

  if (pRect == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pRect = m_state.scissorRect;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetMaterial(const D3DMATERIAL9* pMaterial) -> HRESULT {
  const auto Lock = lockDevice();

  if (pMaterial == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setMaterial(*pMaterial);
    return D3D_OK;
  }

  *m_state.material = *pMaterial;
  m_dirty.set(kFfVertexData);

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetMaterial(D3DMATERIAL9* pMaterial) -> HRESULT {
  const auto Lock = lockDevice();

  if (pMaterial == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pMaterial = *m_state.material;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetLight(DWORD index, const D3DLIGHT9* value) -> HRESULT {
  const auto Lock = lockDevice();

  if (value == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setLight(index, *value);
    return D3D_OK;
  }

  if (index >= m_state.lights.size()) {
    m_state.lights.resize(usize{index} + 1U);
  }

  D3D9LightState& light = m_state.lights[index];
  light.isValid         = true;
  light.light           = *value;

  if (light.isEnabled) {
    m_dirty.set(kFfVertexData);
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetLight(DWORD index, D3DLIGHT9* value) -> HRESULT {
  const auto Lock = lockDevice();

  if (value == nullptr || index >= m_state.lights.size() || !m_state.lights[index].isValid)
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *value = m_state.lights[index].light;
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::LightEnable(DWORD index, BOOL enable) -> HRESULT {
  const auto Lock    = lockDevice();

  const bool bEnable = enable != FALSE;

  if (shouldRecord()) [[unlikely]] {
    m_recorder->lightEnable(index, bEnable);
    return D3D_OK;
  }

  if (index >= m_state.lights.size()) [[unlikely]] {
    m_state.lights.resize(usize{index} + 1U);
  }

  D3D9LightState& light = m_state.lights[index];

  if (light.isEnabled == bEnable) {
    return D3D_OK;
  }

  light.isValid   = true;
  light.isEnabled = bEnable;

  m_dirty.set(kFfVertexData);
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetLightEnable(DWORD index, BOOL* pEnable) -> HRESULT {
  // Weird quirk but OK
  constexpr BOOL kEnabled = 128;

  const auto     Lock     = lockDevice();

  if (pEnable == nullptr || index >= m_state.lights.size() || !m_state.lights[index].isValid)
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pEnable = m_state.lights[index].isEnabled ? kEnabled : FALSE;
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetClipPlane(DWORD index, const float* pPlane) -> HRESULT {
  const auto Lock = lockDevice();

  if (pPlane == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Higher indexes will be capped to the last valid index
  const uint32t Index = dakt::min(uint32t{index}, caps::kMaxClipPlanes - 1U);

  D3D9ClipPlane plane;
  dakt::memcpy(plane.coeff.data(), pPlane, sizeof(plane.coeff));

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setClipPlane(Index, plane);
    return D3D_OK;
  }

  D3D9ClipPlane& current  = m_state.clipPlanes[Index];
  const bool     bChanged = current.coeff != plane.coeff;
  current                 = plane;

  if (bChanged && (m_state.renderStates[D3DRS_CLIPPLANEENABLE] & (1U << Index)) != 0U) {
    m_dirty.set(kClipPlanes);
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetClipPlane(DWORD index, float* pPlane) -> HRESULT {
  const auto Lock = lockDevice();

  if (pPlane == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Higher indexes will be capped to the last valid index
  const D3D9ClipPlane& plane =
    m_state.clipPlanes[dakt::min(uint32t{index}, caps::kMaxClipPlanes - 1U)];
  dakt::memcpy(pPlane, plane.coeff.data(), sizeof(plane.coeff));

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetClipStatus(const D3DCLIPSTATUS9* pClipStatus) -> HRESULT {
  const auto Lock = lockDevice();

  if (pClipStatus == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  m_state.clipStatus = *pClipStatus;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetClipStatus(D3DCLIPSTATUS9* pClipStatus) -> HRESULT {
  const auto Lock = lockDevice();

  if (pClipStatus == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pClipStatus = m_state.clipStatus;

  return D3D_OK;
}

// Render states

auto STDMETHODCALLTYPE D3D9DeviceEx::SetRenderState(D3DRENDERSTATETYPE state, DWORD value)
  -> HRESULT {
  const auto Lock = lockDevice();

  // Writes to states that do not exist succeed, only reading them is an error
  if (!isRenderState(state)) [[unlikely]] {
    return D3D_OK;
  }

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setRenderState(state, value);
    return D3D_OK;
  }

  DWORD&      current    = m_state.renderStates[state];
  const DWORD dwOldValue = current;

  if (value != dwOldValue) [[likely]] {
    current = value;

    m_dirty.set(getDirtyFlags(state));
    applyRenderState(state, dwOldValue, value);
  }

  return D3D_OK;
}

void D3D9DeviceEx::applyRenderState(D3DRENDERSTATETYPE state, DWORD oldValue, DWORD value) {
  const bool bToggled = isEnabled(oldValue) != isEnabled(value);

  switch (state) {
    case D3DRS_COLORWRITEENABLE:
      if (bToggled) {
        updateAnyColorWrites(0U);
      }
      break;

    case D3DRS_COLORWRITEENABLE1:
    case D3DRS_COLORWRITEENABLE2:
    case D3DRS_COLORWRITEENABLE3:
      if (bToggled) {
        updateAnyColorWrites(static_cast<uint32t>(state) - uint32t{D3DRS_COLORWRITEENABLE1} + 1U);
      }
      break;

    case D3DRS_ALPHATESTENABLE: updateAlphaToCoverageAndAlphaTest(); break;

    case D3DRS_BLENDFACTOR    : bindBlendFactor(); break;

    case D3DRS_MULTISAMPLEMASK:
      if (m_valid_sample_mask) {
        m_dirty.set(kMultiSampleState);
      }
      break;

    case D3DRS_ZENABLE:
    case D3DRS_ZWRITEENABLE:
      if (bToggled) {
        // The depth test or depth writes have been enabled or disabled => check for hazards
        if (m_state.depthStencil
            != nullptr
            && (state == D3DRS_ZENABLE || isEnabled(m_state.renderStates[D3DRS_ZENABLE]))) {
          updateActiveHazardsDs(kAllSlots);
        }

        m_dirty.set(kDepthStencilState);
      }
      break;

    case D3DRS_STENCILENABLE:
      if (bToggled) {
        m_dirty.set(kDepthStencilState);
      }
      break;

    case D3DRS_STENCILREF: bindDepthStencilReference(); break;

    case D3DRS_CLIPPLANEENABLE:
      if (bToggled) {
        m_dirty.set(kFfVertexData);
      }
      break;

    case D3DRS_ALPHAREF     : m_push_data.shared.alphaRef = static_cast<uint8t>(value); break;

    case D3DRS_TEXTUREFACTOR: m_push_data.ffps.textureFactor = value; break;

    case D3DRS_SPECULARENABLE:
      if (m_spec_data.setGlobalSpecular(isEnabled(value))) {
        m_dirty.set(kSpecializationEntries);
      }
      break;

    case D3DRS_POINTSIZE    : applyPointSize(value); break;

    case D3DRS_POINTSIZE_MIN: m_push_data.vs.pointSizeMin = encodePointSize(value); break;

    case D3DRS_POINTSIZE_MAX: m_push_data.vs.pointSizeMax = encodePointSize(value); break;

    case D3DRS_POINTSCALEENABLE:
    case D3DRS_POINTSPRITEENABLE:
      // Nothing to do here! This is handled in updatePointMode.
      break;

    case D3DRS_ADAPTIVETESS_X:
    case D3DRS_ADAPTIVETESS_Z:
    case D3DRS_ADAPTIVETESS_W: applyDepthBoundsState(state); break;

    case D3DRS_ADAPTIVETESS_Y: applyAdaptiveTessY(value); break;

    default:
      if (getDirtyFlags(state).isClear()) {
        // Once for each state
        static dakt::array<bool, kD3D9RenderStateCount> errorShown = {};

        if (!dakt::exchange(errorShown[state], true)) {
          dakt::ostringstream message;
          message << "D3D9DeviceEx::SetRenderState: Unhandled render state " << state;
          Logger::warn(message.str());
        }
      }
      break;
  }
}

void D3D9DeviceEx::applyPointSize(DWORD value) {
  const uint32t VendorId = m_adapter->getVendorId();
  const bool    bAmd     = isVendor(VendorId, SwvkGpuVendor::kAmd);

  // AMD's driver hack for ATOC, RESZ, INST and CENT (also supported on Nvidia)

  if (bAmd && (isValue(value, D3D9Format::kA2M1) || isValue(value, D3D9Format::kA2M0))) {
    updateAlphaToCoverageAndAlphaTest();
    return;
  }

  if (bAmd && value == kResolveZ) {
    resolveZ();
    return;
  }

  // Geometry instancing is supported by SM3, but ATI/AMD exposed this hack to retroactively enable
  // it on their SM2-capable hardware. It's essentially a no-op.
  if (bAmd && isValue(value, D3D9Format::kINST)) {
    return;
  }

  // Centroid (alternate pixel center) hack. Taken into account anyway, so yet another no-op.
  if (!isVendor(VendorId, SwvkGpuVendor::kIntel) && isValue(value, D3D9Format::kCENT)) {
    return;
  }

  m_push_data.vs.pointSize = encodePointSize(value);
  m_dirty.set(kPushDataVs);
}

void D3D9DeviceEx::applyAdaptiveTessY(DWORD value) {
  const uint32t VendorId = m_adapter->getVendorId();

  if (isVendor(VendorId, SwvkGpuVendor::kAmd)) {
    return;
  }

  // ATOC (Nvidia & Intel). Disabling both ATOC and SSAA is done using D3DFMT_UNKNOWN.
  if (isValue(value, D3D9Format::kATOC) || isValue(value, D3D9Format::kUnknown)) {
    updateAlphaToCoverageAndAlphaTest();
    return;
  }

  if (!isVendor(VendorId, SwvkGpuVendor::kNvidia)) {
    return;
  }

  // UE3 calls this MinimalNVIDIADriverShaderOptimization
  if (isValue(value, D3D9Format::kCOPM)) {
    static bool messageShown = false;

    if (!dakt::exchange(messageShown, true)) {
      Logger::info(
        "D3D9DeviceEx::SetRenderState: MinimalNVIDIADriverShaderOptimization is unsupported");
    }
  }

  if (isValue(value, D3D9Format::kSSAA)) {
    static bool messageShown = false;

    if (!dakt::exchange(messageShown, true)) {
      Logger::warn(
        "D3D9DeviceEx::SetRenderState: Transparency supersampling (SSAA) is unsupported");
    }
  }
}

void D3D9DeviceEx::applyDepthBoundsState(D3DRENDERSTATETYPE state) {
  // Nvidia specific depth bounds test hack
  const bool bEnabled = isVendor(m_adapter->getVendorId(), SwvkGpuVendor::kNvidia)
                        && isValue(m_state.renderStates[D3DRS_ADAPTIVETESS_X], D3D9Format::kNVDB);

  if (!bEnabled && !m_nvdb_enabled) {
    return;
  }

  m_dirty.set(kDepthBounds);

  if (isZTestEnabled()) {
    m_dirty.set(kFramebuffer);
  }

  // NVDB state changes happen on D3DRS_ADAPTIVETESS_X, whereas D3DRS_ADAPTIVETESS_Z and
  // D3DRS_ADAPTIVETESS_W are used to set the values for the depth bounds test
  if (state == D3DRS_ADAPTIVETESS_X) {
    m_nvdb_enabled = bEnabled;
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetRenderState(D3DRENDERSTATETYPE state, DWORD* pValue)
  -> HRESULT {
  const auto Lock = lockDevice();

  if (pValue == nullptr || !isRenderState(state)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const bool bReadable = state >= D3DRS_ZENABLE && state <= D3DRS_BLENDOPALPHA;
  *pValue              = bReadable ? m_state.renderStates[state] : 0U;

  return D3D_OK;
}

void D3D9DeviceEx::resolveZ() {
  const D3D9Surface* pSource = m_state.depthStencil.ptr();
  D3D9CommonTexture* pTarget = m_state.textures[0U].getCommonTexture();

  // A texture in system memory has no image
  if (pSource == nullptr || pTarget == nullptr || pTarget->getImage() == nullptr) [[unlikely]] {
    return;
  }

  const D3D9CommonTexture& source = *pSource->getCommonTexture();

  if (pTarget->getSampleCount() != VK_SAMPLE_COUNT_1_BIT) [[unlikely]] {
    Logger::warn("D3D9DeviceEx::ResolveZ: dstSampleCount != 1. Discarding.");
    return;
  }

  const D3D9VkFormatMapping SrcFormat = m_adapter->getFormatMapping(source.desc().format);
  const D3D9VkFormatMapping DstFormat = m_adapter->getFormatMapping(pTarget->desc().format);

  VkImageSubresource        srcSubresource =
    source.getSubresourceFromIndex(SrcFormat.aspect, pSource->getSubresource());
  VkImageSubresource       dstSubresource = pTarget->getSubresourceFromIndex(DstFormat.aspect, 0U);

  const VkImageAspectFlags Common         = dstSubresource.aspectMask & srcSubresource.aspectMask;

  if (Common != 0U) {
    // For depthStencil -> depth or depthStencil -> stencil copies, only copy the aspect that both
    // images support
    dstSubresource.aspectMask = Common;
    srcSubresource.aspectMask = Common;
  } else if (dstSubresource.aspectMask
             != VK_IMAGE_ASPECT_COLOR_BIT
             && srcSubresource.aspectMask
             != VK_IMAGE_ASPECT_COLOR_BIT) [[unlikely]] {
    Logger::error(str::format("D3D9DeviceEx::ResolveZ: Trying to blit from ",
                              SrcFormat.format(),
                              " (aspect ",
                              srcSubresource.aspectMask,
                              ") to ",
                              DstFormat.format(),
                              " (aspect ",
                              dstSubresource.aspectMask,
                              ")"));
    return;
  }

  const bool bResolve = source.getSampleCount() != VK_SAMPLE_COUNT_1_BIT;

  emitCs([cDstImage  = pTarget->getImage(),
          cSrcImage  = source.getImage(),
          cDstLayers = toLayers(dstSubresource),
          cSrcLayers = toLayers(srcSubresource),
          cResolve   = bResolve](SwvkContext* context) -> void {
    const VkExtent3D Extent = cDstImage->mipLevelExtent(cDstLayers.mipLevel);

    if (!cResolve) {
      context->copyImage(
        cDstImage, cDstLayers, VkOffset3D{}, cSrcImage, cSrcLayers, VkOffset3D{}, Extent);
      return;
    }

    // "The resolve operation copies the depth value from the *first sample only* into the resolved
    // depth stencil texture." (Advanced DX9 Capabilities for ATI Radeon Cards)
    context->resolveImage(cDstImage,
                          cSrcImage,
                          {
                           .srcSubresource = cSrcLayers,
                           .srcOffset      = {},
                           .dstSubresource = cDstLayers,
                           .dstOffset      = {},
                           .extent         = Extent,
                          },
                          cSrcImage->info().format,
                          VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
                          VK_RESOLVE_MODE_SAMPLE_ZERO_BIT);
  });

  pTarget->addStencilBits(source.getStencilBits());
  pTarget->markAllNeedReadback();
}

// State blocks

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateStateBlock(D3DSTATEBLOCKTYPE      type,
                                                      IDirect3DStateBlock9** ppSB) -> HRESULT {
  const auto Lock = lockDevice();

  // A state block can not be created while another is being recorded
  if (shouldRecord()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  initReturnPtr(ppSB);

  if (ppSB == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const D3D9StateBlockType Type = convertStateBlockType(type);

  if (Type == D3D9StateBlockType::kUnknown) [[unlikely]] {
    Logger::warn(str::format("D3D9DeviceEx::CreateStateBlock: Invalid state block type: ",
                             static_cast<uint32t>(type)));
    return D3DERR_INVALIDCALL;
  }

  *ppSB = makeCom<D3D9StateBlock>(this, Type).ref();
  incrementLosableCounter();

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::BeginStateBlock() -> HRESULT {
  const auto Lock = lockDevice();

  // Only one state block can be recorded at a given time
  if (shouldRecord()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  m_recorder = Com<D3D9StateBlock, false>(new D3D9StateBlock(this, D3D9StateBlockType::kNone));

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::EndStateBlock(IDirect3DStateBlock9** ppSB) -> HRESULT {
  const auto Lock = lockDevice();

  // Recording a state block can't end if recording hasn't been started
  if (ppSB == nullptr || !shouldRecord()) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *ppSB = m_recorder.ref();
  incrementLosableCounter();
  m_recorder = nullptr;

  return D3D_OK;
}

// Textures, texture stages and samplers

auto STDMETHODCALLTYPE D3D9DeviceEx::GetTexture(DWORD stage, IDirect3DBaseTexture9** ppTexture)
  -> HRESULT {
  const auto Lock = lockDevice();

  if (ppTexture == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  *ppTexture =
    isInvalidSampler(stage) ? nullptr : ref(m_state.textures[remapSamplerState(stage)].get());

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetTexture(DWORD stage, IDirect3DBaseTexture9* pTexture)
  -> HRESULT {
  if (!isInvalidSampler(stage)) [[likely]] {
    setStateTexture(remapSamplerState(stage), pTexture);
  }

  return D3D_OK;
}

void D3D9DeviceEx::setStateTexture(uint32t sampler, IDirect3DBaseTexture9* texture) {
  const auto Lock = lockDevice();

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setStateTexture(sampler, texture);
    return;
  }

  D3D9TextureBinding& binding = m_state.textures[sampler];

  if (binding.get() == texture) {
    return;
  }

  const uint32t            Bit     = 1U << sampler;
  auto*                    pObject = findObject<D3D9TextureObject>(texture);
  const D3D9CommonTexture* pOld    = binding.getCommonTexture();
  const D3D9CommonTexture* pNew    = pObject != nullptr ? pObject->getCommonTexture() : nullptr;
  const bool               bIsNull = pOld == nullptr || pNew == nullptr;

  // We need to check our ops and disable respective stages. Given we have transition from a null
  // resource to a valid resource or vice versa. If we either bind a new texture or unbind the old
  // one, we need to update the fixed function shader because we generate a different shader based
  // on whether each texture is bound.
  if (bIsNull && sampler < caps::kMaxTexturesPs) {
    m_dirty.set(kFfPixelShader);
  }

  // The sampler depends on this as well: cube maps have another address mode, and the rules for
  // anisotropic filtering differ, see makeSamplerKey
  if (isCube(pOld)
      != isCube(pNew)
      || isVolume(pOld)
      != isVolume(pNew)
      || hasMultipleMips(pOld)
      != hasMultipleMips(pNew)) [[unlikely]] {
    m_texture_slot_tracking.samplerStateDirty |= Bit;
  }

  // Look at the old texture before it is released, which may destroy it
  const DWORD dwCombinedUsage = getUsage(pOld) | getUsage(pNew);
  const bool  bFormatChanged  = bIsNull || pOld->desc().format != pNew->desc().format;

  binding.set(texture, pObject);

  m_texture_slot_tracking.textureDirty |= Bit;
  updateTextureBitmasks(sampler, dwCombinedUsage);

  // If the texture format changes and the corresponding sampler uses border colors, we may need to
  // update the border color swizzle
  if (bFormatChanged && samplerUsesBorderColor(sampler)) {
    m_texture_slot_tracking.samplerStateDirty |= Bit;
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetTextureStageState(DWORD                    stage,
                                                          D3DTEXTURESTAGESTATETYPE type,
                                                          DWORD* pValue) -> HRESULT {
  const auto Lock = lockDevice();

  if (pValue == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pValue = m_state.textureStages[clampStage(stage)][dakt::to_underlying(toStageState(type))];

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetTextureStageState(DWORD                    stage,
                                                          D3DTEXTURESTAGESTATETYPE type,
                                                          DWORD value) -> HRESULT {
  setStateTextureStageState(clampStage(stage), toStageState(type), value);
  return D3D_OK;
}

void D3D9DeviceEx::setStateTextureStageState(uint32t                   stage,
                                             D3D9TextureStageStateType type,
                                             DWORD                     value) {
  const auto Lock = lockDevice();

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setStateTextureStageState(stage, type, value);
    return;
  }

  DWORD& current = m_state.textureStages[stage][dakt::to_underlying(type)];

  if (current == value) [[unlikely]] {
    return;
  }

  current = value;
  m_dirty.set(getDirtyFlags(type));

  if (type == D3D9TextureStageStateType::kTextureTransformFlags) {
    const uint32t Bit                  = 1U << stage;
    m_texture_slot_tracking.projected &= ~Bit;

    if ((value & D3DTTFF_PROJECTED) != 0U) {
      m_texture_slot_tracking.projected |= Bit;
    }
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetSamplerState(DWORD               sampler,
                                                     D3DSAMPLERSTATETYPE type,
                                                     DWORD*              pValue) -> HRESULT {
  const auto Lock = lockDevice();

  if (pValue == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const bool bExists =
    !isInvalidSampler(sampler) && static_cast<uint32t>(type) < kD3D9SamplerStateCount;
  *pValue = bExists ? m_state.samplerStates[remapSamplerState(sampler)][type] : 0U;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetSamplerState(DWORD               sampler,
                                                     D3DSAMPLERSTATETYPE type,
                                                     DWORD               value) -> HRESULT {
  if (!isInvalidSampler(sampler) && static_cast<uint32t>(type) < kD3D9SamplerStateCount)
    [[likely]] {
    setStateSamplerState(remapSamplerState(sampler), type, value);
  }

  return D3D_OK;
}

void D3D9DeviceEx::setStateSamplerState(uint32t sampler, D3DSAMPLERSTATETYPE type, DWORD value) {
  const auto Lock = lockDevice();

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setStateSamplerState(sampler, type, value);
    return;
  }

  DWORD& current = m_state.samplerStates[sampler][type];

  if (current == value) {
    return;
  }

  current                                    = value;

  const uint32t Bit                          = 1U << sampler;

  m_texture_slot_tracking.samplerStateDirty |= Bit;

  if (type == D3DSAMP_SRGBTEXTURE && (m_texture_slot_tracking.bound & Bit) != 0U) {
    m_texture_slot_tracking.textureDirty |= Bit;
  }

  if (type == D3DSAMP_MIPMAPLODBIAS) [[unlikely]] {
    if (value == kFetch4On) [[unlikely]] {
      m_texture_slot_tracking.fetch4SamplerState |= Bit;
    } else if (value == kFetch4Off) [[unlikely]] {
      m_texture_slot_tracking.fetch4SamplerState &= ~Bit;
    }

    updateActiveFetch4(sampler);
  }

  if (type == D3DSAMP_MAGFILTER && (m_texture_slot_tracking.fetch4SamplerState & Bit) != 0U)
    [[unlikely]] {
    updateActiveFetch4(sampler);
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetPaletteEntries(UINT                paletteNumber,
                                                       const PALETTEENTRY* pEntries) -> HRESULT {
  const auto Lock = lockDevice();

  if (pEntries == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Direct3D 9 always updates all of a palette's 256 entries
  dakt::ranges::copy(dakt::span(pEntries, kD3D9PaletteEntryCount),
                     m_state.texturePalettes[paletteNumber].begin());

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetPaletteEntries(UINT paletteNumber, PALETTEENTRY* pEntries)
  -> HRESULT {
  const auto Lock = lockDevice();

  if (pEntries == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const auto Iter = m_state.texturePalettes.find(paletteNumber);

  if (Iter == m_state.texturePalettes.end()) [[unlikely]] {
    Logger::warn(
      str::format("D3D9DeviceEx::GetPaletteEntries: Invalid PaletteNumber: ", paletteNumber));
    return D3DERR_INVALIDCALL;
  }

  dakt::ranges::copy(Iter->second, dakt::span(pEntries, kD3D9PaletteEntryCount).begin());

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetCurrentTexturePalette(UINT paletteNumber) -> HRESULT {
  const auto Lock              = lockDevice();

  // Only stored: there are no formats with a palette
  m_state.texturePaletteNumber = paletteNumber;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetCurrentTexturePalette(UINT* paletteNumber) -> HRESULT {
  const auto Lock = lockDevice();

  if (paletteNumber == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *paletteNumber = m_state.texturePaletteNumber;

  return D3D_OK;
}

// Vertex processing

auto STDMETHODCALLTYPE D3D9DeviceEx::SetSoftwareVertexProcessing(BOOL bSoftware) -> HRESULT {
  // As on a device that was created with hardware vertex processing, the only kind there is
  return bSoftware != FALSE ? D3DERR_INVALIDCALL : D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetSoftwareVertexProcessing() -> BOOL {
  return FALSE;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetNPatchMode(float nSegments) -> HRESULT {
  const auto Lock        = lockDevice();

  m_state.nPatchSegments = nSegments;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetNPatchMode() -> float {
  const auto Lock = lockDevice();

  return m_state.nPatchSegments;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateVertexDeclaration(
  const D3DVERTEXELEMENT9* pVertexElements, IDirect3DVertexDeclaration9** ppDecl) -> HRESULT {
  // Stream of the end marker
  constexpr WORD kEndStream = 0xFFU;

  initReturnPtr(ppDecl);

  if (ppDecl == nullptr || pVertexElements == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // The application only tells the size with the end marker
  constexpr usize  kUnbounded = dakt::numeric_limits<ptrdifft>::max() / sizeof(D3DVERTEXELEMENT9);
  const dakt::span Elements(pVertexElements, kUnbounded);
  usize            count = 0U;

  while (Elements[count].Stream != kEndStream) {
    count++;
  }

  try {
    *ppDecl = makeCom<D3D9VertexDecl>(this, Elements.first(count)).ref();
    return D3D_OK;
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return D3DERR_INVALIDCALL;
  }
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetVertexDeclaration(IDirect3DVertexDeclaration9* pDecl)
  -> HRESULT {
  const auto Lock = lockDevice();

  auto*      pNew = findObject<D3D9VertexDecl>(pDecl);

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setVertexDeclaration(pNew);
    return D3D_OK;
  }

  const D3D9VertexDecl* pOld = m_state.vertexDecl.ptr();

  if (pNew == pOld) {
    return D3D_OK;
  }

  if (pNew
      == nullptr
      || pOld
      == nullptr
      || pNew->getFlags()
      != pOld->getFlags()
      || pNew->getTexcoordMask()
      != pOld->getTexcoordMask()) {
    m_dirty.set(kFfVertexData);
  }

  const bool bWasProgrammable = useProgrammableVs();

  m_state.vertexDecl          = pNew;

  const bool bIsProgrammable  = useProgrammableVs();

  if (bIsProgrammable != bWasProgrammable) [[unlikely]] {
    if (bIsProgrammable) {
      bindShader(D3D9ShaderType::kVertexShader, m_state.vertexShader->getCommonShader());
    } else {
      m_dirty.set(kFfVertexData);
      bindFfUbershader(D3D9ShaderType::kVertexShader);
    }
  }

  m_dirty.set(kInputLayout, kFog);
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetVertexDeclaration(IDirect3DVertexDeclaration9** ppDecl)
  -> HRESULT {
  const auto Lock = lockDevice();

  if (ppDecl == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *ppDecl = m_state.vertexDecl.ref();

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetFVF(DWORD fvf) -> HRESULT {
  const auto Lock = lockDevice();

  if (fvf == 0U) {
    return D3D_OK;
  }

  Com<D3D9VertexDecl, false>& decl = m_fvf_table[fvf];

  if (decl == nullptr) {
    decl = Com<D3D9VertexDecl, false>(new D3D9VertexDecl(this, fvf));
  }

  return SetVertexDeclaration(decl.ptr());
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetFVF(DWORD* pFVF) -> HRESULT {
  const auto Lock = lockDevice();

  if (pFVF == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pFVF = m_state.vertexDecl != nullptr ? m_state.vertexDecl->getFvf() : 0U;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetStreamSource(UINT                    streamNumber,
                                                     IDirect3DVertexBuffer9* pStreamData,
                                                     UINT                    offsetInBytes,
                                                     UINT                    stride) -> HRESULT {
  const auto Lock = lockDevice();

  if (streamNumber >= caps::kMaxStreams) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  D3D9VertexBufferBinding& binding = m_state.vertexBuffers[streamNumber];

  // More than a quarter of the calls of the game bind what is bound already, so look at the
  // interface before looking up the object
  const bool bIsBound              = binding.vertexBuffer.ptr() == pStreamData;
  auto* pBuffer = bIsBound ? binding.vertexBuffer.ptr() : findObject<D3D9VertexBuffer>(pStreamData);

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setStreamSource(streamNumber, pBuffer, offsetInBytes, stride);
    return D3D_OK;
  }

  if (binding.vertexBuffer == pBuffer) {
    if (pBuffer != nullptr && (binding.offset != offsetInBytes || binding.stride != stride)) {
      binding.offset = offsetInBytes;
      binding.stride = stride;

      bindVertexBufferRange(streamNumber);
    }

    return D3D_OK;
  }

  const auto          Bit       = static_cast<uint16t>(1U << streamNumber);
  const auto          Others    = static_cast<uint16t>(~Bit);
  D3D9VbSlotTracking& tracking  = m_vb_slot_tracking;

  tracking.uploadPerDraw       &= Others;
  tracking.needsUpload         &= Others;

  binding.vertexBuffer          = pBuffer;

  if (pBuffer == nullptr) {
    // D3D9 doesn't actually unbind any vertex buffer when passing null. Operation Flashpoint: Red
    // River relies on this behavior.
    tracking.bound &= Others;
    binding.offset  = 0U;
    binding.length  = 0U;
    binding.stride  = 0U;
    return D3D_OK;
  }

  const D3D9CommonBuffer& buffer  = pBuffer->getCommonBuffer();
  tracking.bound                 |= Bit;

  if (buffer.doPerDrawUpload()) {
    tracking.uploadPerDraw |= Bit;
  }

  if (buffer.needsUpload()) {
    tracking.needsUpload |= Bit;
  }

  binding.length = buffer.desc().size;
  binding.offset = offsetInBytes;
  binding.stride = stride;

  bindVertexBuffer(streamNumber);

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetStreamSource(UINT                     streamNumber,
                                                     IDirect3DVertexBuffer9** ppStreamData,
                                                     UINT*                    pOffsetInBytes,
                                                     UINT*                    pStride) -> HRESULT {
  const auto Lock = lockDevice();

  initReturnPtr(ppStreamData);

  if (pOffsetInBytes != nullptr) [[likely]] {
    *pOffsetInBytes = 0U;
  }

  if (pStride != nullptr) [[likely]] {
    *pStride = 0U;
  }

  if (ppStreamData
      == nullptr
      || pOffsetInBytes
      == nullptr
      || pStride
      == nullptr
      || streamNumber
      >= caps::kMaxStreams) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const D3D9VertexBufferBinding& binding = m_state.vertexBuffers[streamNumber];

  *ppStreamData                          = binding.vertexBuffer.ref();
  *pOffsetInBytes                        = binding.offset;
  *pStride                               = binding.stride;

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetStreamSourceFreq(UINT streamNumber, UINT setting)
  -> HRESULT {
  const auto Lock       = lockDevice();

  const bool bIndexed   = (setting & D3DSTREAMSOURCE_INDEXEDDATA) != 0U;
  const bool bInstanced = (setting & D3DSTREAMSOURCE_INSTANCEDATA) != 0U;

  // The first stream cannot be the one with the data of the instances
  if (streamNumber
      >= caps::kMaxStreams
      || setting
      == 0U
      || (bInstanced && (bIndexed || streamNumber == 0U))) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setStreamSourceFreq(streamNumber, setting);
    return D3D_OK;
  }

  const UINT uiOldSetting = dakt::exchange(m_state.streamFreq[streamNumber], setting);

  if (uiOldSetting == setting) {
    return D3D_OK;
  }

  const auto Bit = static_cast<uint16t>(1U << streamNumber);

  if (bInstanced) {
    m_vb_slot_tracking.instanced |= Bit;
  } else {
    m_vb_slot_tracking.instanced &= static_cast<uint16t>(~Bit);
  }

  // If both the previous and current setting are vertex data, the change only affects the instance
  // count, not the input layout
  if (((uiOldSetting | setting) & D3DSTREAMSOURCE_INSTANCEDATA) != 0U) {
    m_dirty.set(kInputLayout);
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetStreamSourceFreq(UINT streamNumber, UINT* pSetting)
  -> HRESULT {
  const auto Lock = lockDevice();

  if (streamNumber >= caps::kMaxStreams || pSetting == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *pSetting = m_state.streamFreq[streamNumber];

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetIndices(IDirect3DIndexBuffer9* pIndexData) -> HRESULT {
  const auto Lock = lockDevice();

  // As in SetStreamSource
  if (m_state.indices.ptr() == pIndexData && !shouldRecord()) {
    return D3D_OK;
  }

  auto* pBuffer = findObject<D3D9IndexBuffer>(pIndexData);

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setIndices(pBuffer);
    return D3D_OK;
  }

  if (m_state.indices == pBuffer) {
    return D3D_OK;
  }

  m_state.indices = pBuffer;

  // Don't unbind the buffer if the game sets a nullptr here. Operation Flashpoint Red River breaks
  // if we do that. EndScene will clean it up if necessary.
  if (pBuffer != nullptr) {
    bindIndices();
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetIndices(IDirect3DIndexBuffer9** ppIndexData) -> HRESULT {
  const auto Lock = lockDevice();

  if (ppIndexData == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *ppIndexData = m_state.indices.ref();

  return D3D_OK;
}

// Shaders

auto D3D9DeviceEx::createShaderModule(D3D9ShaderType            type,
                                      const DWORD*              function,
                                      dakt::span<const uint8t>& bytecode)
  -> dakt::optional<D3D9CommonShader> {
  if (function == nullptr) {
    return dakt::nullopt;
  }

  // The application does not tell the size, the shader ends with its end token
  constexpr usize                kUnbounded = dakt::numeric_limits<ptrdifft>::max();
  const dakt::span<const uint8t> Unbounded(
    static_cast<const uint8t*>(static_cast<const void*>(function)), kUnbounded);

  const D3D9ShaderAnalysis Analysis(dxbc_spv::util::ByteReader(Unbounded), false);

  if (!Analysis) {
    Logger::error("CreateShaderModule: Shader analysis prepass failed");
    return dakt::nullopt;
  }

  const dxbc_spv::sm3::ShaderInfo Info    = Analysis.getShaderInfo();
  const bool                      bVertex = type == D3D9ShaderType::kVertexShader;

  if (Info.getType()
      != (bVertex ? dxbc_spv::sm3::ShaderType::kVertex : dxbc_spv::sm3::ShaderType::kPixel))
    [[unlikely]] {
    Logger::error("CreateShaderModule: Bytecode does not match shader stage");
    return dakt::nullopt;
  }

  const dxbc_spv::sm3::ShaderVersion Version = Info.getVersion();

  if (!isSupportedVersion(type, Version, m_options.shaderModel)) [[unlikely]] {
    Logger::error(str::format("CreateShaderModule: Unsupported ",
                              bVertex ? "VS" : "PS",
                              " version ",
                              Version.major,
                              ".",
                              Version.minor));
    return dakt::nullopt;
  }

  // Native rejects two shaders of the game here, which define c304
  const char* szError = bVertex
                          ? checkVertexShaderConstants(Analysis.getImmediateConstants())
                          : checkPixelShaderConstants(Analysis.getImmediateConstants(), Version);

  if (szError != nullptr) [[unlikely]] {
    // Not an error of ours: the game goes on without these shaders, as it does with native
    Logger::info(str::format("CreateShaderModule: rejected as native does: ", szError));
    return dakt::nullopt;
  }

  bytecode                             = Unbounded.first(Analysis.getLength());

  const D3D9ShaderCreateInfo CreateInfo = {
   .irCreateInfo  = {.options           = m_backend_shader_options,
                     .flatShadingInputs = Analysis.getFlatShadingMask()},
   .shaderOptions = m_shader_options,
  };

  const int64t     Start  = SwvkFrameLog::now();
  D3D9CommonShader shader = m_shader_modules.getShaderModule(
    *m_device, computeShaderKey(type, bytecode, m_shader_options), Analysis, CreateInfo, bytecode);

  if (SwvkFrameDiagnostics* pDiagnostics = m_device->diagnostics(); pDiagnostics != nullptr)
    [[unlikely]] {
    pDiagnostics->addEvent(
      SwvkFrameEvent::kShader, Start, bytecode.size(), shader.getShader()->debugName());
  }

  return shader;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateVertexShader(const DWORD*             pFunction,
                                                        IDirect3DVertexShader9** ppShader)
  -> HRESULT {
  // CreateVertexShader does not init the return ptr unlike CreatePixelShader
  if (ppShader == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  dakt::span<const uint8t>         bytecode;
  dakt::optional<D3D9CommonShader> shader =
    createShaderModule(D3D9ShaderType::kVertexShader, pFunction, bytecode);

  if (!shader) {
    return D3DERR_INVALIDCALL;
  }

  *ppShader = makeCom<D3D9VertexShader>(this, *dakt::move(shader), bytecode).ref();
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreatePixelShader(const DWORD*            pFunction,
                                                       IDirect3DPixelShader9** ppShader)
  -> HRESULT {
  initReturnPtr(ppShader);

  if (ppShader == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  dakt::span<const uint8t>         bytecode;
  dakt::optional<D3D9CommonShader> shader =
    createShaderModule(D3D9ShaderType::kPixelShader, pFunction, bytecode);

  if (!shader) {
    return D3DERR_INVALIDCALL;
  }

  *ppShader = makeCom<D3D9PixelShader>(this, *dakt::move(shader), bytecode).ref();
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetVertexShader(IDirect3DVertexShader9* pShader) -> HRESULT {
  const auto Lock = lockDevice();

  auto*      pNew = findObject<D3D9VertexShader>(pShader);

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setVertexShader(pNew);
    return D3D_OK;
  }

  if (m_state.vertexShader == pNew) {
    return D3D_OK;
  }

  replaceShader(getConstantSet(D3D9ShaderType::kVertexShader),
                getCommonShader(m_state.vertexShader),
                getCommonShader(pNew));

  const bool bWasProgrammable = useProgrammableVs();

  m_state.vertexShader        = pNew;

  if (useProgrammableVs()) {
    bindShader(D3D9ShaderType::kVertexShader, pNew->getCommonShader());
  } else if (bWasProgrammable) {
    m_dirty.set(kFfVertexData);
    bindFfUbershader(D3D9ShaderType::kVertexShader);
  }

  m_dirty.set(kInputLayout, kFog);
  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetVertexShader(IDirect3DVertexShader9** ppShader) -> HRESULT {
  const auto Lock = lockDevice();

  if (ppShader == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *ppShader = m_state.vertexShader.ref();

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetPixelShader(IDirect3DPixelShader9* pShader) -> HRESULT {
  const auto Lock = lockDevice();

  auto*      pNew = findObject<D3D9PixelShader>(pShader);

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setPixelShader(pNew);
    return D3D_OK;
  }

  if (m_state.pixelShader == pNew) {
    return D3D_OK;
  }

  replaceShader(getConstantSet(D3D9ShaderType::kPixelShader),
                getCommonShader(m_state.pixelShader),
                getCommonShader(pNew));

  const D3D9ShaderMasks OldMasks = psShaderMasks();

  m_state.pixelShader            = pNew;

  const D3D9ShaderMasks NewMasks = psShaderMasks();

  if (pNew != nullptr) {
    const D3D9CommonShader& shader = pNew->getCommonShader();
    bindShader(D3D9ShaderType::kPixelShader, shader);

    if (m_spec_data.setPsShaderModel(shader.getInfo().getVersion().major)) {
      m_dirty.set(kSpecializationEntries);
    }
  } else {
    m_spec_data.setPsShaderModel(0U);

    m_dirty.set(kFfPixelShader, kSpecializationEntries);

    bindFfUbershader(D3D9ShaderType::kPixelShader);
  }

  // Check whether the color output mask or the mask of the used samplers forces us to deal with
  // hazards in a different way
  const uint32t SamplerMask     = OldMasks.samplerMask | NewMasks.samplerMask;
  const bool    bSamplersChange = OldMasks.samplerMask != NewMasks.samplerMask;

  if (bSamplersChange || OldMasks.rtMask != NewMasks.rtMask) [[likely]] {
    updateActiveHazardsRt(SamplerMask);
  }

  if (bSamplersChange) [[likely]] {
    updateActiveHazardsDs(SamplerMask);
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetPixelShader(IDirect3DPixelShader9** ppShader) -> HRESULT {
  const auto Lock = lockDevice();

  if (ppShader == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  *ppShader = m_state.pixelShader.ref();

  return D3D_OK;
}

// Shader constants

template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType, typename T>
auto D3D9DeviceEx::setShaderConstants(UINT startRegister, const T* constantData, UINT count)
  -> HRESULT {
  const auto Lock = lockDevice();

  if (!isValidRegisterRange<ShaderType, ConstantType>(startRegister, count)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Clamp count to the maximum that we are going to access in shaders
  const uint32t Count = clampRegisterCount<ShaderType, ConstantType>(startRegister, count);

  if (Count == 0U) [[unlikely]] {
    return D3D_OK;
  }

  if (constantData == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (shouldRecord()) [[unlikely]] {
    m_recorder->setShaderConstants<ShaderType, ConstantType>(startRegister, constantData, Count);
    return D3D_OK;
  }

  // Only mark constants as dirty if any of the actual data has changed
  if (!updateStateConstants<ShaderType, ConstantType>(m_state, startRegister, constantData, Count))
    [[unlikely]] {
    return D3D_OK;
  }

  D3D9ConstantSets& constants = getConstantSet(ShaderType);

  // Check whether the constant range has any effect on the bound shader. Booleans are passed in
  // specialization constants, which every draw checks.
  if constexpr (ConstantType == D3D9ConstantType::kFloat) {
    constants.dirty = constants.dirty || startRegister < constants.shaderConstantsInfo.floatLimit;

    // Also update the dynamic float count for vertex shaders, which is used to reduce the number
    // of constants copied with dynamic indexing
    if constexpr (ShaderType == D3D9ShaderType::kVertexShader) {
      constants.changedFloatCount = dakt::max(constants.changedFloatCount, startRegister + Count);
    }
  } else if constexpr (ConstantType == D3D9ConstantType::kInt) {
    constants.dirty = constants.dirty || startRegister < constants.shaderConstantsInfo.intCount;
  }

  return D3D_OK;
}

template <D3D9ShaderType ShaderType, D3D9ConstantType ConstantType, typename T>
auto D3D9DeviceEx::getShaderConstants(UINT startRegister, T* constantData, UINT count) const
  -> HRESULT {
  if (!isValidRegisterRange<ShaderType, ConstantType>(startRegister, count)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const uint32t Count = clampRegisterCount<ShaderType, ConstantType>(startRegister, count);

  if (Count == 0U) {
    return D3D_OK;
  }

  if (constantData == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  const auto& constants = [this]() -> const auto& {
    if constexpr (ShaderType == D3D9ShaderType::kVertexShader) {
      return *m_state.vsConsts;
    } else {
      return *m_state.psConsts;
    }
  }();

  if constexpr (ConstantType == D3D9ConstantType::kFloat) {
    dakt::memcpy(constantData, &constants.fConsts[startRegister], Count * sizeof(Vector4));
  } else if constexpr (ConstantType == D3D9ConstantType::kInt) {
    dakt::memcpy(constantData, &constants.iConsts[startRegister], Count * sizeof(Vector4i));
  } else {
    const uint32t Bits   = constants.bConsts[0] >> startRegister;
    const auto    Values = dakt::span(constantData, Count);

    for (uint32t i = 0U; i < Count; i++) {
      Values[i] = ((Bits >> i) & 1U) != 0U ? TRUE : FALSE;
    }
  }

  return D3D_OK;
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetVertexShaderConstantF(UINT         startRegister,
                                                              const float* pConstantData,
                                                              UINT vector4fCount) -> HRESULT {
  return setShaderConstants<D3D9ShaderType::kVertexShader, D3D9ConstantType::kFloat>(
    startRegister, pConstantData, vector4fCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetVertexShaderConstantF(UINT   startRegister,
                                                              float* pConstantData,
                                                              UINT   vector4fCount) -> HRESULT {
  const auto Lock = lockDevice();
  return getShaderConstants<D3D9ShaderType::kVertexShader, D3D9ConstantType::kFloat>(
    startRegister, pConstantData, vector4fCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetVertexShaderConstantI(UINT       startRegister,
                                                              const int* pConstantData,
                                                              UINT       vector4iCount) -> HRESULT {
  return setShaderConstants<D3D9ShaderType::kVertexShader, D3D9ConstantType::kInt>(
    startRegister, pConstantData, vector4iCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetVertexShaderConstantI(UINT startRegister,
                                                              int* pConstantData,
                                                              UINT vector4iCount) -> HRESULT {
  const auto Lock = lockDevice();
  return getShaderConstants<D3D9ShaderType::kVertexShader, D3D9ConstantType::kInt>(
    startRegister, pConstantData, vector4iCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetVertexShaderConstantB(UINT        startRegister,
                                                              const BOOL* pConstantData,
                                                              UINT        boolCount) -> HRESULT {
  return setShaderConstants<D3D9ShaderType::kVertexShader, D3D9ConstantType::kBool>(
    startRegister, pConstantData, boolCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetVertexShaderConstantB(UINT  startRegister,
                                                              BOOL* pConstantData,
                                                              UINT  boolCount) -> HRESULT {
  const auto Lock = lockDevice();
  return getShaderConstants<D3D9ShaderType::kVertexShader, D3D9ConstantType::kBool>(
    startRegister, pConstantData, boolCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetPixelShaderConstantF(UINT         startRegister,
                                                             const float* pConstantData,
                                                             UINT vector4fCount) -> HRESULT {
  return setShaderConstants<D3D9ShaderType::kPixelShader, D3D9ConstantType::kFloat>(
    startRegister, pConstantData, vector4fCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetPixelShaderConstantF(UINT   startRegister,
                                                             float* pConstantData,
                                                             UINT   vector4fCount) -> HRESULT {
  const auto Lock = lockDevice();
  return getShaderConstants<D3D9ShaderType::kPixelShader, D3D9ConstantType::kFloat>(
    startRegister, pConstantData, vector4fCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetPixelShaderConstantI(UINT       startRegister,
                                                             const int* pConstantData,
                                                             UINT       vector4iCount) -> HRESULT {
  return setShaderConstants<D3D9ShaderType::kPixelShader, D3D9ConstantType::kInt>(
    startRegister, pConstantData, vector4iCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetPixelShaderConstantI(UINT startRegister,
                                                             int* pConstantData,
                                                             UINT vector4iCount) -> HRESULT {
  const auto Lock = lockDevice();
  return getShaderConstants<D3D9ShaderType::kPixelShader, D3D9ConstantType::kInt>(
    startRegister, pConstantData, vector4iCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::SetPixelShaderConstantB(UINT        startRegister,
                                                             const BOOL* pConstantData,
                                                             UINT        boolCount) -> HRESULT {
  return setShaderConstants<D3D9ShaderType::kPixelShader, D3D9ConstantType::kBool>(
    startRegister, pConstantData, boolCount);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::GetPixelShaderConstantB(UINT  startRegister,
                                                             BOOL* pConstantData,
                                                             UINT  boolCount) -> HRESULT {
  const auto Lock = lockDevice();
  return getShaderConstants<D3D9ShaderType::kPixelShader, D3D9ConstantType::kBool>(
    startRegister, pConstantData, boolCount);
}

void D3D9DeviceEx::setVertexBoolBitfield(uint32t index, uint32t mask, uint32t bits) noexcept {
  uint32t& dword = m_state.vsConsts->bConsts[index];
  dword          = (dword & ~mask) | (bits & mask);
}

void D3D9DeviceEx::setPixelBoolBitfield(uint32t index, uint32t mask, uint32t bits) noexcept {
  uint32t& dword = m_state.psConsts->bConsts[index];
  dword          = (dword & ~mask) | (bits & mask);
}

void D3D9DeviceEx::updateShaderConstants(D3D9ShaderType type) {
  D3D9ConstantSets& constants = getConstantSet(type);

  if (!constants.dirty) {
    return;
  }

  const bool              bVertex = type == D3D9ShaderType::kVertexShader;
  const D3D9CommonShader& shader =
    bVertex ? m_state.vertexShader->getCommonShader() : m_state.pixelShader->getCommonShader();

  const D3D9ConstantBufferCopy&   layout = *shader.getConstantLayout();
  const D3D9ConstantBufferLayout& floats = layout.getLayout(D3D9ConstantType::kFloat);

  // Dynamic indexing is only a thing in VS, so nope out on the PS path
  const uint32t DynamicFloatCount =
    bVertex ? floats.computeConstantCount(
                dakt::min(constants.changedFloatCount, constants.shaderConstantsInfo.floatLimit))
            : 0U;
  const bool bDynamic                 = bVertex && floats.isDynamicallyIndexed();

  // Compute amount of storage required for each constant type
  const D3D9ConstantBufferSizes Sizes = layout.getAllocationSizes(DynamicFloatCount);
  const uint32t StaticSize = Sizes.intBufferSize + (bDynamic ? 0U : Sizes.floatBufferSize);

  D3D9ConstantBufferCopyArgs args;
  args.flushNan = m_options.d3d9FloatEmulation == D3D9FloatEmulation::kEnabled;

  if (bVertex) {
    args.constFloatApi = m_state.vsConsts->fConsts;
    args.constIntApi   = m_state.vsConsts->iConsts;
  } else {
    args.constFloatApi = m_state.psConsts->fConsts;
    args.constIntApi   = m_state.psConsts->iConsts;
  }

  if (StaticSize != 0U) {
    // Statically indexed constants. What is left behind the last ones is cleared, so that we always
    // write full cache lines.
    dakt::span<dakt::byte> memory =
      getConstantBuffer(bVertex ? D3D9ConstantBufferIndex::kVsStaticConstants
                                : D3D9ConstantBufferIndex::kPsStaticConstants)
        .alloc(StaticSize);
    D3D9ConstantBufferCopyArgs staticArgs = args;

    if (!bDynamic) {
      staticArgs.floatBuffer = memory.first(Sizes.floatBufferSize);
      memory                 = memory.subspan(Sizes.floatBufferSize);
    }

    staticArgs.intBuffer = memory.first(Sizes.intBufferSize);
    dakt::ranges::fill(memory.subspan(Sizes.intBufferSize), dakt::byte{0U});

    layout.copyConstantData(staticArgs);
  }

  if (bDynamic && Sizes.floatBufferSize != 0U) {
    // Over-allocate buffer by one constant so that we always have at least one entry that reads
    // zeroes. The copy clears everything behind the constants.
    args.floatBuffer        = getConstantBuffer(D3D9ConstantBufferIndex::kVsDynamicConstants)
                                .alloc(Sizes.floatBufferSize + sizeof(Vector4));
    args.floatConstantCount = DynamicFloatCount;

    layout.copyConstantData(args);

    // Pass float count to vertex shader
    if (m_push_data.vs.floatCount != DynamicFloatCount) {
      m_push_data.vs.floatCount = static_cast<uint16t>(DynamicFloatCount);
      m_dirty.set(kPushDataVs);
    }
  }

  constants.dirty = false;
}

// Queries

auto D3D9DeviceEx::supportsVCacheQuery() const noexcept -> bool {
  return isVendor(m_adapter->getVendorId(), SwvkGpuVendor::kNvidia);
}

auto STDMETHODCALLTYPE D3D9DeviceEx::CreateQuery(D3DQUERYTYPE type, IDirect3DQuery9** ppQuery)
  -> HRESULT {
  const HRESULT Support = D3D9Query::checkSupport(*this, type);

  // Without an output, this only asks whether the type is supported
  if (ppQuery == nullptr || Support != D3D_OK) {
    return Support;
  }

  try {
    *ppQuery = makeCom<D3D9Query>(this, type).ref();
    return D3D_OK;
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return D3DERR_NOTAVAILABLE;
  }
}

void D3D9DeviceEx::beginQuery(D3D9Query& query) {
  const auto Lock = lockDevice();

  emitCs([cQuery = Com<D3D9Query, false>(&query)](SwvkContext* context) -> void {
    cQuery->begin(*context);
  });
}

void D3D9DeviceEx::endQuery(D3D9Query& query) {
  const auto Lock = lockDevice();

  emitCs([cQuery = Com<D3D9Query, false>(&query)](SwvkContext* context) -> void {
    cQuery->end(*context);
  });

  query.notifyEnd();

  if (query.isEvent()) [[unlikely]] {
    if (query.isStalling()) {
      executeFlush(false);
    } else {
      considerFlush(GpuFlushType::kImplicitStrongHint);
    }
  } else if (query.isStalling()) {
    considerFlush(GpuFlushType::kImplicitWeakHint);
  }
}

// Tracking

void D3D9DeviceEx::updateAnyColorWrites(uint32t index) {
  // Writes to a render target have been enabled => check for hazards
  updateActiveHazardsRt(kAllSlots);

  // Writes to render target 0 have been enabled and the RT might not be bound due to the 1x1 hack
  if (index == 0U && m_state.depthStencil != nullptr) {
    m_dirty.set(kFramebuffer);
  }
}

void D3D9DeviceEx::updateTextureBitmasks(uint32t sampler, DWORD combinedUsage) {
  D3D9TextureSlotTracking& tracking  = m_texture_slot_tracking;
  const uint32t            Bit       = 1U << sampler;

  tracking.rtUsage                  &= ~Bit;
  tracking.dsUsage                  &= ~Bit;
  tracking.bound                    &= ~Bit;
  tracking.needsUpload              &= ~Bit;
  tracking.needsMipGen              &= ~Bit;

  D3D9CommonTexture* pTexture        = m_state.textures[sampler].getCommonTexture();
  m_bound_textures[sampler]          = pTexture;

  if (sampler < caps::kMaxTexturesPs) [[likely]] {
    // There are 3 texture types, so we need 2 bits
    constexpr uint32t kTypeMask = 0b11U;
    const uint32t     Offset    = sampler * 2U;
    const uint32t Type   = pTexture != nullptr
                             ? static_cast<uint32t>(pTexture->getType()) - uint32t{D3DRTYPE_TEXTURE}
                             : 0U;

    // In fixed function shaders and SM < 2 we put the type mask into a spec constant to select the
    // used sampler type
    tracking.textureType = (tracking.textureType & ~(kTypeMask << Offset)) | (Type << Offset);
  }

  if (pTexture != nullptr) [[likely]] {
    const auto Set = [Bit](uint32t& mask, bool value) -> void { mask |= value ? Bit : 0U; };

    Set(tracking.bound, true);
    Set(tracking.rtUsage, pTexture->isRenderTarget());
    Set(tracking.dsUsage, pTexture->isDepthStencil());
    Set(tracking.needsUpload, pTexture->needsAnyUpload());
    Set(tracking.needsMipGen, pTexture->needsMipGen());

    // Update shadow sampler mask
    if (((tracking.depth & Bit) != 0U) != pTexture->isShadow()) {
      tracking.depth             ^= Bit;
      tracking.samplerStateDirty |= Bit;
    }

    // Update dref clamp mask
    tracking.drefClamp &= ~Bit;
    Set(tracking.drefClamp, pTexture->isUpgradedToD32f());
  }

  // Without a texture only if it was active, and with one only if it is wanted
  if (((pTexture != nullptr ? tracking.fetch4SamplerState : tracking.fetch4) & Bit) != 0U)
    [[unlikely]] {
    updateActiveFetch4(sampler);
  }

  if ((combinedUsage & D3DUSAGE_RENDERTARGET) != 0U) [[unlikely]] {
    updateActiveHazardsRt(Bit);
  } else {
    tracking.hazardRt             &= ~Bit;
    tracking.unresolvableHazardRt &= ~Bit;
  }

  if ((combinedUsage & D3DUSAGE_DEPTHSTENCIL) != 0U) [[unlikely]] {
    updateActiveHazardsDs(Bit);
  } else {
    tracking.hazardDs             &= ~Bit;
    tracking.unresolvableHazardDs &= ~Bit;
  }
}

void D3D9DeviceEx::updateActiveHazardsRt(uint32t texMask) {
  D3D9TextureSlotTracking& tracking         = m_texture_slot_tracking;
  const uint32t            OldHazards       = tracking.hazardRt;
  const uint32t            OldUnresolvable  = tracking.unresolvableHazardRt;
  const D3D9ShaderMasks    Masks            = psShaderMasks();

  tracking.hazardRt                        &= ~texMask;
  tracking.unresolvableHazardRt            &= ~texMask;

  for (uint32t rtIndex = 0U; rtIndex < caps::kMaxSimultaneousRenderTargets; rtIndex++) {
    if ((m_rt_slot_tracking.canBeSampled & (1U << rtIndex)) == 0U) {
      continue;
    }

    const D3D9Surface& surface = *m_state.renderTargets[rtIndex].ptr();

    // HACK: Don't mark for hazards if we aren't rendering to mip 0! Some games use screenspace
    // passes like this for blurring. Sampling from mip 0 (texture) -> mip 1 (rt) and we'd trigger
    // the hazard path otherwise which is unnecessary, and would shove us into GENERAL and emitting
    // readback barriers.
    if (surface.getMipLevel() != 0U) {
      continue;
    }

    const bool bWritten = (Masks.rtMask & (1U << rtIndex))
                          != 0U
                          && isEnabled(m_state.renderStates[colorWriteIndex(rtIndex)]);

    for (const uint32t Sampler : bit::BitMask(texMask & tracking.rtUsage)) {
      const uint32t Bit = 1U << Sampler;

      if (surface.getBaseTexture() != m_state.textures[Sampler].get()) [[likely]] {
        continue;
      }

      const bool bSampled = (Masks.samplerMask & Bit) != 0U;

      // If the shader doesn't actually use the texture, keep it marked as a hazard to avoid
      // spilling the render pass over and over again because of shader changes
      if (!bSampled && (bWritten || (OldHazards & Bit) == 0U)) [[unlikely]] {
        continue;
      }

      // We can resolve the hazard by unbinding the RT
      tracking.hazardRt |= Bit;

      // Unless the texture is really used and written to. Then we have to bind the RT, so we need
      // FEEDBACK_LOOP_LAYOUT.
      if (bSampled && bWritten) [[unlikely]] {
        tracking.unresolvableHazardRt |= Bit;
      }
    }
  }

  // Only dirty the framebuffer if we need to make changes for a new hazard
  if (tracking.hazardRt != OldHazards || tracking.unresolvableHazardRt != OldUnresolvable)
    [[unlikely]] {
    m_dirty.set(kFramebuffer);
  }
}

void D3D9DeviceEx::updateActiveHazardsDs(uint32t texMask) {
  D3D9TextureSlotTracking& tracking         = m_texture_slot_tracking;
  const uint32t            OldHazards       = tracking.hazardDs;
  const uint32t            OldUnresolvable  = tracking.unresolvableHazardDs;

  tracking.hazardDs                        &= ~texMask;
  tracking.unresolvableHazardDs            &= ~texMask;

  // Does not dirty the framebuffer if there was a hazard before. Whoever changes the surface does.
  if (m_state.depthStencil == nullptr || m_state.depthStencil->getBaseTexture() == nullptr) {
    return;
  }

  const D3D9ShaderMasks Masks    = psShaderMasks();
  const bool            bWritten = isEnabled(m_state.renderStates[D3DRS_ZENABLE])
                                   && isEnabled(m_state.renderStates[D3DRS_ZWRITEENABLE]);

  for (const uint32t Sampler : bit::BitMask(texMask & tracking.dsUsage)) {
    const uint32t Bit = 1U << Sampler;

    if (m_state.depthStencil->getBaseTexture() != m_state.textures[Sampler].get()) [[likely]] {
      continue;
    }

    const bool bSampled = (Masks.samplerMask & Bit) != 0U;

    // Don't mark it as a hazard if the current shader doesn't actually sample it but we need to
    // render to it. If the shader doesn't actually sample the texture, we don't render to it and it
    // was a hazard before, keep it marked as a hazard to avoid spilling the render pass over and
    // over again because of shader changes.
    if (!bSampled && (bWritten || (OldHazards & Bit) == 0U)) [[unlikely]] {
      continue;
    }

    tracking.hazardDs |= Bit;

    // The hazard can be resolved by binding it as READONLY, unless it is written to. Then we have
    // to bind the DS as writable, so we need FEEDBACK_LOOP_LAYOUT.
    if (bSampled && bWritten) [[unlikely]] {
      tracking.unresolvableHazardDs |= Bit;
    }
  }

  // Only dirty the framebuffer if we need to make changes for a new hazard
  if (tracking.hazardDs != OldHazards || tracking.unresolvableHazardDs != OldUnresolvable)
    [[unlikely]] {
    m_dirty.set(kFramebuffer);
  }
}

void D3D9DeviceEx::updateActiveFetch4(uint32t sampler) {
  D3D9TextureSlotTracking& tracking = m_texture_slot_tracking;
  const uint32t            Bit      = 1U << sampler;

  const D3D9CommonTexture* pTexture = m_state.textures[sampler].getCommonTexture();

  const bool               bActive  = (tracking.fetch4SamplerState & Bit)
                                      != 0U
                                      && pTexture
                                      != nullptr
                                      && pTexture->supportsFetch4()
                                      && m_state.samplerStates[sampler][D3DSAMP_MAGFILTER]
                                      == D3DTEXF_POINT;

  tracking.fetch4                   = bActive ? tracking.fetch4 | Bit : tracking.fetch4 & ~Bit;
}

void D3D9DeviceEx::updateAlphaToCoverageAndAlphaTest() {
  const D3D9RenderStates& states     = *m_state.renderStates;
  const bool              bAlphaTest = isEnabled(states[D3DRS_ALPHATESTENABLE]);

  // The AMD ATOC enable state or the Nvidia ATOC enable state with alpha test enabled (also
  // supported by Intel) could potentially enable ATOC overall
  const bool bRequested =
    isVendor(m_adapter->getVendorId(), SwvkGpuVendor::kAmd)
      ? isValue(states[D3DRS_POINTSIZE], D3D9Format::kA2M1)
      : isValue(states[D3DRS_ADAPTIVETESS_Y], D3D9Format::kATOC) && bAlphaTest;

  // Check sample count of RT 0
  const bool bMultisampled    = m_state.renderTargets[0]
                                != nullptr
                                && m_state.renderTargets[0]->getCommonTexture()->getSampleCount()
                                != VK_SAMPLE_COUNT_1_BIT;

  const bool bAlphaToCoverage = bRequested && bMultisampled;

  if (m_atoc_enabled != bAlphaToCoverage) {
    m_dirty.set(kMultiSampleState);
    m_atoc_enabled = bAlphaToCoverage;
  }

  // Update alpha test state
  const bool bAlphaTestEnabled = bAlphaTest && !m_atoc_enabled;

  if (m_alpha_test_enabled != bAlphaTestEnabled) {
    m_dirty.set(kAlphaTestState);
    m_alpha_test_enabled = bAlphaTestEnabled;
  }
}

void D3D9DeviceEx::updateClipPlanes() {
  m_dirty.clr(kClipPlanes);

  const dakt::span<D3D9ClipPlane> Planes = getConstantBuffer(D3D9ConstantBufferIndex::kVsClipPlanes)
                                             .allocTyped<D3D9ClipPlane>(caps::kMaxClipPlanes);

  const DWORD                     dwEnabled = m_state.renderStates[D3DRS_CLIPPLANEENABLE];
  uint32t                         count     = 0U;

  for (uint32t i = 0U; i < caps::kMaxClipPlanes; i++) {
    const D3D9ClipPlane& plane = m_state.clipPlanes[i];

    if ((dwEnabled & (1U << i)) != 0U && plane != D3D9ClipPlane()) {
      Planes[count++] = plane;
    }
  }

  // Write the rest to 0 for GPL
  dakt::ranges::fill(Planes.subspan(count), D3D9ClipPlane());

  if (m_spec_data.setClipPlaneCount(count)) {
    m_dirty.set(kSpecializationEntries);
  }
}

void D3D9DeviceEx::updatePointMode(bool pointList) {
  const D3D9RenderStates& states = *m_state.renderStates;

  if (!pointList) [[likely]] {
    const bool bSpriteChanged = m_spec_data.setPointSprite(false);
    const bool bScaleChanged  = m_spec_data.setPointScale(false);

    if (bSpriteChanged || bScaleChanged) [[unlikely]] {
      m_dirty.set(kSpecializationEntries, kPointScale);
    }

    return;
  }

  const bool bTransformed = m_state.vertexDecl
                            != nullptr
                            && m_state.vertexDecl->testFlag(D3D9VertexDeclFlag::kHasPositionT);
  const bool bScale =
    isEnabled(states[D3DRS_POINTSCALEENABLE]) && !useProgrammableVs() && !bTransformed;

  if (bScale && m_dirty.test(kPointScale)) {
    m_dirty.clr(kPointScale);
    m_dirty.set(kPushDataFfvs);

    const DWORD dwHeight         = m_state.viewport.Height;
    const float fScale           = 1.0F / static_cast<float>(dwHeight * dwHeight);

    m_push_data.ffvs.pointScaleA = fScale * dakt::bit_cast<float>(states[D3DRS_POINTSCALE_A]);
    m_push_data.ffvs.pointScaleB = fScale * dakt::bit_cast<float>(states[D3DRS_POINTSCALE_B]);
    m_push_data.ffvs.pointScaleC = fScale * dakt::bit_cast<float>(states[D3DRS_POINTSCALE_C]);
  }

  const bool bScaleChanged = m_spec_data.setPointScale(bScale);
  const bool bSpriteChanged =
    m_spec_data.setPointSprite(isEnabled(states[D3DRS_POINTSPRITEENABLE]));

  if (bScaleChanged || bSpriteChanged) {
    m_dirty.set(kSpecializationEntries);
  }
}

void D3D9DeviceEx::updateFog() {
  constexpr uint32t kGreenShift = 8U;
  constexpr uint32t kRedShift   = 16U;

  m_dirty.clr(kFog);

  const D3D9RenderStates& states   = *m_state.renderStates;
  const bool              bEnabled = isEnabled(states[D3DRS_FOGENABLE]);
  bool                    useZ     = false;

  // Z fog is only used if the projection matrix is not a perspective matrix, otherwise we get W
  // fog, including programmable vertex shaders. SM2 pixel shaders behave just like fixed-function.
  // PositionT also implies W fog, some D3D6 jank apparently relies on that. The projection matrix
  // logic is described in a truly prehistoric Nvidia paper:
  // https://developer.download.nvidia.com/assets/gamedev/docs/Fog2.pdf
  if (bEnabled
      && !useProgrammableVs()
      && (m_state.vertexDecl
          == nullptr
          || !m_state.vertexDecl->testFlag(D3D9VertexDeclFlag::kHasPositionT))) {
    const DepthRange Range =
      computeWNearFar(m_state.transforms[getTransformIndex(D3DTS_PROJECTION)]);
    useZ = Range.wNear == 1.0F && Range.wFar == 1.0F;
  }

  // Only set up vertex fog if pixel fog is not used
  if (m_spec_data.setFogMode(bEnabled,
                             useZ,
                             dakt::bit_cast<D3DFOGMODE>(states[D3DRS_FOGVERTEXMODE]),
                             dakt::bit_cast<D3DFOGMODE>(states[D3DRS_FOGTABLEMODE]))) {
    m_dirty.set(kSpecializationEntries);
  }

  if (!bEnabled) {
    return;
  }

  // Update fog parameters
  const DWORD dwColor               = states[D3DRS_FOGCOLOR];
  const auto  End                   = dakt::bit_cast<float>(states[D3DRS_FOGEND]);
  const auto  Start                 = dakt::bit_cast<float>(states[D3DRS_FOGSTART]);

  m_push_data.shared.fogColor       = {static_cast<uint8t>(dwColor),
                                       static_cast<uint8t>(dwColor >> kGreenShift),
                                       static_cast<uint8t>(dwColor >> kRedShift)};
  m_push_data.shared.fogDensity     = dakt::bit_cast<float>(states[D3DRS_FOGDENSITY]);
  m_push_data.shared.fogDistanceEnd = End;
  m_push_data.shared.fogDistanceScale =
    End != Start ? 1.0F / (End - Start) : dakt::numeric_limits<float>::max();

  m_dirty.set(kPushDataShared);
}

auto D3D9DeviceEx::samplerUsesBorderColor(uint32t sampler) const noexcept -> bool {
  const D3D9SamplerState& state = m_state.samplerStates[sampler];

  return state[D3DSAMP_ADDRESSU]
         == D3DTADDRESS_BORDER
         || state[D3DSAMP_ADDRESSV]
         == D3DTADDRESS_BORDER
         || state[D3DSAMP_ADDRESSW]
         == D3DTADDRESS_BORDER;
}

auto D3D9DeviceEx::isTextureBoundAsAttachment(const D3D9CommonTexture& texture) const noexcept
  -> bool {
  if (texture.isRenderTarget()) [[unlikely]] {
    return dakt::ranges::any_of(
      m_state.renderTargets, [&texture](const Com<D3D9Surface, false>& surface) -> bool {
        return surface != nullptr && surface->getCommonTexture() == &texture;
      });
  }

  return texture.isDepthStencil()
         && m_state.depthStencil
         != nullptr
         && m_state.depthStencil->getCommonTexture()
         == &texture;
}

auto D3D9DeviceEx::vsShaderMasks() const noexcept -> D3D9ShaderMasks {
  return m_state.vertexShader != nullptr ? m_state.vertexShader->getCommonShader().getShaderMask()
                                         : D3D9ShaderMasks();
}

auto D3D9DeviceEx::psShaderMasks() const noexcept -> D3D9ShaderMasks {
  return m_state.pixelShader != nullptr
           ? m_state.pixelShader->getCommonShader().getShaderMask()
           : D3D9ShaderMasks{.samplerMask = m_texture_slot_tracking.ffpsTextures, .rtMask = 1U};
}

// Setters that go straight to the backend

void D3D9DeviceEx::bindShader(D3D9ShaderType stage, const D3D9CommonShader& shader) {
  const Rc<SwvkShader>& object = shader.getShader();

  if (object->needsCompile()) [[unlikely]] {
    m_device->requestCompileShader(object);
  }

  emitShader(stage, object);
}

void D3D9DeviceEx::bindFfUbershader(D3D9ShaderType stage) {
  emitShader(stage, m_ff_modules.getShader(stage));
}

void D3D9DeviceEx::emitShader(D3D9ShaderType stage, const Rc<SwvkShader>& shader) {
  if (stage == D3D9ShaderType::kVertexShader) {
    emitCs([cShader = shader](SwvkContext* context) mutable -> void {
      context->bindShader<VK_SHADER_STAGE_VERTEX_BIT>(dakt::move(cShader));
    });
  } else {
    emitCs([cShader = shader](SwvkContext* context) mutable -> void {
      context->bindShader<VK_SHADER_STAGE_FRAGMENT_BIT>(dakt::move(cShader));
    });
  }
}

void D3D9DeviceEx::bindVertexBuffer(uint32t slot) {
  const D3D9VertexBufferBinding& binding = m_state.vertexBuffers[slot];

  if (binding.vertexBuffer == nullptr) [[unlikely]] {
    emitCs([cSlot = slot](SwvkContext* context) -> void {
      context->bindVertexBuffer(cSlot, SwvkBufferSlice(), 0U);
    });
    return;
  }

  const UINT uiOffset = dakt::min(binding.offset, binding.length);

  emitCs([cSlot   = slot,
          cBuffer = binding.vertexBuffer->getCommonBuffer().getBuffer(D3D9CommonBufferType::kReal),
          cOffset = uiOffset,
          cLength = binding.length - uiOffset,
          cStride = binding.stride](SwvkContext* context) mutable -> void {
    context->bindVertexBuffer(
      cSlot, SwvkBufferSlice(dakt::move(cBuffer), cOffset, cLength), cStride);
  });
}

void D3D9DeviceEx::bindVertexBufferRange(uint32t slot) {
  // Fast path for when only the offset of an already bound buffer changes to avoid ref-counting
  // overhead
  const D3D9VertexBufferBinding& binding  = m_state.vertexBuffers[slot];
  const UINT                     uiOffset = dakt::min(binding.offset, binding.length);

  emitCs([cSlot   = slot,
          cOffset = uiOffset,
          cLength = binding.length - uiOffset,
          cStride = binding.stride](SwvkContext* context) -> void {
    context->bindVertexBufferRange(cSlot, cOffset, cLength, cStride);
  });
}

void D3D9DeviceEx::bindIndices() {
  if (m_state.indices == nullptr) [[unlikely]] {
    emitCs([](SwvkContext* context) -> void {
      context->bindIndexBuffer(SwvkBufferSlice(), VK_INDEX_TYPE_UINT32);
    });
    return;
  }

  const D3D9CommonBuffer& buffer = m_state.indices->getCommonBuffer();

  emitCs(
    [cSlice     = buffer.getBufferSlice(D3D9CommonBufferType::kReal),
     cIndexType = decodeIndexType(buffer.desc().format)](SwvkContext* context) mutable -> void {
      context->bindIndexBuffer(dakt::move(cSlice), cIndexType);
    });
}

void D3D9DeviceEx::bindBlendFactor() {
  emitCs([cConstants = decodeColor(m_state.renderStates[D3DRS_BLENDFACTOR])](
           SwvkContext* context) -> void { context->setBlendConstants(cConstants); });
}

void D3D9DeviceEx::bindDepthStencilReference() {
  m_dirty.set(kStencilBits);

  constexpr DWORD kReferenceMask = 0xFFU;

  emitCs([cReference = uint32t{m_state.renderStates[D3DRS_STENCILREF] & kReferenceMask}](
           SwvkContext* context) -> void { context->setStencilReference(cReference); });
}

DAKTLIB_END_NAMESPACE_SWVK
