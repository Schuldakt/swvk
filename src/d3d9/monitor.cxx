/// @file monitor.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Display formats and display modes
/// @version 0.1
/// @date 2026-12-25

#include <core/config>
#include <core/error>
#include <core/result>

#include <com/include.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/monitor.hxx>
#include <log/log.hxx>
#include <util/string.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto getMonitorFormatBpp(D3D9Format format) -> uint32t {
  constexpr uint32t kBpp16 = 16U;
  constexpr uint32t kBpp32 = 32U;

  switch (format) {
    case D3D9Format::kA8R8G8B8:
    case D3D9Format::kX8R8G8B8: // This is still 32 bit even though the alpha is unspecified.
    case D3D9Format::kA2R10G10B10: return kBpp32;

    case D3D9Format::kA1R5G5B5   :
    case D3D9Format::kX1R5G5B5   :
    case D3D9Format::kR5G6B5     : return kBpp16;

    default:
      Logger::warn(str::format("GetMonitorFormatBpp: Unknown format: ", format));
      return kBpp32;
  }
}

auto isSupportedAdapterFormat(D3D9Format format) noexcept -> bool {
  return isSupportedModeFormat(format) || format == D3D9Format::kX1R5G5B5;
}

auto isSupportedModeFormat(D3D9Format format) noexcept -> bool {
  // Native drivers list no modes for X1R5G5B5, and some apps, such as the BGE SettingsApplication,
  // rely on it not being advertised.
  return format
         == D3D9Format::kA2R10G10B10
         || format
         == D3D9Format::kX8R8G8B8
         || format
         == D3D9Format::kR5G6B5;
}

auto isSupportedBackBufferFormat(D3D9Format adapterFormat,
                                 D3D9Format backBufferFormat,
                                 bool       windowed) noexcept -> bool {
  if (!windowed) {
    // X1R5G5B5 is not advertised by native drivers as a full screen adapter format
    return isSupportedModeFormat(adapterFormat)
           && (backBufferFormat
               == adapterFormat
               || (adapterFormat
                   == D3D9Format::kX8R8G8B8
                   && backBufferFormat
                   == D3D9Format::kA8R8G8B8));
  }

  // A2R10G10B10 is not advertised by native drivers as a windowed backbuffer format
  return backBufferFormat
         != D3D9Format::kA2R10G10B10
         && isSupportedBackBufferFormat(backBufferFormat);
}

auto isSupportedBackBufferFormat(D3D9Format backBufferFormat) noexcept -> bool {
  return isSupportedAdapterFormat(backBufferFormat)
         || backBufferFormat
         == D3D9Format::kA8R8G8B8
         || backBufferFormat
         == D3D9Format::kA1R5G5B5
         || backBufferFormat
         == D3D9Format::kUnknown;
}

auto convertDisplayMode(const D3DDISPLAYMODEEX& mode) -> wsi::WsiMode {
  return {
   .width        = mode.Width,
   .height       = mode.Height,
   .refreshRate  = {.numerator = mode.RefreshRate, .denominator = 1U},
   .bitsPerPixel = getMonitorFormatBpp(enumerateFormat(mode.Format)),
   .interlaced   = mode.ScanLineOrdering == D3DSCANLINEORDERING_INTERLACED,
  };
}

auto convertDisplayMode(const wsi::WsiMode& wsiMode) noexcept -> D3DDISPLAYMODEEX {
  const wsi::WsiRational& rate = wsiMode.refreshRate;
  const uint32t RefreshRate    = rate.denominator != 0U ? rate.numerator / rate.denominator : 0U;

  return {
   .Size        = sizeof(D3DDISPLAYMODEEX),
   .Width       = wsiMode.width,
   .Height      = wsiMode.height,
   .RefreshRate = RefreshRate > 1U ? RefreshRate : 0U,
   .Format      = D3DFMT_X8R8G8B8,
   .ScanLineOrdering =
     wsiMode.interlaced ? D3DSCANLINEORDERING_INTERLACED : D3DSCANLINEORDERING_PROGRESSIVE,
  };
}

auto queryDisplayMode(HMONITOR monitor) -> dakt::Result<wsi::WsiMode> {
  constexpr uint32t kBitsPerPixel = 32U;

  if (const auto Mode = wsi::getCurrentDisplayMode(monitor); Mode && Mode->width != 0U) {
    return *Mode;
  }

  if (const auto Mode = wsi::getDesktopDisplayMode(monitor); Mode && Mode->width != 0U) {
    return *Mode;
  }

  const wsi::WsiSize Size = wsi::getMonitorClientSize(monitor);

  if (Size.width == 0U || Size.height == 0U) {
    return dakt::err(dakt::CoreError::kNotFound);
  }

  return wsi::WsiMode{
   .width        = Size.width,
   .height       = Size.height,
   .refreshRate  = {.numerator = 0U, .denominator = 1U},
   .bitsPerPixel = kBitsPerPixel,
   .interlaced   = false,
  };
}

DAKTLIB_END_NAMESPACE_SWVK
