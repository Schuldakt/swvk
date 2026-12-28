/// @file adapter.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the frontend reports about a graphics card and its display
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/monitor.hxx>
#include <d3d9/options.hxx>
#include <d3d9/util.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/adapter.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/instance.hxx>
#include <util/luid.hxx>
#include <util/ratio.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Refresh rate in Hz that applications expect a display to have
constexpr uint32t kDefaultRefreshRate = 60U;

/// @brief A graphics card that is reported in place of the real one
struct ReplacementCard {
    uint32t           vendorId = 0U;
    uint32t           deviceId = 0U;
    dakt::string_view description;
};

auto toVendorId(SwvkGpuVendor vendor) noexcept -> uint32t {
  return dakt::to_underlying(vendor);
}

auto getReplacementCard(const D3D9Options& options) noexcept -> ReplacementCard {
  if (!options.hideAmdGpu) {
    constexpr uint32t kRadeonRx6700Xt = 0x73DFU;
    return {
     .vendorId    = toVendorId(SwvkGpuVendor::kAmd),
     .deviceId    = kRadeonRx6700Xt,
     .description = "AMD Radeon RX 6700 XT",
    };
  }

  if (!options.hideNvidiaGpu) {
    constexpr uint32t kGeForceRtx3060 = 0x2487U;
    return {
     .vendorId    = toVendorId(SwvkGpuVendor::kNvidia),
     .deviceId    = kGeForceRtx3060,
     .description = "NVIDIA GeForce RTX 3060",
    };
  }

  constexpr uint32t kNoVendor = 0xDEADU;
  constexpr uint32t kNoDevice = 0xBEEFU;
  return {.vendorId = kNoVendor, .deviceId = kNoDevice, .description = "Generic Graphics Card"};
}

auto isClassicalVendor(uint32t vendorId) noexcept -> bool {
  return vendorId
         == toVendorId(SwvkGpuVendor::kNvidia)
         || vendorId
         == toVendorId(SwvkGpuVendor::kAmd)
         || vendorId
         == toVendorId(SwvkGpuVendor::kIntel);
}

/// @returns Whether another graphics card is reported in place of the real one
auto isHidden(uint32t vendorId, VkDriverId driverId, const D3D9Options& options) noexcept -> bool {
  if (vendorId == toVendorId(SwvkGpuVendor::kNvidia)) {
    return driverId == VK_DRIVER_ID_NVIDIA_PROPRIETARY ? options.hideNvidiaGpu : options.hideNvkGpu;
  }

  if (vendorId == toVendorId(SwvkGpuVendor::kAmd)) {
    return options.hideAmdGpu;
  }

  if (vendorId == toVendorId(SwvkGpuVendor::kIntel)) {
    return options.hideIntelGpu;
  }

  // Hide the GPU by default for other vendors (default to reporting AMD)
  return true;
}

auto getDriverLibrary(uint32t vendorId) noexcept -> const char* {
  if (vendorId == toVendorId(SwvkGpuVendor::kNvidia)) {
    return "nvd3dum.dll";
  }

  return vendorId == toVendorId(SwvkGpuVendor::kIntel) ? "igdumd64.dll" : "aticfx64.dll";
}

auto createIdentity(const SwvkDeviceInfo& info, const D3D9Options& options) -> D3D9AdapterIdentity {
  const VkPhysicalDeviceProperties& properties = info.core.properties;

  D3D9AdapterIdentity               result;
  result.deviceGuid  = dakt::bit_cast<GUID>(info.vk11.deviceUUID);
  result.vendorId    = properties.vendorID;
  result.deviceId    = properties.deviceID;
  result.description = vk::fixedString(properties.deviceName);

  // Custom vendor ID / device ID / device description
  if (options.customVendorId >= 0) {
    result.vendorId = static_cast<uint32t>(options.customVendorId);
  }

  if (options.customDeviceId >= 0) {
    result.deviceId = static_cast<uint32t>(options.customDeviceId);
  }

  if (!options.customDeviceDesc.empty()) {
    result.description = options.customDeviceDesc;
  }

  if (options.customVendorId < 0) {
    if (!isClassicalVendor(result.vendorId)) {
      Logger::info(dakt::format("D3D9: Detected nonclassical vendor ID: 0x{:x}", result.vendorId));
    }

    if (isHidden(result.vendorId, info.vk12.driverID, options)) {
      const ReplacementCard Card = getReplacementCard(options);
      result.vendorId            = Card.vendorId;

      if (options.customDeviceId < 0) {
        result.deviceId = Card.deviceId;
      }

      if (options.customDeviceDesc.empty()) {
        result.description = Card.description;
      }

      Logger::info(dakt::format("D3D9: Hiding actual GPU, reporting:\n"
                                "  vendor ID: 0x{:x}\n"
                                "  device ID: 0x{:x}\n"
                                "  device description: {}\n",
                                result.vendorId,
                                result.deviceId,
                                result.description));
    }
  }

  result.driver = getDriverLibrary(result.vendorId);
  return result;
}

/// @returns Whether a format is never multisampled, whatever the graphics card supports
auto isSingleSampled(D3D9Format format) noexcept -> bool {
  switch (format) {
    case D3D9Format::kD16Lockable:
    case D3D9Format::kD32FLockable:
    case D3D9Format::kD32Lockable:
    case D3D9Format::kINTZ:
    case D3D9Format::kDXT1:
    case D3D9Format::kDXT2:
    case D3D9Format::kDXT3:
    case D3D9Format::kDXT4:
    case D3D9Format::kDXT5        : return true;
    default                       : return false;
  }
}

/// @returns Whether @c StretchRect can convert to a format
auto isConversionTarget(D3D9Format format) noexcept -> bool {
  switch (format) {
    // R8G8B8 would be one as well, but is not supported
    case D3D9Format::kX1R5G5B5:
    case D3D9Format::kA1R5G5B5:
    case D3D9Format::kR5G6B5:
    case D3D9Format::kX8R8G8B8:
    case D3D9Format::kA8R8G8B8:
    case D3D9Format::kA2R10G10B10:
    case D3D9Format::kA16B16G16R16:
    case D3D9Format::kA2B10G10R10:
    case D3D9Format::kA8B8G8R8:
    case D3D9Format::kX8B8G8R8:
    case D3D9Format::kA16B16G16R16F:
    case D3D9Format::kA32B32G32R32F: return true;
    default                        : return false;
  }
}

