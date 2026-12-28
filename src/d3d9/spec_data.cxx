/// @file spec_data.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Specialization constants and push data of the Direct3D 9 shaders
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>

#include <com/include.hxx>
#include <d3d9/include.hxx>
#include <d3d9/spec_data.hxx>
#include <d3d9/util.hxx>
#include <util/bit.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Bits of a texture operation or argument
constexpr uint32t kStageFieldBits = 5U;
constexpr uint32t kStageFieldMask = (1U << kStageFieldBits) - 1U;

/// Position of the alpha operation, and of the first alpha argument
constexpr uint32t kAlphaOpShift   = 8U;
constexpr uint32t kAlphaArgShift  = 16U;
/// Set if the result of a stage goes to the temporary register
constexpr uint32t kResultIsTemp   = 1U << 15U;

/// @brief Replaces a value
/// @returns Whether it was a different one
template <typename T> auto update(T& dst, T value) noexcept -> bool {
  if (dst == value) {
    return false;
  }

  dst = value;
  return true;
}

/// @brief Replaces one of the two halves of a byte
auto updateNibble(uint8t& dst, uint32t value, uint32t shift) noexcept -> bool {
  constexpr uint32t kNibbleMask = 0xFU;

  const uint32t     Mask        = kNibbleMask << shift;
  return update(dst, static_cast<uint8t>((dst & ~Mask) | ((value << shift) & Mask)));
}

/// @brief Updates the types and modes of samplers, which have two bits each
template <typename T>
auto updateSamplers(T&      types,
                    T&      modes,
                    uint32t textureTypes,
                    uint32t nullMask,
                    uint32t fetch4Mask,
                    uint32t drefMask,
                    uint32t drefClampMask) noexcept -> bool {
  const auto Interleave = [](uint32t low, uint32t high) noexcept -> uint32t {
    return bit::interleave(static_cast<uint16t>(low), static_cast<uint16t>(high));
  };

  // Forward null texture mask as texture type '3'
  const uint32t NullTypes = Interleave(nullMask, nullMask);

  // The mode is a D3D9SamplerMode: the high bit is set for a depth comparison. The low bit means
  // clamping if it is, and gathering, which is for color only, if it is not.
  const uint32t Fetch4    = fetch4Mask & ~drefMask;
  const uint32t Clamp     = drefClampMask & drefMask;
  const uint32t Modes     = Interleave(Fetch4 | Clamp, drefMask) & ~NullTypes;

  const bool    bTypes    = update(types, static_cast<T>(NullTypes | textureTypes));
  const bool    bModes    = update(modes, static_cast<T>(Modes));
  return bTypes || bModes;
}

/// @brief Packs a texture argument into 5 bits
///
/// Shifts the flags one to the right, as only 7 selectors are defined.
constexpr auto packTextureArg(DWORD arg) noexcept -> uint32t {
  const DWORD dwSelect = arg & D3DTA_SELECTMASK;
  const DWORD dwFlags  = arg & ~DWORD{D3DTA_SELECTMASK};
  return (dwSelect | (dwFlags >> 1U)) & kStageFieldMask;
}

/// @brief Packs the three arguments of an operation
constexpr auto packTextureArgs(D3DTEXTUREOP op, const dakt::array<DWORD, 3>& args) noexcept
  -> uint32t {
  if (op == D3DTOP_DISABLE) {
    return 0U;
  }

  return packTextureArg(args[0])
         | (packTextureArg(args[1]) << kStageFieldBits)
         | (packTextureArg(args[2]) << (2U * kStageFieldBits));
}

} // namespace

auto D3D9SpecData::setAlphaCompareOp(VkCompareOp op) noexcept -> bool {
  return updateNibble(alphaTest, static_cast<uint32t>(op), 0U);
}

auto D3D9SpecData::setAlphaPrecision(uint32t precision) noexcept -> bool {
  return updateNibble(alphaTest, precision, bit::kBitsPerNibble);
}

auto D3D9SpecData::setClipPlaneCount(uint32t count) noexcept -> bool {
  return update(clipPlaneCount, static_cast<uint8t>(count));
}

auto D3D9SpecData::setPointScale(bool enable) noexcept -> bool {
  return update(enablePointScale, enable);
}

