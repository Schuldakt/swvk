/// @file names.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Text output for Direct3D 9 enumerations
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <ostream>
#include <string_view>

#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/names.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The name of @p e, or an empty string if it is not listed
constexpr auto enumName(D3D9Format e) noexcept -> dakt::string_view {
  switch (e) {
    case D3D9Format::kUnknown          : return "D3D9Format::Unknown";
    case D3D9Format::kR8G8B8           : return "D3D9Format::R8G8B8";
    case D3D9Format::kA8R8G8B8         : return "D3D9Format::A8R8G8B8";
    case D3D9Format::kX8R8G8B8         : return "D3D9Format::X8R8G8B8";
    case D3D9Format::kR5G6B5           : return "D3D9Format::R5G6B5";
    case D3D9Format::kX1R5G5B5         : return "D3D9Format::X1R5G5B5";
    case D3D9Format::kA1R5G5B5         : return "D3D9Format::A1R5G5B5";
    case D3D9Format::kA4R4G4B4         : return "D3D9Format::A4R4G4B4";
    case D3D9Format::kR3G3B2           : return "D3D9Format::R3G3B2";
    case D3D9Format::kA8               : return "D3D9Format::A8";
    case D3D9Format::kA8R3G3B2         : return "D3D9Format::A8R3G3B2";
    case D3D9Format::kX4R4G4B4         : return "D3D9Format::X4R4G4B4";
    case D3D9Format::kA2B10G10R10      : return "D3D9Format::A2B10G10R10";
    case D3D9Format::kA8B8G8R8         : return "D3D9Format::A8B8G8R8";
    case D3D9Format::kX8B8G8R8         : return "D3D9Format::X8B8G8R8";
    case D3D9Format::kG16R16           : return "D3D9Format::G16R16";
    case D3D9Format::kA2R10G10B10      : return "D3D9Format::A2R10G10B10";
    case D3D9Format::kA16B16G16R16     : return "D3D9Format::A16B16G16R16";
    case D3D9Format::kA8P8             : return "D3D9Format::A8P8";
    case D3D9Format::kP8               : return "D3D9Format::P8";
    case D3D9Format::kL8               : return "D3D9Format::L8";
    case D3D9Format::kA8L8             : return "D3D9Format::A8L8";
    case D3D9Format::kA4L4             : return "D3D9Format::A4L4";
    case D3D9Format::kV8U8             : return "D3D9Format::V8U8";
    case D3D9Format::kL6V5U5           : return "D3D9Format::L6V5U5";
    case D3D9Format::kX8L8V8U8         : return "D3D9Format::X8L8V8U8";
    case D3D9Format::kQ8W8V8U8         : return "D3D9Format::Q8W8V8U8";
    case D3D9Format::kV16U16           : return "D3D9Format::V16U16";
    case D3D9Format::kW11V11U10        : return "D3D9Format::W11V11U10";
    case D3D9Format::kA2W10V10U10      : return "D3D9Format::A2W10V10U10";
    case D3D9Format::kUYVY             : return "D3D9Format::UYVY";
    case D3D9Format::kR8G8B8G8         : return "D3D9Format::R8G8_B8G8";
    case D3D9Format::kYUY2             : return "D3D9Format::YUY2";
    case D3D9Format::kG8R8G8B8         : return "D3D9Format::G8R8_G8B8";
    case D3D9Format::kDXT1             : return "D3D9Format::DXT1";
    case D3D9Format::kDXT2             : return "D3D9Format::DXT2";
    case D3D9Format::kDXT3             : return "D3D9Format::DXT3";
    case D3D9Format::kDXT4             : return "D3D9Format::DXT4";
    case D3D9Format::kDXT5             : return "D3D9Format::DXT5";
    case D3D9Format::kD16Lockable      : return "D3D9Format::D16_LOCKABLE";
    case D3D9Format::kD32              : return "D3D9Format::D32";
    case D3D9Format::kD15S1            : return "D3D9Format::D15S1";
    case D3D9Format::kD24S8            : return "D3D9Format::D24S8";
    case D3D9Format::kD24X8            : return "D3D9Format::D24X8";
    case D3D9Format::kD24X4S4          : return "D3D9Format::D24X4S4";
    case D3D9Format::kD16              : return "D3D9Format::D16";
    case D3D9Format::kD32FLockable     : return "D3D9Format::D32F_LOCKABLE";
    case D3D9Format::kD24FS8           : return "D3D9Format::D24FS8";
    case D3D9Format::kD32Lockable      : return "D3D9Format::D32_LOCKABLE";
    case D3D9Format::kS8Lockable       : return "D3D9Format::S8_LOCKABLE";
    case D3D9Format::kL16              : return "D3D9Format::L16";
    case D3D9Format::kVertexData       : return "D3D9Format::VERTEXDATA";
    case D3D9Format::kIndex16          : return "D3D9Format::INDEX16";
    case D3D9Format::kIndex32          : return "D3D9Format::INDEX32";
    case D3D9Format::kQ16W16V16U16     : return "D3D9Format::Q16W16V16U16";
    case D3D9Format::kMulti2Argb8      : return "D3D9Format::MULTI2_ARGB8";
    case D3D9Format::kR16F             : return "D3D9Format::R16F";
    case D3D9Format::kG16R16F          : return "D3D9Format::G16R16F";
    case D3D9Format::kA16B16G16R16F    : return "D3D9Format::A16B16G16R16F";
    case D3D9Format::kR32F             : return "D3D9Format::R32F";
    case D3D9Format::kG32R32F          : return "D3D9Format::G32R32F";
    case D3D9Format::kA32B32G32R32F    : return "D3D9Format::A32B32G32R32F";
    case D3D9Format::kCxV8U8           : return "D3D9Format::CxV8U8";
    case D3D9Format::kA1               : return "D3D9Format::A1";
    case D3D9Format::kA2B10G10R10XrBias: return "D3D9Format::A2B10G10R10_XR_BIAS";
    case D3D9Format::kBinaryBuffer     : return "D3D9Format::BINARYBUFFER";
    case D3D9Format::kATI1             : return "D3D9Format::ATI1";
    case D3D9Format::kATI2             : return "D3D9Format::ATI2";
    case D3D9Format::kINST             : return "D3D9Format::INST";
    case D3D9Format::kDF24             : return "D3D9Format::DF24";
    case D3D9Format::kDF16             : return "D3D9Format::DF16";
    case D3D9Format::kNullFormat       : return "D3D9Format::NULL_FORMAT";
    case D3D9Format::kGET4             : return "D3D9Format::GET4";
    case D3D9Format::kGET1             : return "D3D9Format::GET1";
    case D3D9Format::kNVDB             : return "D3D9Format::NVDB";
    case D3D9Format::kA2M1             : return "D3D9Format::A2M1";
    case D3D9Format::kA2M0             : return "D3D9Format::A2M0";
    case D3D9Format::kATOC             : return "D3D9Format::ATOC";
    case D3D9Format::kINTZ             : return "D3D9Format::INTZ";
    case D3D9Format::kRAWZ             : return "D3D9Format::RAWZ";
    case D3D9Format::kRESZ             : return "D3D9Format::RESZ";
    case D3D9Format::kNV11             : return "D3D9Format::NV11";
    case D3D9Format::kNV12             : return "D3D9Format::NV12";
    case D3D9Format::kP010             : return "D3D9Format::P010";
    case D3D9Format::kP016             : return "D3D9Format::P016";
    case D3D9Format::kY210             : return "D3D9Format::Y210";
    case D3D9Format::kY216             : return "D3D9Format::Y216";
    case D3D9Format::kY410             : return "D3D9Format::Y410";
    case D3D9Format::kAYUV             : return "D3D9Format::AYUV";
    case D3D9Format::kYV12             : return "D3D9Format::YV12";
    case D3D9Format::kOpaque420        : return "D3D9Format::OPAQUE_420";
    case D3D9Format::kAI44             : return "D3D9Format::AI44";
    case D3D9Format::kIA44             : return "D3D9Format::IA44";
    case D3D9Format::kCENT             : return "D3D9Format::CENT";
    case D3D9Format::kR2VB             : return "D3D9Format::R2VB";
    case D3D9Format::kCOPM             : return "D3D9Format::COPM";
    case D3D9Format::kSSAA             : return "D3D9Format::SSAA";
    case D3D9Format::kNVCS             : return "D3D9Format::NVCS";
    case D3D9Format::kNVHS             : return "D3D9Format::NVHS";
    case D3D9Format::kNVHU             : return "D3D9Format::NVHU";
    case D3D9Format::kEXT1             : return "D3D9Format::EXT1";
    case D3D9Format::kFXT1             : return "D3D9Format::FXT1";
    case D3D9Format::kGXT1             : return "D3D9Format::GXT1";
    case D3D9Format::kHXT1             : return "D3D9Format::HXT1";
    case D3D9Format::kAL16             : return "D3D9Format::AL16";
    case D3D9Format::kAR16             : return "D3D9Format::AR16";
    case D3D9Format::kR16              : return "D3D9Format::R16";
    case D3D9Format::kL16FourCc        : return "D3D9Format::L16_FOURCC";
    default                            : return {};
  }
}