auto toResult(bool available) noexcept -> HRESULT {
  return available ? D3D_OK : D3DERR_NOTAVAILABLE;
}

auto getRefreshRate(const wsi::WsiMode& mode) noexcept -> uint32t {
  return mode.refreshRate.numerator / mode.refreshRate.denominator;
}

auto areEquivalent(const wsi::WsiMode& a, const wsi::WsiMode& b) noexcept -> bool {
  return a.width == b.width && a.height == b.height && getRefreshRate(a) == getRefreshRate(b);
}

/// @returns Whether a mode is one of the few that are listed with @c modeCountCompatibility
auto isCountCompatible(const wsi::WsiMode& mode) noexcept -> bool {
  static constexpr auto kSizes = dakt::to_array<wsi::WsiSize>({
   { .width = 640U,  .height = 480U},
   { .width = 800U,  .height = 600U},
   {.width = 1024U,  .height = 768U},
   {.width = 1280U, .height = 1024U},
   {.width = 1280U,  .height = 720U},
   {.width = 1920U, .height = 1080U},
  });

  return getRefreshRate(mode)
         == kDefaultRefreshRate
         && dakt::ranges::any_of(kSizes, [&mode](const wsi::WsiSize& size) -> bool {
              return size.width == mode.width && size.height == mode.height;
            });
}

/// @brief Decides which display modes are listed, according to the options
class ModeFilter {

  public:
    ModeFilter(const D3D9Options& options, HMONITOR monitor)
        : m_ratio(dakt::string_view(options.forceAspectRatio))
        , m_refresh_rate(options.forceRefreshRate)
        , m_count_compatibility(options.modeCountCompatibility) {
      if (!m_count_compatibility) {
        return;
      }

      const auto Mode = wsi::getDesktopDisplayMode(monitor);

      if (!Mode || Mode->width == 0U) {
        Logger::error("D3D9Adapter::CacheModes: Failed to determine desktop display mode");
        return;
      }

      m_desktop_mode = *Mode;
    }

    [[nodiscard]] auto accepts(const wsi::WsiMode& mode) const noexcept -> bool {
      if (!m_ratio.undefined() && Ratio<DWORD>(mode.width, mode.height) != m_ratio) {
        return false;
      }

      if (m_refresh_rate != 0U && getRefreshRate(mode) != m_refresh_rate) {
        return false;
      }

      return !m_count_compatibility || isDesktopMode(mode) || isCountCompatible(mode);
    }

  private:
    Ratio<DWORD>                 m_ratio;
    uint32t                      m_refresh_rate;
    bool                         m_count_compatibility;
    dakt::optional<wsi::WsiMode> m_desktop_mode;

    /// @returns Whether a mode is the one of the desktop, or the same with the default refresh rate
    [[nodiscard]] auto isDesktopMode(const wsi::WsiMode& mode) const noexcept -> bool {
      if (!m_desktop_mode) {
        return false;
      }

      wsi::WsiMode compatible = *m_desktop_mode;
      compatible.refreshRate  = {.numerator = kDefaultRefreshRate, .denominator = 1U};

      return areEquivalent(mode, *m_desktop_mode) || areEquivalent(mode, compatible);
    }
};

// The capabilities that are left out of the masks below are not supported

void setGeneralCaps(D3DCAPS9& result, bool isExtended) noexcept {
  result.Caps  = D3DCAPS_READ_SCANLINE;
  // The driver controls D3DPOOL_MANAGED, so D3DCAPS2_CANMANAGERESOURCE is not advertised
  result.Caps2 = D3DCAPS2_FULLSCREENGAMMA | D3DCAPS2_DYNAMICTEXTURES | D3DCAPS2_CANAUTOGENMIPMAP;
  result.Caps3 = D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD
                 | D3DCAPS3_LINEAR_TO_SRGB_PRESENTATION
                 | D3DCAPS3_COPY_TO_VIDMEM
                 | D3DCAPS3_COPY_TO_SYSTEMMEM;

  result.PresentationIntervals = D3DPRESENT_INTERVAL_DEFAULT
                                 | D3DPRESENT_INTERVAL_ONE
                                 | D3DPRESENT_INTERVAL_TWO
                                 | D3DPRESENT_INTERVAL_THREE
                                 | D3DPRESENT_INTERVAL_FOUR
                                 | D3DPRESENT_INTERVAL_IMMEDIATE;

  result.CursorCaps            = D3DCURSORCAPS_COLOR;

  result.DevCaps               = D3DDEVCAPS_EXECUTESYSTEMMEMORY
                                 | D3DDEVCAPS_EXECUTEVIDEOMEMORY
                                 | D3DDEVCAPS_TLVERTEXSYSTEMMEMORY
                                 | D3DDEVCAPS_TLVERTEXVIDEOMEMORY
                                 | D3DDEVCAPS_TEXTUREVIDEOMEMORY
                                 | D3DDEVCAPS_DRAWPRIMTLVERTEX
                                 | D3DDEVCAPS_CANRENDERAFTERFLIP
                                 | D3DDEVCAPS_TEXTURENONLOCALVIDMEM
                                 | D3DDEVCAPS_DRAWPRIMITIVES2
                                 | D3DDEVCAPS_DRAWPRIMITIVES2EX
                                 | D3DDEVCAPS_HWTRANSFORMANDLIGHT
                                 | D3DDEVCAPS_CANBLTSYSTONONLOCAL
                                 | D3DDEVCAPS_HWRASTERIZATION
                                 | D3DDEVCAPS_PUREDEVICE;

  result.DevCaps2              = D3DDEVCAPS2_STREAMOFFSET
                                 | D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES
                                 | D3DDEVCAPS2_VERTEXELEMENTSCANSHARESTREAMOFFSET;

  // Only 9Ex devices advertise D3DCAPS2_CANSHARERESOURCE
  if (isExtended) {
    result.Caps2 |= D3DCAPS2_CANSHARERESOURCE;
  }
}