auto D3D9SpecData::setPointSprite(bool enable) noexcept -> bool {
  return update(enablePointSprite, enable);
}

auto D3D9SpecData::setGlobalSpecular(bool enable) noexcept -> bool {
  return update(enableGlobalSpecular, enable);
}

auto D3D9SpecData::setFogMode(bool       enable,
                              bool       zFog,
                              D3DFOGMODE vertexFog,
                              D3DFOGMODE pixelFog) noexcept -> bool {
  const D3DFOGMODE VertexMode = enable && pixelFog == D3DFOG_NONE ? vertexFog : D3DFOG_NONE;
  const D3DFOGMODE PixelMode  = enable ? pixelFog : D3DFOG_NONE;

  bool             dirty      = update(fogEnable, enable);
  dirty                       = update(fogModeVertex, static_cast<uint8t>(VertexMode)) || dirty;
  dirty                       = update(fogModePixel, static_cast<uint8t>(PixelMode)) || dirty;
  dirty                       = update(fogUseZ, enable && zFog) || dirty;
  return dirty;
}

auto D3D9SpecData::setSamplerProjectionMask(uint32t mask) noexcept -> bool {
  return update(samplerProjMask, static_cast<uint8t>(mask));
}

auto D3D9SpecData::setPsSamplers(uint64t textureTypes,
                                 uint32t nullMask,
                                 uint32t fetch4Mask,
                                 uint32t drefMask,
                                 uint32t drefClampMask) noexcept -> bool {
  return updateSamplers(psSamplerTypes,
                        psSamplerModes,
                        static_cast<uint32t>(textureTypes),
                        nullMask,
                        fetch4Mask,
                        drefMask,
                        drefClampMask);
}

auto D3D9SpecData::setVsSamplers(uint32t nullMask, uint32t drefMask, uint32t drefClampMask) noexcept
  -> bool {
  // Vertex shaders only have 2D textures, and cannot gather
  return updateSamplers(vsSamplerTypes,
                        vsSamplerModes,
                        0U,
                        nullMask >> kFirstVsSamplerSlot,
                        0U,
                        drefMask >> kFirstVsSamplerSlot,
                        drefClampMask >> kFirstVsSamplerSlot);
}

auto D3D9SpecData::setPsShaderModel(uint32t majorVersion) noexcept -> bool {
  return update(psIsShaderModel3, majorVersion >= 3U);
}

auto D3D9SpecData::setVsBoolConstants(uint32t bits) noexcept -> bool {
  return update(vsBoolConstants, static_cast<uint16t>(bits));
}

auto D3D9SpecData::setPsBoolConstants(uint32t bits) noexcept -> bool {
  return update(psBoolConstants, static_cast<uint16t>(bits));
}

auto D3D9SpecData::setTextureStage(uint32t stage, const D3D9TextureStageOps& ops) noexcept -> bool {
  uint32t packedOps = (static_cast<uint32t>(ops.colorOp) & kStageFieldMask)
                      | ((static_cast<uint32t>(ops.alphaOp) & kStageFieldMask) << kAlphaOpShift);

  if ((ops.resultArg & D3DTA_SELECTMASK) == D3DTA_TEMP) {
    packedOps |= kResultIsTemp;
  }

  const uint32t PackedArgs = packTextureArgs(ops.colorOp, ops.colorArgs)
                             | (packTextureArgs(ops.alphaOp, ops.alphaArgs) << kAlphaArgShift);

  const bool    bOps       = update(stageOps[stage], static_cast<uint16t>(packedOps));
  const bool    bArgs      = update(stageArgs[stage], PackedArgs);
  return bOps || bArgs;
}

auto D3D9SpecData::disableTextureStage(uint32t stage) noexcept -> bool {
  // As upstream, this puts the second operation right behind the first one and not where the
  // alpha operation is. The color operation alone turns the stage off.
  constexpr uint32t kDisabledOps = D3DTOP_DISABLE | (D3DTOP_DISABLE << kStageFieldBits);

  const bool        bOps         = update(stageOps[stage], static_cast<uint16t>(kDisabledOps));
  const bool        bArgs        = update(stageArgs[stage], 0U);
  return bOps || bArgs;
}

DAKTLIB_END_NAMESPACE_SWVK
