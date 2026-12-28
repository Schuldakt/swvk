/// @file interface_queries.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the game asks the Direct3D 9 interface, and the answers it got from Microsoft's
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_D3D9_INTERFACE_QUERIES_HXX
#define SWVK_TESTS_D3D9_INTERFACE_QUERIES_HXX

#include <core/config>

#include <array>
#include <string_view>

#include <com/include.hxx>
#include <d3d9/include.hxx>

// From the API trace, see docs/SWTOR_API_TRACE.md: every combination of arguments of the whole
// session, from "analyze_trace.py queries". All of them are for adapter 0, a HAL device and the
// display format X8R8G8B8. Microsoft's answers are those of an RTX 4080.
//
// Where the two answers differ, the port does what DXVK does.

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test {

/// @brief A call of @c CheckDeviceFormat
struct FormatQuery {
    DWORD           usage     = 0U;
    D3DRESOURCETYPE type      = D3DRTYPE_SURFACE;
    D3DFORMAT       format    = D3DFMT_UNKNOWN;
    HRESULT         microsoft = D3D_OK;
    HRESULT         port      = D3D_OK;
};

/// @brief A call of @c CheckDeviceMultiSampleType, the same with and without @c Windowed
struct SampleQuery {
    D3DFORMAT           format  = D3DFMT_UNKNOWN;
    D3DMULTISAMPLE_TYPE samples = D3DMULTISAMPLE_NONE;
    /// Both answers
    HRESULT result              = D3D_OK;
};

/// @brief One number of the capabilities
template <typename T> struct CapsField {
    dakt::string_view name;
    T D3DCAPS9::* member    = nullptr;
    T             microsoft = {};
    T             port      = {};
};

// clang-format off

inline constexpr auto kFormatQueries = dakt::to_array<FormatQuery>({
  {.usage = D3DUSAGE_DEPTHSTENCIL, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_D24S8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = D3DUSAGE_RENDERTARGET, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_R32F, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_VOLUMETEXTURE, .format = D3DFMT_A8R8G8B8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = D3DUSAGE_DEPTHSTENCIL, .type = D3DRTYPE_SURFACE, .format = D3DFMT_D24S8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_R8G8B8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A8R8G8B8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_X8R8G8B8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A8B8G8R8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = D3DUSAGE_AUTOGENMIPMAP, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A8R8G8B8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = D3DUSAGE_DYNAMIC, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A8R8G8B8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = D3DUSAGE_AUTOGENMIPMAP, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A8, .microsoft = D3DOK_NOAUTOGEN, .port = D3D_OK},
  {.usage = D3DUSAGE_DYNAMIC, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT1, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = D3DUSAGE_AUTOGENMIPMAP, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT1, .microsoft = D3DOK_NOAUTOGEN, .port = D3DOK_NOAUTOGEN},
  {.usage = D3DUSAGE_DYNAMIC, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT1, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT3, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = D3DUSAGE_AUTOGENMIPMAP, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT3, .microsoft = D3DOK_NOAUTOGEN, .port = D3DOK_NOAUTOGEN},
  {.usage = D3DUSAGE_DYNAMIC, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT3, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT5, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = D3DUSAGE_AUTOGENMIPMAP, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT5, .microsoft = D3DOK_NOAUTOGEN, .port = D3DOK_NOAUTOGEN},
  {.usage = D3DUSAGE_DYNAMIC, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT5, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_R5G6B5, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_X1R5G5B5, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A8P8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_P8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A1R5G5B5, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A4R4G4B4, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_R3G3B2, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A8R3G3B2, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_X4R4G4B4, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A2B10G10R10, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_X8B8G8R8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_G16R16, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A2R10G10B10, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A16B16G16R16, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_L8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A8L8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A4L4, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_L16, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_V8U8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_L6V5U5, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_X8L8V8U8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_Q8W8V8U8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_V16U16, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_A2W10V10U10, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_Q16W16V16U16, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_CxV8U8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_UYVY, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_R8G8_B8G8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_YUY2, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_G8R8_G8B8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT2, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_TEXTURE, .format = D3DFMT_DXT4, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_R8G8B8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A8R8G8B8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_X8R8G8B8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_R5G6B5, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_X1R5G5B5, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A8P8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_P8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A1R5G5B5, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A4R4G4B4, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_R3G3B2, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A8R3G3B2, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_X4R4G4B4, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A2B10G10R10, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A8B8G8R8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_X8B8G8R8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_G16R16, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A2R10G10B10, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A16B16G16R16, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_L8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A8L8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A4L4, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_L16, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_V8U8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_L6V5U5, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_X8L8V8U8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_Q8W8V8U8, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_V16U16, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_A2W10V10U10, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_Q16W16V16U16, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_CxV8U8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_UYVY, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_R8G8_B8G8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_YUY2, .microsoft = D3DERR_NOTAVAILABLE, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_G8R8_G8B8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
  {.usage = 0U, .type = D3DRTYPE_CUBETEXTURE, .format = D3DFMT_DXT1, .microsoft = D3D_OK, .port = D3D_OK},
  {.usage = 0U, .type = D3DRTYPE_VOLUMETEXTURE, .format = D3DFMT_R8G8B8, .microsoft = D3DERR_NOTAVAILABLE, .port = D3DERR_NOTAVAILABLE},
});

inline constexpr auto kSampleQueries = dakt::to_array<SampleQuery>({
  {.format = D3DFMT_A8R8G8B8, .samples = D3DMULTISAMPLE_NONE, .result = D3D_OK},
  {.format = D3DFMT_A8R8G8B8, .samples = D3DMULTISAMPLE_2_SAMPLES, .result = D3D_OK},
  {.format = D3DFMT_A8R8G8B8, .samples = D3DMULTISAMPLE_4_SAMPLES, .result = D3D_OK},
  {.format = D3DFMT_A8R8G8B8, .samples = D3DMULTISAMPLE_8_SAMPLES, .result = D3D_OK},
  {.format = D3DFMT_A8R8G8B8, .samples = D3DMULTISAMPLE_16_SAMPLES, .result = D3DERR_NOTAVAILABLE},
  {.format = D3DFMT_D24S8, .samples = D3DMULTISAMPLE_NONE, .result = D3D_OK},
  {.format = D3DFMT_D24S8, .samples = D3DMULTISAMPLE_2_SAMPLES, .result = D3D_OK},
  {.format = D3DFMT_D24S8, .samples = D3DMULTISAMPLE_4_SAMPLES, .result = D3D_OK},
  {.format = D3DFMT_D24S8, .samples = D3DMULTISAMPLE_8_SAMPLES, .result = D3D_OK},
});

/// Without the values that depend on the graphics card
inline constexpr auto kCapsFields = dakt::to_array<CapsField<DWORD>>({
  {.name = "Caps", .member = &D3DCAPS9::Caps, .microsoft = 0x20000U, .port = 0x20000U},
  {.name = "Caps2", .member = &D3DCAPS9::Caps2, .microsoft = 0xE0020000U, .port = 0x60020000U},
  {.name = "Caps3", .member = &D3DCAPS9::Caps3, .microsoft = 0x3A0U, .port = 0x3A0U},
  {.name = "PresentationIntervals", .member = &D3DCAPS9::PresentationIntervals, .microsoft = 0x8000000FU, .port = 0x8000000FU},
  {.name = "CursorCaps", .member = &D3DCAPS9::CursorCaps, .microsoft = 0x1U, .port = 0x1U},
  {.name = "DevCaps", .member = &D3DCAPS9::DevCaps, .microsoft = 0x1BBEF0U, .port = 0x1BBEF0U},
  {.name = "PrimitiveMiscCaps", .member = &D3DCAPS9::PrimitiveMiscCaps, .microsoft = 0x2FCEF2U, .port = 0x1FCFF2U},
  {.name = "RasterCaps", .member = &D3DCAPS9::RasterCaps, .microsoft = 0x7732191U, .port = 0xF732191U},
  {.name = "ZCmpCaps", .member = &D3DCAPS9::ZCmpCaps, .microsoft = 0xFFU, .port = 0xFFU},
  {.name = "SrcBlendCaps", .member = &D3DCAPS9::SrcBlendCaps, .microsoft = 0x3FFFU, .port = 0x3FFFU},
  {.name = "DestBlendCaps", .member = &D3DCAPS9::DestBlendCaps, .microsoft = 0x3FFFU, .port = 0x3FFFU},
  {.name = "AlphaCmpCaps", .member = &D3DCAPS9::AlphaCmpCaps, .microsoft = 0xFFU, .port = 0xFFU},
  {.name = "ShadeCaps", .member = &D3DCAPS9::ShadeCaps, .microsoft = 0x84208U, .port = 0x84208U},
  {.name = "TextureCaps", .member = &D3DCAPS9::TextureCaps, .microsoft = 0x1ECC5U, .port = 0x1ECC5U},
  {.name = "TextureFilterCaps", .member = &D3DCAPS9::TextureFilterCaps, .microsoft = 0x3030700U, .port = 0x7030700U},
  {.name = "CubeTextureFilterCaps", .member = &D3DCAPS9::CubeTextureFilterCaps, .microsoft = 0x3030300U, .port = 0x7030700U},
  {.name = "VolumeTextureFilterCaps", .member = &D3DCAPS9::VolumeTextureFilterCaps, .microsoft = 0x3030300U, .port = 0x7030700U},
  {.name = "TextureAddressCaps", .member = &D3DCAPS9::TextureAddressCaps, .microsoft = 0x3FU, .port = 0x3FU},
  {.name = "VolumeTextureAddressCaps", .member = &D3DCAPS9::VolumeTextureAddressCaps, .microsoft = 0x3FU, .port = 0x3FU},
  {.name = "LineCaps", .member = &D3DCAPS9::LineCaps, .microsoft = 0x1FU, .port = 0x3FU},
  {.name = "MaxTextureWidth", .member = &D3DCAPS9::MaxTextureWidth, .microsoft = 16384U, .port = 16384U},
  {.name = "MaxTextureHeight", .member = &D3DCAPS9::MaxTextureHeight, .microsoft = 16384U, .port = 16384U},
  {.name = "MaxVolumeExtent", .member = &D3DCAPS9::MaxVolumeExtent, .microsoft = 2048U, .port = 8192U},
  {.name = "MaxTextureRepeat", .member = &D3DCAPS9::MaxTextureRepeat, .microsoft = 8192U, .port = 8192U},
  {.name = "MaxTextureAspectRatio", .member = &D3DCAPS9::MaxTextureAspectRatio, .microsoft = 16384U, .port = 16384U},
  {.name = "MaxAnisotropy", .member = &D3DCAPS9::MaxAnisotropy, .microsoft = 16U, .port = 16U},
  {.name = "StencilCaps", .member = &D3DCAPS9::StencilCaps, .microsoft = 0x1FFU, .port = 0x1FFU},
  {.name = "FVFCaps", .member = &D3DCAPS9::FVFCaps, .microsoft = 0x180008U, .port = 0x100008U},
  {.name = "TextureOpCaps", .member = &D3DCAPS9::TextureOpCaps, .microsoft = 0x3FEFFFFU, .port = 0x3FFFFFFU},
  {.name = "MaxTextureBlendStages", .member = &D3DCAPS9::MaxTextureBlendStages, .microsoft = 8U, .port = 8U},
  {.name = "MaxSimultaneousTextures", .member = &D3DCAPS9::MaxSimultaneousTextures, .microsoft = 8U, .port = 8U},
  {.name = "VertexProcessingCaps", .member = &D3DCAPS9::VertexProcessingCaps, .microsoft = 0x13BU, .port = 0x17BU},
  {.name = "MaxActiveLights", .member = &D3DCAPS9::MaxActiveLights, .microsoft = 8U, .port = 8U},
  {.name = "MaxUserClipPlanes", .member = &D3DCAPS9::MaxUserClipPlanes, .microsoft = 8U, .port = 6U},
  {.name = "MaxVertexBlendMatrices", .member = &D3DCAPS9::MaxVertexBlendMatrices, .microsoft = 4U, .port = 4U},
  {.name = "MaxVertexBlendMatrixIndex", .member = &D3DCAPS9::MaxVertexBlendMatrixIndex, .microsoft = 0U, .port = 0U},
  {.name = "MaxPrimitiveCount", .member = &D3DCAPS9::MaxPrimitiveCount, .microsoft = 0xFFFFFFU, .port = 0x555555U},
  {.name = "MaxVertexIndex", .member = &D3DCAPS9::MaxVertexIndex, .microsoft = 0xFFFFFFU, .port = 0xFFFFFFU},
  {.name = "MaxStreams", .member = &D3DCAPS9::MaxStreams, .microsoft = 16U, .port = 16U},
  {.name = "MaxStreamStride", .member = &D3DCAPS9::MaxStreamStride, .microsoft = 255U, .port = 508U},
  {.name = "VertexShaderVersion", .member = &D3DCAPS9::VertexShaderVersion, .microsoft = 0xFFFE0300U, .port = 0xFFFE0300U},
  {.name = "MaxVertexShaderConst", .member = &D3DCAPS9::MaxVertexShaderConst, .microsoft = 256U, .port = 256U},
  {.name = "PixelShaderVersion", .member = &D3DCAPS9::PixelShaderVersion, .microsoft = 0xFFFF0300U, .port = 0xFFFF0300U},
  {.name = "DevCaps2", .member = &D3DCAPS9::DevCaps2, .microsoft = 0x51U, .port = 0x51U},
  {.name = "Reserved5", .member = &D3DCAPS9::Reserved5, .microsoft = 0U, .port = 0U},
  {.name = "DeclTypes", .member = &D3DCAPS9::DeclTypes, .microsoft = 783U, .port = 1023U},
  {.name = "NumSimultaneousRTs", .member = &D3DCAPS9::NumSimultaneousRTs, .microsoft = 4U, .port = 4U},
  {.name = "StretchRectFilterCaps", .member = &D3DCAPS9::StretchRectFilterCaps, .microsoft = 0x3000300U, .port = 0x3000300U},
  {.name = "VertexTextureFilterCaps", .member = &D3DCAPS9::VertexTextureFilterCaps, .microsoft = 0x3030700U, .port = 0x3000300U},
  {.name = "MaxVShaderInstructionsExecuted", .member = &D3DCAPS9::MaxVShaderInstructionsExecuted, .microsoft = 0xFFFFU, .port = 0xFFFFFFFFU},
  {.name = "MaxPShaderInstructionsExecuted", .member = &D3DCAPS9::MaxPShaderInstructionsExecuted, .microsoft = 0xFFFFU, .port = 0xFFFFFFFFU},
  {.name = "MaxVertexShader30InstructionSlots", .member = &D3DCAPS9::MaxVertexShader30InstructionSlots, .microsoft = 4096U, .port = 32768U},
  {.name = "MaxPixelShader30InstructionSlots", .member = &D3DCAPS9::MaxPixelShader30InstructionSlots, .microsoft = 4096U, .port = 32768U},
});

inline constexpr auto kFloatCapsFields = dakt::to_array<CapsField<float>>({
  {.name = "MaxVertexW", .member = &D3DCAPS9::MaxVertexW, .microsoft = 10000000000.0F, .port = 10000000000.0F},
  {.name = "GuardBandLeft", .member = &D3DCAPS9::GuardBandLeft, .microsoft = -100000000.0F, .port = -32768.0F},
  {.name = "GuardBandTop", .member = &D3DCAPS9::GuardBandTop, .microsoft = -100000000.0F, .port = -32768.0F},
  {.name = "GuardBandRight", .member = &D3DCAPS9::GuardBandRight, .microsoft = 100000000.0F, .port = 32768.0F},
  {.name = "GuardBandBottom", .member = &D3DCAPS9::GuardBandBottom, .microsoft = 100000000.0F, .port = 32768.0F},
  {.name = "ExtentsAdjust", .member = &D3DCAPS9::ExtentsAdjust, .microsoft = 0.0F, .port = 0.0F},
  {.name = "MaxNpatchTessellationLevel", .member = &D3DCAPS9::MaxNpatchTessellationLevel, .microsoft = 0.0F, .port = 0.0F},
});

// clang-format on

} // namespace test

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_D3D9_INTERFACE_QUERIES_HXX