void setRasterizerCaps(D3DCAPS9& result, bool isExtended) noexcept {
  result.PrimitiveMiscCaps = D3DPMISCCAPS_MASKZ
                             | D3DPMISCCAPS_CULLNONE
                             | D3DPMISCCAPS_CULLCW
                             | D3DPMISCCAPS_CULLCCW
                             | D3DPMISCCAPS_COLORWRITEENABLE
                             | D3DPMISCCAPS_CLIPPLANESCALEDPOINTS
                             | D3DPMISCCAPS_CLIPTLVERTS
                             | D3DPMISCCAPS_TSSARGTEMP
                             | D3DPMISCCAPS_BLENDOP
                             | D3DPMISCCAPS_INDEPENDENTWRITEMASKS
                             | D3DPMISCCAPS_PERSTAGECONSTANT
                             | D3DPMISCCAPS_FOGANDSPECULARALPHA
                             | D3DPMISCCAPS_SEPARATEALPHABLEND
                             | D3DPMISCCAPS_MRTINDEPENDENTBITDEPTHS
                             | D3DPMISCCAPS_MRTPOSTPIXELSHADERBLENDING
                             | D3DPMISCCAPS_FOGVERTEXCLAMPED;

  result.RasterCaps        = D3DPRASTERCAPS_DITHER
                             | D3DPRASTERCAPS_ZTEST
                             | D3DPRASTERCAPS_FOGVERTEX
                             | D3DPRASTERCAPS_FOGTABLE
                             | D3DPRASTERCAPS_MIPMAPLODBIAS
                             | D3DPRASTERCAPS_FOGRANGE
                             | D3DPRASTERCAPS_ANISOTROPY
                             | D3DPRASTERCAPS_WFOG
                             | D3DPRASTERCAPS_ZFOG
                             | D3DPRASTERCAPS_COLORPERSPECTIVE
                             | D3DPRASTERCAPS_SCISSORTEST
                             | D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS
                             | D3DPRASTERCAPS_DEPTHBIAS
                             | D3DPRASTERCAPS_MULTISAMPLE_TOGGLE;

  result.ZCmpCaps          = D3DPCMPCAPS_NEVER
                             | D3DPCMPCAPS_LESS
                             | D3DPCMPCAPS_EQUAL
                             | D3DPCMPCAPS_LESSEQUAL
                             | D3DPCMPCAPS_GREATER
                             | D3DPCMPCAPS_NOTEQUAL
                             | D3DPCMPCAPS_GREATEREQUAL
                             | D3DPCMPCAPS_ALWAYS;
  result.AlphaCmpCaps      = result.ZCmpCaps;

  result.SrcBlendCaps      = D3DPBLENDCAPS_ZERO
                             | D3DPBLENDCAPS_ONE
                             | D3DPBLENDCAPS_SRCCOLOR
                             | D3DPBLENDCAPS_INVSRCCOLOR
                             | D3DPBLENDCAPS_SRCALPHA
                             | D3DPBLENDCAPS_INVSRCALPHA
                             | D3DPBLENDCAPS_DESTALPHA
                             | D3DPBLENDCAPS_INVDESTALPHA
                             | D3DPBLENDCAPS_DESTCOLOR
                             | D3DPBLENDCAPS_INVDESTCOLOR
                             | D3DPBLENDCAPS_SRCALPHASAT
                             | D3DPBLENDCAPS_BOTHSRCALPHA
                             | D3DPBLENDCAPS_BOTHINVSRCALPHA
                             | D3DPBLENDCAPS_BLENDFACTOR;

  // Only 9Ex devices advertise these
  if (isExtended) {
    result.PrimitiveMiscCaps |= D3DPMISCCAPS_POSTBLENDSRGBCONVERT;
    result.SrcBlendCaps      |= D3DPBLENDCAPS_SRCCOLOR2 | D3DPBLENDCAPS_INVSRCCOLOR2;
  }

  result.DestBlendCaps = result.SrcBlendCaps;

  result.ShadeCaps     = D3DPSHADECAPS_COLORGOURAUDRGB
                         | D3DPSHADECAPS_SPECULARGOURAUDRGB
                         | D3DPSHADECAPS_ALPHAGOURAUDBLEND
                         | D3DPSHADECAPS_FOGGOURAUD;

  // Antialiased lines are not fully supported
  result.LineCaps      = D3DLINECAPS_TEXTURE
                         | D3DLINECAPS_ZTEST
                         | D3DLINECAPS_BLEND
                         | D3DLINECAPS_ALPHACMP
                         | D3DLINECAPS_FOG
                         | D3DLINECAPS_ANTIALIAS;

  result.StencilCaps   = D3DSTENCILCAPS_KEEP
                         | D3DSTENCILCAPS_ZERO
                         | D3DSTENCILCAPS_REPLACE
                         | D3DSTENCILCAPS_INCRSAT
                         | D3DSTENCILCAPS_DECRSAT
                         | D3DSTENCILCAPS_INVERT
                         | D3DSTENCILCAPS_INCR
                         | D3DSTENCILCAPS_DECR
                         | D3DSTENCILCAPS_TWOSIDED;
}