/// @returns The name of @p e, or an empty string if it is not listed
constexpr auto enumName(D3DRENDERSTATETYPE e) noexcept -> dakt::string_view {
  switch (e) {
    case D3DRS_ZENABLE                   : return "D3DRS_ZENABLE";
    case D3DRS_FILLMODE                  : return "D3DRS_FILLMODE";
    case D3DRS_SHADEMODE                 : return "D3DRS_SHADEMODE";
    case D3DRS_ZWRITEENABLE              : return "D3DRS_ZWRITEENABLE";
    case D3DRS_ALPHATESTENABLE           : return "D3DRS_ALPHATESTENABLE";
    case D3DRS_LASTPIXEL                 : return "D3DRS_LASTPIXEL";
    case D3DRS_SRCBLEND                  : return "D3DRS_SRCBLEND";
    case D3DRS_DESTBLEND                 : return "D3DRS_DESTBLEND";
    case D3DRS_CULLMODE                  : return "D3DRS_CULLMODE";
    case D3DRS_ZFUNC                     : return "D3DRS_ZFUNC";
    case D3DRS_ALPHAREF                  : return "D3DRS_ALPHAREF";
    case D3DRS_ALPHAFUNC                 : return "D3DRS_ALPHAFUNC";
    case D3DRS_DITHERENABLE              : return "D3DRS_DITHERENABLE";
    case D3DRS_ALPHABLENDENABLE          : return "D3DRS_ALPHABLENDENABLE";
    case D3DRS_FOGENABLE                 : return "D3DRS_FOGENABLE";
    case D3DRS_SPECULARENABLE            : return "D3DRS_SPECULARENABLE";
    case D3DRS_FOGCOLOR                  : return "D3DRS_FOGCOLOR";
    case D3DRS_FOGTABLEMODE              : return "D3DRS_FOGTABLEMODE";
    case D3DRS_FOGSTART                  : return "D3DRS_FOGSTART";
    case D3DRS_FOGEND                    : return "D3DRS_FOGEND";
    case D3DRS_FOGDENSITY                : return "D3DRS_FOGDENSITY";
    case D3DRS_RANGEFOGENABLE            : return "D3DRS_RANGEFOGENABLE";
    case D3DRS_STENCILENABLE             : return "D3DRS_STENCILENABLE";
    case D3DRS_STENCILFAIL               : return "D3DRS_STENCILFAIL";
    case D3DRS_STENCILZFAIL              : return "D3DRS_STENCILZFAIL";
    case D3DRS_STENCILPASS               : return "D3DRS_STENCILPASS";
    case D3DRS_STENCILFUNC               : return "D3DRS_STENCILFUNC";
    case D3DRS_STENCILREF                : return "D3DRS_STENCILREF";
    case D3DRS_STENCILMASK               : return "D3DRS_STENCILMASK";
    case D3DRS_STENCILWRITEMASK          : return "D3DRS_STENCILWRITEMASK";
    case D3DRS_TEXTUREFACTOR             : return "D3DRS_TEXTUREFACTOR";
    case D3DRS_WRAP0                     : return "D3DRS_WRAP0";
    case D3DRS_WRAP1                     : return "D3DRS_WRAP1";
    case D3DRS_WRAP2                     : return "D3DRS_WRAP2";
    case D3DRS_WRAP3                     : return "D3DRS_WRAP3";
    case D3DRS_WRAP4                     : return "D3DRS_WRAP4";
    case D3DRS_WRAP5                     : return "D3DRS_WRAP5";
    case D3DRS_WRAP6                     : return "D3DRS_WRAP6";
    case D3DRS_WRAP7                     : return "D3DRS_WRAP7";
    case D3DRS_CLIPPING                  : return "D3DRS_CLIPPING";
    case D3DRS_LIGHTING                  : return "D3DRS_LIGHTING";
    case D3DRS_AMBIENT                   : return "D3DRS_AMBIENT";
    case D3DRS_FOGVERTEXMODE             : return "D3DRS_FOGVERTEXMODE";
    case D3DRS_COLORVERTEX               : return "D3DRS_COLORVERTEX";
    case D3DRS_LOCALVIEWER               : return "D3DRS_LOCALVIEWER";
    case D3DRS_NORMALIZENORMALS          : return "D3DRS_NORMALIZENORMALS";
    case D3DRS_DIFFUSEMATERIALSOURCE     : return "D3DRS_DIFFUSEMATERIALSOURCE";
    case D3DRS_SPECULARMATERIALSOURCE    : return "D3DRS_SPECULARMATERIALSOURCE";
    case D3DRS_AMBIENTMATERIALSOURCE     : return "D3DRS_AMBIENTMATERIALSOURCE";
    case D3DRS_EMISSIVEMATERIALSOURCE    : return "D3DRS_EMISSIVEMATERIALSOURCE";
    case D3DRS_VERTEXBLEND               : return "D3DRS_VERTEXBLEND";
    case D3DRS_CLIPPLANEENABLE           : return "D3DRS_CLIPPLANEENABLE";
    case D3DRS_POINTSIZE                 : return "D3DRS_POINTSIZE";
    case D3DRS_POINTSIZE_MIN             : return "D3DRS_POINTSIZE_MIN";
    case D3DRS_POINTSPRITEENABLE         : return "D3DRS_POINTSPRITEENABLE";
    case D3DRS_POINTSCALEENABLE          : return "D3DRS_POINTSCALEENABLE";
    case D3DRS_POINTSCALE_A              : return "D3DRS_POINTSCALE_A";
    case D3DRS_POINTSCALE_B              : return "D3DRS_POINTSCALE_B";
    case D3DRS_POINTSCALE_C              : return "D3DRS_POINTSCALE_C";
    case D3DRS_MULTISAMPLEANTIALIAS      : return "D3DRS_MULTISAMPLEANTIALIAS";
    case D3DRS_MULTISAMPLEMASK           : return "D3DRS_MULTISAMPLEMASK";
    case D3DRS_PATCHEDGESTYLE            : return "D3DRS_PATCHEDGESTYLE";
    case D3DRS_DEBUGMONITORTOKEN         : return "D3DRS_DEBUGMONITORTOKEN";
    case D3DRS_POINTSIZE_MAX             : return "D3DRS_POINTSIZE_MAX";
    case D3DRS_INDEXEDVERTEXBLENDENABLE  : return "D3DRS_INDEXEDVERTEXBLENDENABLE";
    case D3DRS_COLORWRITEENABLE          : return "D3DRS_COLORWRITEENABLE";
    case D3DRS_TWEENFACTOR               : return "D3DRS_TWEENFACTOR";
    case D3DRS_BLENDOP                   : return "D3DRS_BLENDOP";
    case D3DRS_POSITIONDEGREE            : return "D3DRS_POSITIONDEGREE";
    case D3DRS_NORMALDEGREE              : return "D3DRS_NORMALDEGREE";
    case D3DRS_SCISSORTESTENABLE         : return "D3DRS_SCISSORTESTENABLE";
    case D3DRS_SLOPESCALEDEPTHBIAS       : return "D3DRS_SLOPESCALEDEPTHBIAS";
    case D3DRS_ANTIALIASEDLINEENABLE     : return "D3DRS_ANTIALIASEDLINEENABLE";
    case D3DRS_MINTESSELLATIONLEVEL      : return "D3DRS_MINTESSELLATIONLEVEL";
    case D3DRS_MAXTESSELLATIONLEVEL      : return "D3DRS_MAXTESSELLATIONLEVEL";
    case D3DRS_ADAPTIVETESS_X            : return "D3DRS_ADAPTIVETESS_X";
    case D3DRS_ADAPTIVETESS_Y            : return "D3DRS_ADAPTIVETESS_Y";
    case D3DRS_ADAPTIVETESS_Z            : return "D3DRS_ADAPTIVETESS_Z";
    case D3DRS_ADAPTIVETESS_W            : return "D3DRS_ADAPTIVETESS_W";
    case D3DRS_ENABLEADAPTIVETESSELLATION: return "D3DRS_ENABLEADAPTIVETESSELLATION";
    case D3DRS_TWOSIDEDSTENCILMODE       : return "D3DRS_TWOSIDEDSTENCILMODE";
    case D3DRS_CCW_STENCILFAIL           : return "D3DRS_CCW_STENCILFAIL";
    case D3DRS_CCW_STENCILZFAIL          : return "D3DRS_CCW_STENCILZFAIL";
    case D3DRS_CCW_STENCILPASS           : return "D3DRS_CCW_STENCILPASS";
    case D3DRS_CCW_STENCILFUNC           : return "D3DRS_CCW_STENCILFUNC";
    case D3DRS_COLORWRITEENABLE1         : return "D3DRS_COLORWRITEENABLE1";
    case D3DRS_COLORWRITEENABLE2         : return "D3DRS_COLORWRITEENABLE2";
    case D3DRS_COLORWRITEENABLE3         : return "D3DRS_COLORWRITEENABLE3";
    case D3DRS_BLENDFACTOR               : return "D3DRS_BLENDFACTOR";
    case D3DRS_SRGBWRITEENABLE           : return "D3DRS_SRGBWRITEENABLE";
    case D3DRS_DEPTHBIAS                 : return "D3DRS_DEPTHBIAS";
    case D3DRS_WRAP8                     : return "D3DRS_WRAP8";
    case D3DRS_WRAP9                     : return "D3DRS_WRAP9";
    case D3DRS_WRAP10                    : return "D3DRS_WRAP10";
    case D3DRS_WRAP11                    : return "D3DRS_WRAP11";
    case D3DRS_WRAP12                    : return "D3DRS_WRAP12";
    case D3DRS_WRAP13                    : return "D3DRS_WRAP13";
    case D3DRS_WRAP14                    : return "D3DRS_WRAP14";
    case D3DRS_WRAP15                    : return "D3DRS_WRAP15";
    case D3DRS_SEPARATEALPHABLENDENABLE  : return "D3DRS_SEPARATEALPHABLENDENABLE";
    case D3DRS_SRCBLENDALPHA             : return "D3DRS_SRCBLENDALPHA";
    case D3DRS_DESTBLENDALPHA            : return "D3DRS_DESTBLENDALPHA";
    case D3DRS_BLENDOPALPHA              : return "D3DRS_BLENDOPALPHA";
    default                              : return {};
  }
}

/// @brief Writes the name of an enumerator, or its value if it is not listed
template <typename Enum> auto writeEnum(dakt::ostream& os, Enum e) -> dakt::ostream& {
  const dakt::string_view Name = enumName(e);

  if (Name.empty()) {
    return os << static_cast<int32t>(e);
  }

  return os << Name;
}

} // namespace

auto operator<<(dakt::ostream& os, D3D9Format e) -> dakt::ostream& {
  return writeEnum(os, e);
}

DAKTLIB_END_NAMESPACE_SWVK

auto operator<<(dakt::ostream& os, D3DRENDERSTATETYPE e) -> dakt::ostream& {
  return dakt::swvk::writeEnum(os, e);
}