void setTextureCaps(D3DCAPS9& result) noexcept {
  constexpr DWORD kMaxRepeat      = 8'192U;
  constexpr DWORD kMaxAnisotropy  = 16U;

  result.TextureCaps              = D3DPTEXTURECAPS_PERSPECTIVE
                                    | D3DPTEXTURECAPS_ALPHA
                                    | D3DPTEXTURECAPS_TEXREPEATNOTSCALEDBYSIZE
                                    | D3DPTEXTURECAPS_ALPHAPALETTE
                                    | D3DPTEXTURECAPS_PROJECTED
                                    | D3DPTEXTURECAPS_CUBEMAP
                                    | D3DPTEXTURECAPS_VOLUMEMAP
                                    | D3DPTEXTURECAPS_MIPMAP
                                    | D3DPTEXTURECAPS_MIPVOLUMEMAP
                                    | D3DPTEXTURECAPS_MIPCUBEMAP;

  result.TextureFilterCaps        = D3DPTFILTERCAPS_MINFPOINT
                                    | D3DPTFILTERCAPS_MINFLINEAR
                                    | D3DPTFILTERCAPS_MINFANISOTROPIC
                                    | D3DPTFILTERCAPS_MIPFPOINT
                                    | D3DPTFILTERCAPS_MIPFLINEAR
                                    | D3DPTFILTERCAPS_MAGFPOINT
                                    | D3DPTFILTERCAPS_MAGFLINEAR
                                    | D3DPTFILTERCAPS_MAGFANISOTROPIC;
  result.CubeTextureFilterCaps    = result.TextureFilterCaps;
  result.VolumeTextureFilterCaps  = result.TextureFilterCaps;

  result.StretchRectFilterCaps    = D3DPTFILTERCAPS_MINFPOINT
                                    | D3DPTFILTERCAPS_MINFLINEAR
                                    | D3DPTFILTERCAPS_MAGFPOINT
                                    | D3DPTFILTERCAPS_MAGFLINEAR;

  result.TextureAddressCaps       = D3DPTADDRESSCAPS_WRAP
                                    | D3DPTADDRESSCAPS_MIRROR
                                    | D3DPTADDRESSCAPS_CLAMP
                                    | D3DPTADDRESSCAPS_BORDER
                                    | D3DPTADDRESSCAPS_INDEPENDENTUV
                                    | D3DPTADDRESSCAPS_MIRRORONCE;
  result.VolumeTextureAddressCaps = result.TextureAddressCaps;

  result.MaxTextureWidth          = caps::kMaxTextureDimension;
  result.MaxTextureHeight         = caps::kMaxTextureDimension;
  result.MaxVolumeExtent          = caps::kMaxVolumeExtent;
  result.MaxTextureRepeat         = kMaxRepeat;
  result.MaxTextureAspectRatio    = caps::kMaxTextureDimension;
  result.MaxAnisotropy            = kMaxAnisotropy;
}

void setFixedFunctionCaps(D3DCAPS9& result) noexcept {
  constexpr DWORD kMaxBlendMatrices = 4U;

  result.FVFCaps =
    (caps::kMaxSimultaneousTextures & D3DFVFCAPS_TEXCOORDCOUNTMASK) | D3DFVFCAPS_PSIZE;

  result.TextureOpCaps             = D3DTEXOPCAPS_DISABLE
                                     | D3DTEXOPCAPS_SELECTARG1
                                     | D3DTEXOPCAPS_SELECTARG2
                                     | D3DTEXOPCAPS_MODULATE
                                     | D3DTEXOPCAPS_MODULATE2X
                                     | D3DTEXOPCAPS_MODULATE4X
                                     | D3DTEXOPCAPS_ADD
                                     | D3DTEXOPCAPS_ADDSIGNED
                                     | D3DTEXOPCAPS_ADDSIGNED2X
                                     | D3DTEXOPCAPS_SUBTRACT
                                     | D3DTEXOPCAPS_ADDSMOOTH
                                     | D3DTEXOPCAPS_BLENDDIFFUSEALPHA
                                     | D3DTEXOPCAPS_BLENDTEXTUREALPHA
                                     | D3DTEXOPCAPS_BLENDFACTORALPHA
                                     | D3DTEXOPCAPS_BLENDTEXTUREALPHAPM
                                     | D3DTEXOPCAPS_BLENDCURRENTALPHA
                                     | D3DTEXOPCAPS_PREMODULATE
                                     | D3DTEXOPCAPS_MODULATEALPHA_ADDCOLOR
                                     | D3DTEXOPCAPS_MODULATECOLOR_ADDALPHA
                                     | D3DTEXOPCAPS_MODULATEINVALPHA_ADDCOLOR
                                     | D3DTEXOPCAPS_MODULATEINVCOLOR_ADDALPHA
                                     | D3DTEXOPCAPS_BUMPENVMAP
                                     | D3DTEXOPCAPS_BUMPENVMAPLUMINANCE
                                     | D3DTEXOPCAPS_DOTPRODUCT3
                                     | D3DTEXOPCAPS_MULTIPLYADD
                                     | D3DTEXOPCAPS_LERP;

  result.MaxTextureBlendStages     = caps::kMaxTextureBlendStages;
  result.MaxSimultaneousTextures   = caps::kMaxSimultaneousTextures;

  result.VertexProcessingCaps      = D3DVTXPCAPS_TEXGEN
                                     | D3DVTXPCAPS_MATERIALSOURCE7
                                     | D3DVTXPCAPS_DIRECTIONALLIGHTS
                                     | D3DVTXPCAPS_POSITIONALLIGHTS
                                     | D3DVTXPCAPS_LOCALVIEWER
                                     | D3DVTXPCAPS_TWEENING
                                     | D3DVTXPCAPS_TEXGEN_SPHEREMAP;

  result.MaxActiveLights           = caps::kMaxEnabledLights;
  result.MaxUserClipPlanes         = caps::kMaxClipPlanes;
  result.MaxVertexBlendMatrices    = kMaxBlendMatrices;
  result.MaxVertexBlendMatrixIndex = 0U;
}

void setGeometryCaps(D3DCAPS9& result, const VkPhysicalDeviceLimits& limits) noexcept {
  constexpr float kMaxVertexW       = 1e10F;
  constexpr float kGuardBand        = 32'768.0F;

  result.MaxVertexW                 = kMaxVertexW;
  result.GuardBandLeft              = -kGuardBand;
  result.GuardBandTop               = -kGuardBand;
  result.GuardBandRight             = kGuardBand;
  result.GuardBandBottom            = kGuardBand;
  result.ExtentsAdjust              = 0.0F;

  result.MaxPointSize               = dakt::span(limits.pointSizeRange).back();
  result.MaxPrimitiveCount          = caps::kMaxPrimitiveCount;
  result.MaxVertexIndex             = caps::kMaxVertexIndex;
  result.MaxStreams                 = caps::kMaxStreams;
  result.MaxStreamStride            = caps::kMaxStreamStride;
  result.MaxNpatchTessellationLevel = 0.0F;
  result.Reserved5                  = 0U;

  result.DeclTypes                  = D3DDTCAPS_UBYTE4
                                      | D3DDTCAPS_UBYTE4N
                                      | D3DDTCAPS_SHORT2N
                                      | D3DDTCAPS_SHORT4N
                                      | D3DDTCAPS_USHORT2N
                                      | D3DDTCAPS_USHORT4N
                                      | D3DDTCAPS_UDEC3
                                      | D3DDTCAPS_DEC3N
                                      | D3DDTCAPS_FLOAT16_2
                                      | D3DDTCAPS_FLOAT16_4;

  result.NumSimultaneousRTs         = caps::kMaxSimultaneousRenderTargets;
}

void setShaderCaps(D3DCAPS9& result, uint32t shaderModel) noexcept {
  constexpr uint32t kShaderModel3 = 3U;
  constexpr DWORD   kMaxSlots30   = 32'768U;
  constexpr DWORD   kNoLimit      = 0xFFFF'FFFFU;

  // Late fixed-function capable cards, such as the GeForce 4 MX series, expose support for VS 1.1,
  // while not advertising any PS support. Max supported SM1 is VS 1.1 and PS 1.4.
  const uint32t MajorVs           = dakt::max(shaderModel, 1U);
  const uint32t MinorVs           = MajorVs == 1U ? 1U : 0U;
  const uint32t MinorPs           = shaderModel == 1U ? 4U : 0U;

  result.VertexShaderVersion      = D3DVS_VERSION(MajorVs, MinorVs);
  result.PixelShaderVersion       = D3DPS_VERSION(shaderModel, MinorPs);
  result.MaxVertexShaderConst     = caps::kMaxFloatConstantsVs;
  result.PixelShader1xMaxValue    = shaderModel > 0U ? dakt::numeric_limits<float>::max() : 0.0F;

  result.VS20Caps                 = {};
  result.PS20Caps                 = {};
  result.VertexTextureFilterCaps  = 0U;
  result.MaxVShaderInstructionsExecuted    = 0U;
  result.MaxPShaderInstructionsExecuted    = 0U;
  result.MaxVertexShader30InstructionSlots = 0U;
  result.MaxPixelShader30InstructionSlots  = 0U;

  if (shaderModel >= 2U) {
    result.VS20Caps.Caps                    = D3DVS20CAPS_PREDICATION;
    result.VS20Caps.DynamicFlowControlDepth = D3DVS20_MAX_DYNAMICFLOWCONTROLDEPTH;
    result.VS20Caps.NumTemps                = D3DVS20_MAX_NUMTEMPS;
    result.VS20Caps.StaticFlowControlDepth  = D3DVS20_MAX_STATICFLOWCONTROLDEPTH;

    result.PS20Caps.Caps                    = D3DPS20CAPS_ARBITRARYSWIZZLE
                                              | D3DPS20CAPS_GRADIENTINSTRUCTIONS
                                              | D3DPS20CAPS_PREDICATION
                                              | D3DPS20CAPS_NODEPENDENTREADLIMIT
                                              | D3DPS20CAPS_NOTEXINSTRUCTIONLIMIT;
    result.PS20Caps.DynamicFlowControlDepth = D3DPS20_MAX_DYNAMICFLOWCONTROLDEPTH;
    result.PS20Caps.NumTemps                = D3DPS20_MAX_NUMTEMPS;
    result.PS20Caps.StaticFlowControlDepth  = D3DPS20_MAX_STATICFLOWCONTROLDEPTH;
    result.PS20Caps.NumInstructionSlots     = D3DPS20_MAX_NUMINSTRUCTIONSLOTS;

    result.MaxVShaderInstructionsExecuted   = kNoLimit;
    result.MaxPShaderInstructionsExecuted   = kNoLimit;
  }

  if (shaderModel == kShaderModel3) {
    // Vertex texture samplers are only available as part of SM3
    result.VertexTextureFilterCaps           = D3DPTFILTERCAPS_MINFPOINT
                                               | D3DPTFILTERCAPS_MINFLINEAR
                                               | D3DPTFILTERCAPS_MAGFPOINT
                                               | D3DPTFILTERCAPS_MAGFLINEAR;
    result.MaxVertexShader30InstructionSlots = kMaxSlots30;
    result.MaxPixelShader30InstructionSlots  = kMaxSlots30;
  }
}

} // namespace

D3D9Adapter::D3D9Adapter(const SwvkInstance& instance,
                         Rc<SwvkAdapter>     adapter,
                         const D3D9Options&  options,
                         bool                isExtended,
                         UINT                ordinal,
                         dakt::string        displayName)
    : m_adapter(dakt::move(adapter))
    , m_options(&options)
    , m_capabilities(instance, m_adapter->handle())
    , m_is_extended(isExtended)
    , m_ordinal(ordinal)
    , m_display_name(dakt::move(displayName))
    , m_identity(createIdentity(m_capabilities.getProperties(), options))
    , m_formats(*m_adapter, m_identity.vendorId, isExtended, options) {
}

auto D3D9Adapter::getAdapterIdentifier(D3DADAPTER_IDENTIFIER9* identifier) const -> HRESULT {
  if (identifier == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  const auto DisplayName = wsi::getDisplayName(getMonitor());

  if (!DisplayName) {
    Logger::error("D3D9Adapter::GetAdapterIdentifier: Failed to query monitor info");
    return D3DERR_INVALIDCALL;
  }

  str::strlcpy(identifier->Description, m_identity.description);
  // The GDI device name. Not the actual device name.
  str::strlcpy(identifier->DeviceName, str::fromWs(*DisplayName));
  // This is the driver's dll
  str::strlcpy(identifier->Driver, m_identity.driver);

  identifier->DeviceIdentifier = m_identity.deviceGuid;
  identifier->DeviceId         = m_identity.deviceId;
  identifier->VendorId         = m_identity.vendorId;
  identifier->Revision         = 0U;
  identifier->SubSysId         = 0U;
  // This doesn't check with the driver on Direct3D9Ex and is always 1
  identifier->WHQLLevel        = m_is_extended ? 1U : 0U;
  identifier->DriverVersion    = dakt::bit_cast<LARGE_INTEGER>(dakt::numeric_limits<int64t>::max());

  return D3D_OK;
}

auto D3D9Adapter::checkDeviceType(D3D9Format adapterFormat,
                                  D3D9Format backBufferFormat,
                                  bool       windowed) noexcept -> HRESULT {
  return toResult(isSupportedAdapterFormat(adapterFormat)
                  && isSupportedBackBufferFormat(adapterFormat, backBufferFormat, windowed));
}

auto D3D9Adapter::checkDeviceFormat(D3D9Format      adapterFormat,
                                    DWORD           usage,
                                    D3DRESOURCETYPE resourceType,
                                    D3D9Format      checkFormat) const -> HRESULT {
  if (adapterFormat
      == D3D9Format::kUnknown
      || resourceType
      == D3DRTYPE_VERTEXBUFFER
      || resourceType
      == D3DRTYPE_INDEXBUFFER) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (!isSupportedAdapterFormat(adapterFormat)) {
    return D3DERR_NOTAVAILABLE;
  }

  const bool bRenderTarget = (usage & D3DUSAGE_RENDERTARGET) != 0U;
  const bool bDepthStencil = (usage & D3DUSAGE_DEPTHSTENCIL) != 0U;

  if (bDepthStencil && !isDepthStencilFormat(checkFormat)) {
    return D3DERR_NOTAVAILABLE;
  }

  // Offscreen plain surfaces must only use lockable depth stencil formats
  if (resourceType
      == D3DRTYPE_SURFACE
      && !bRenderTarget
      && !bDepthStencil
      && isDepthStencilFormat(checkFormat)
      && !isLockableDepthStencilFormat(checkFormat)) {
    return D3DERR_NOTAVAILABLE;
  }

  // Volume textures can not be used as render targets
  if (bRenderTarget && resourceType == D3DRTYPE_VOLUMETEXTURE) {
    return D3DERR_NOTAVAILABLE;
  }

  if (const auto Result = checkFeatureFormat(usage, resourceType, checkFormat); Result) {
    return *Result;
  }

  // I really don't want to support this...
  if ((usage & D3DUSAGE_DMAP) != 0U) [[unlikely]] {
    Logger::warn("D3D9Adapter::CheckDeviceFormat: D3DUSAGE_DMAP is unsupported");
    return D3DERR_NOTAVAILABLE;
  }

  const D3D9VkFormatMapping Mapping = getFormatMapping(checkFormat);
  const bool bSrgb = (usage & (D3DUSAGE_QUERY_SRGBREAD | D3DUSAGE_QUERY_SRGBWRITE)) != 0U;

  if (!Mapping.isValid() || (bSrgb && Mapping.formatSrgb() == VK_FORMAT_UNDEFINED)) {
    return D3DERR_NOTAVAILABLE;
  }

  if (resourceType
      == D3DRTYPE_CUBETEXTURE
      && Mapping.aspect
      != VK_IMAGE_ASPECT_COLOR_BIT
      && !m_options->supportCubeDepthFormats) {
    return D3DERR_NOTAVAILABLE;
  }

  // Let's actually ask Vulkan now that we got some quirks out the way!
  const VkFormat Converted = Mapping.conversionFormatInfo.format;
  return checkDeviceVkFormat(
    Converted != VK_FORMAT_UNDEFINED ? Converted : Mapping.format(), usage, resourceType);
}

auto D3D9Adapter::checkFeatureFormat(DWORD           usage,
                                     D3DRESOURCETYPE resourceType,
                                     D3D9Format      format) const -> dakt::optional<HRESULT> {
  const bool bRenderTarget = (usage & D3DUSAGE_RENDERTARGET) != 0U;
  const bool bSurface      = resourceType == D3DRTYPE_SURFACE;
  const bool bNvidia       = isVendor(SwvkGpuVendor::kNvidia);
  const bool bAmd          = isVendor(SwvkGpuVendor::kAmd);

  if (bRenderTarget) {
    if (format == D3D9Format::kA8 && m_options->disableA8Rt) {
      return D3DERR_NOTAVAILABLE;
    }

    // NULL RT format hack (supported across all vendors)
    if (format == D3D9Format::kNullFormat && (bSurface || resourceType == D3DRTYPE_TEXTURE)) {
      return D3D_OK;
    }

    // AMD/Intel's driver hack for RESZ (not advertised at all by modern Intel drivers)
    if (format == D3D9Format::kRESZ && bSurface) {
      return toResult(bAmd);
    }
  }

  if (!bSurface) {
    return dakt::nullopt;
  }

  switch (format) {
    // Nvidia/Intel's driver hack for ATOC
    case D3D9Format::kATOC: return toResult(!bAmd);

    // Nvidia's driver hack for SSAA (supported on Nvidia drivers, ever since the GeForce 6 series)
    case D3D9Format::kSSAA:
      if (bNvidia) {
        Logger::warn(
          "D3D9Adapter::CheckDeviceFormat: Transparency supersampling (SSAA) is unsupported");
      }
      return D3DERR_NOTAVAILABLE;

    // Nvidia specific depth bounds test hack (supported ever since the GeForce 6 series)
    case D3D9Format::kNVDB:
      return toResult(
        bNvidia && m_capabilities.getFeatures().core.features.depthBounds != VK_FALSE);

    // AMD specific render to vertex buffer hack (not supported on modern AMD drivers)
    case D3D9Format::kR2VB:
      if (bAmd) {
        Logger::info(
          "D3D9Adapter::CheckDeviceFormat: Render to vertex buffer (R2VB) is unsupported");
      }
      return D3DERR_NOTAVAILABLE;

    // AMD specific INST (geometry instancing) hack for SM2-only capable cards
    case D3D9Format::kINST: return toResult(bAmd);

    // AMD/Nvidia CENT(roid) hack (not advertised by either AMD or Nvidia drivers)
    case D3D9Format::kCENT: return D3DERR_NOTAVAILABLE;

    default               : return dakt::nullopt;
  }
}

auto D3D9Adapter::checkDeviceMultiSampleType(D3D9Format          surfaceFormat,
                                             D3DMULTISAMPLE_TYPE multiSampleType,
                                             DWORD*              qualityLevels) const -> HRESULT {
  if (qualityLevels != nullptr) {
    *qualityLevels = 1U;
  }

  if (multiSampleType > D3DMULTISAMPLE_16_SAMPLES || surfaceFormat == D3D9Format::kUnknown)
    [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  // Wargame: European Escalation expects a D3DMULTISAMPLE_NONE NULL format check to succeed,
  // otherwise it will crash
  if (surfaceFormat != D3D9Format::kNullFormat && !convertFormatUnfixed(surfaceFormat).isValid()) {
    return D3DERR_NOTAVAILABLE;
  }

  if (multiSampleType != D3DMULTISAMPLE_NONE && isSingleSampled(surfaceFormat)) {
    return D3DERR_NOTAVAILABLE;
  }

  const uint32t SampleCount = dakt::max(static_cast<uint32t>(multiSampleType), 1U);

  if (!dakt::has_single_bit(SampleCount)) {
    return D3DERR_NOTAVAILABLE;
  }

  const VkSampleCountFlags Available =
    getSampleCounts(surfaceFormat, static_cast<VkSampleCountFlagBits>(SampleCount));

  if ((Available & SampleCount) == 0U) {
    return D3DERR_NOTAVAILABLE;
  }

  // The quality level selects the sample count, as the base 2 logarithm
  if (qualityLevels != nullptr && multiSampleType == D3DMULTISAMPLE_NONMASKABLE) {
    *qualityLevels = static_cast<DWORD>(dakt::bit_width(Available));
  }

  return D3D_OK;
}

auto D3D9Adapter::getSampleCounts(D3D9Format format, VkSampleCountFlagBits requested) const
  -> VkSampleCountFlags {
  const VkPhysicalDeviceLimits& limits  = m_capabilities.getProperties().core.properties.limits;
  const D3D9VkFormatMapping     Unfixed = convertFormatUnfixed(format);

  if (!Unfixed.isValid()) {
    return limits.framebufferDepthSampleCounts & limits.framebufferColorSampleCounts;
  }

  const bool               bDepthStencil = isDepthStencilFormat(format);
  const VkSampleCountFlags Generic =
    bDepthStencil ? limits.framebufferDepthSampleCounts : limits.framebufferColorSampleCounts;

  if ((Generic & requested) != 0U) {
    return Generic;
  }

  // Adreno 7XX GPUs cannot report general support for 8x MSAA because they do not support it for
  // 128 bit formats. So take the format into consideration when checking whether the sample count
  // is supported.
  SwvkFormatQuery query;
  query.format = getFormatMapping(format).format();
  query.type   = VK_IMAGE_TYPE_2D; // D3D9 only allows using MSAA with 2D textures
  query.tiling = VK_IMAGE_TILING_OPTIMAL;
  query.usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

  if (bDepthStencil) {
    query.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  } else {
    query.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

    if (Unfixed.formatSrgb() != VK_FORMAT_UNDEFINED) {
      query.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    }
  }

  if (Unfixed.conversionFormatInfo.formatType != D3D9ConversionFormat::kNone) {
    query.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
  }

  if (m_capabilities.getFeatures().extAttachmentFeedbackLoopLayout.attachmentFeedbackLoopLayout
      != VK_FALSE) {
    query.usage |= VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
  }

  const auto Limits = m_adapter->getFormatLimits(query);
  return Limits ? Limits->sampleCounts : 0U;
}

auto D3D9Adapter::checkDepthStencilMatch(D3D9Format renderTargetFormat,
                                         D3D9Format depthStencilFormat) const -> HRESULT {
  return toResult(isDepthStencilFormat(depthStencilFormat)
                  && getFormatMapping(depthStencilFormat).isValid()
                  && (renderTargetFormat
                      == D3D9Format::kNullFormat
                      || getFormatMapping(renderTargetFormat).isValid()));
}

auto D3D9Adapter::checkDeviceFormatConversion(D3D9Format sourceFormat,
                                              D3D9Format targetFormat) noexcept -> HRESULT {
  const bool bSource = sourceFormat
                       != D3D9Format::kUnknown
                       && (isSupportedBackBufferFormat(sourceFormat)
                           || (isFourCcFormat(sourceFormat) && !isVendorFormat(sourceFormat)));

  return toResult(bSource && isConversionTarget(targetFormat));
}

auto D3D9Adapter::getDeviceCaps(D3DDEVTYPE deviceType, D3DCAPS9* caps) const -> HRESULT {
  if (caps == nullptr) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (deviceType == D3DDEVTYPE_SW) [[unlikely]] {
    return D3DERR_NOTAVAILABLE;
  }

  caps->DeviceType     = deviceType;
  caps->AdapterOrdinal = m_ordinal;

  setGeneralCaps(*caps, m_is_extended);
  setRasterizerCaps(*caps, m_is_extended);
  setTextureCaps(*caps);
  setFixedFunctionCaps(*caps);
  setGeometryCaps(*caps, m_capabilities.getProperties().core.properties.limits);
  setShaderCaps(*caps, m_options->shaderModel);

  // Without adapter groups, each adapter is in a group of its own. The master adapter for us is
  // adapter 0.
  caps->MasterAdapterOrdinal    = 0U;
  caps->AdapterOrdinalInGroup   = 0U;
  caps->NumberOfAdaptersInGroup = 1U;

  if (!m_adapter_group.empty()) {
    const auto Iter = dakt::ranges::find(m_adapter_group, this);
    const auto GroupIndex =
      static_cast<UINT>(dakt::ranges::distance(m_adapter_group.begin(), Iter));

    caps->MasterAdapterOrdinal  = m_adapter_group.front()->getOrdinal();
    caps->AdapterOrdinalInGroup = GroupIndex;
    // Subordinate adapters report 0
    caps->NumberOfAdaptersInGroup =
      GroupIndex != 0U ? 0U : static_cast<UINT>(m_adapter_group.size());
  }

  return D3D_OK;
}

auto D3D9Adapter::getMonitor() const -> HMONITOR {
  if (m_display_name.empty()) {
    return wsi::getDefaultMonitor();
  }

  for (uint32t index = 0U; true; index++) {
    const HMONITOR Monitor = wsi::enumMonitors(index);

    if (Monitor == nullptr) {
      break;
    }

    const auto DisplayName = wsi::getDisplayName(Monitor);

    if (DisplayName && str::fromWs(*DisplayName) == m_display_name) {
      return Monitor;
    }
  }

  static dakt::atomic<bool> errorShown = {false};

  if (!errorShown.exchange(true)) {
    Logger::warn(str::format(
      "D3D9Adapter::GetMonitor: No monitor found for ", m_display_name, ", using default monitor"));
  }

  return wsi::getDefaultMonitor();
}

auto D3D9Adapter::getAdapterModeCountEx(const D3DDISPLAYMODEFILTER* filter) -> UINT {
  // We don't offer any interlaced formats here so early out and avoid destroying mode cache
  if (filter == nullptr || filter->ScanLineOrdering == D3DSCANLINEORDERING_INTERLACED) {
    return 0U;
  }

  cacheModes(enumerateFormat(filter->Format));
  return static_cast<UINT>(m_modes.size());
}

auto D3D9Adapter::enumAdapterModesEx(const D3DDISPLAYMODEFILTER* filter,
                                     UINT                        index,
                                     D3DDISPLAYMODEEX*           mode) -> HRESULT {
  if (mode == nullptr || filter == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  const D3D9Format Format = enumerateFormat(filter->Format);

  if (FAILED(checkDeviceFormat(Format, D3DUSAGE_RENDERTARGET, D3DRTYPE_SURFACE, Format))) {
    return D3DERR_INVALIDCALL;
  }

  cacheModes(Format);

  // We don't return any scanline orderings that aren't progressive. The format filtering is already
  // handled for us by cache modes, so we can early out here and then just index.
  if (filter->ScanLineOrdering == D3DSCANLINEORDERING_INTERLACED || index >= m_modes.size()) {
    return D3DERR_INVALIDCALL;
  }

  *mode = m_modes[index];
  return D3D_OK;
}

auto D3D9Adapter::getAdapterDisplayModeEx(D3DDISPLAYMODEEX*   mode,
                                          D3DDISPLAYROTATION* rotation) const -> HRESULT {
  if (mode == nullptr || mode->Size != sizeof(D3DDISPLAYMODEEX)) [[unlikely]] {
    return D3DERR_INVALIDCALL;
  }

  if (rotation != nullptr) {
    *rotation = D3DDISPLAYROTATION_IDENTITY;
  }

  const auto Current = queryDisplayMode(getMonitor());

  if (!Current) {
    Logger::error("D3D9Adapter::GetAdapterDisplayModeEx: Failed to enum display settings");
    return D3DERR_INVALIDCALL;
  }

  *mode = convertDisplayMode(*Current);
  return D3D_OK;
}

auto D3D9Adapter::getAdapterLuid(LUID* luid) const -> HRESULT {
  if (luid == nullptr) {
    return D3DERR_INVALIDCALL;
  }

  const VkPhysicalDeviceVulkan11Properties& properties = m_capabilities.getProperties().vk11;

  *luid = properties.deviceLUIDValid != VK_FALSE ? dakt::bit_cast<LUID>(properties.deviceLUID)
                                                 : getAdapterLUID(m_ordinal);
  return D3D_OK;
}

auto D3D9Adapter::checkDeviceVkFormat(VkFormat        format,
                                      DWORD           usage,
                                      D3DRESOURCETYPE resourceType) const -> HRESULT {
  VkFormatFeatureFlags2 required = 0U;

  if (resourceType != D3DRTYPE_SURFACE) {
    required |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;
  }

  if ((usage & D3DUSAGE_RENDERTARGET) != 0U) {
    required |= VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;

    if ((usage & D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING) != 0U) {
      required |= VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT;
    }
  }

  required                                 |= (usage & D3DUSAGE_DEPTHSTENCIL) != 0U
                                                ? VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT
                                                : VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;

  VkFormatFeatureFlags2 requiredForMipmaps  = required;

  if ((usage & D3DUSAGE_AUTOGENMIPMAP) != 0U) {
    requiredForMipmaps |=
      VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;
  }

  const SwvkFormatFeatures    Support   = m_adapter->getFormatFeatures(format);
  const VkFormatFeatureFlags2 Available = Support.optimal | Support.linear;

  if ((Available & required) != required) {
    return D3DERR_NOTAVAILABLE;
  }

  return (Available & requiredForMipmaps) == requiredForMipmaps ? D3D_OK : D3DOK_NOAUTOGEN;
}

void D3D9Adapter::cacheModes(D3D9Format format) {
  // We already cached the modes for this format. No need to do it again.
  if (!m_modes.empty() && m_mode_cache_format == format) {
    return;
  }

  m_modes.clear();
  m_mode_cache_format = format;

  // Skip unsupported formats
  if (!isSupportedModeFormat(format)) {
    return;
  }

  // Filter the modes considering the config option filters
  filterModesByFormat(format, true);

  // If no modes are returned based on the previous filtered search, then fall back to an unfiltered
  // search
  const bool bHasFilters = !m_options->forceAspectRatio.empty()
                           || m_options->forceRefreshRate
                           != 0U
                           || m_options->modeCountCompatibility;

  if (m_modes.empty() && bHasFilters) [[unlikely]] {
    Logger::warn("D3D9Adapter::CacheModes: No modes were found. Discarding filters.");
    filterModesByFormat(format, false);
  }

  // Sort display modes by width, height and refresh rate (descending), in that order. Some games
  // rely on correct ordering, e.g. Prince of Persia (2008) expects the highest refresh rate to be
  // listed first for a particular resolution.
  dakt::ranges::sort(m_modes, [](const D3DDISPLAYMODEEX& a, const D3DDISPLAYMODEEX& b) -> bool {
    return dakt::tie(a.Width, a.Height, b.RefreshRate)
           < dakt::tie(b.Width, b.Height, a.RefreshRate);
  });
}

void D3D9Adapter::filterModesByFormat(D3D9Format format, bool applyOptions) {
  const HMONITOR   Monitor = getMonitor();
  const ModeFilter Filter(*m_options, Monitor);
  const uint32t    BitsPerPixel = getMonitorFormatBpp(format);

  uint32t          index        = 0U;

  // Walk over all modes that the display supports and return those that match the requested format
  // etc.
  for (auto mode = wsi::getDisplayMode(Monitor, index); mode;
       mode      = wsi::getDisplayMode(Monitor, index)) {
    index += 1U;

    // Skip interlaced modes altogether, and modes with incompatible formats
    if (mode->interlaced
        || mode->bitsPerPixel
        != BitsPerPixel
        || (applyOptions && !Filter.accepts(*mode))) {
      continue;
    }

    D3DDISPLAYMODEEX converted = convertDisplayMode(*mode);
    // Fix up the D3DFORMAT to match what we are enumerating
    converted.Format           = static_cast<D3DFORMAT>(format);

    const bool bKnown          = dakt::ranges::any_of(
      m_modes, [&converted](const D3DDISPLAYMODEEX& known) -> bool { return known == converted; });

    if (!bKnown) {
      m_modes.push_back(converted);
    }
  }
}

DAKTLIB_END_NAMESPACE_SWVK
