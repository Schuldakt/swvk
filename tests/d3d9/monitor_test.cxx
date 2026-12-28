/// @file monitor_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the display format rules and display mode conversion
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <initializer_list>
#include <string_view>

#include <d3d9/format.hxx>
#include <d3d9/format_table.hxx>
#include <d3d9/include.hxx>
#include <d3d9/monitor.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <wsi/monitor.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using enum D3D9Format;

/// @brief A display format and a back buffer format that can be used with it
struct FormatPair {
    D3D9Format                   adapter                                              = kUnknown;
    D3D9Format                   backBuffer                                           = kUnknown;

    [[nodiscard]] constexpr auto operator==(const FormatPair&) const noexcept -> bool = default;
};

void checkFormats(test::Checker& checker) {
  constexpr uint32t kBpp16      = 16U;
  constexpr uint32t kBpp32      = 32U;

  constexpr auto    kFullscreen = dakt::to_array<FormatPair>({
   {.adapter = kA2R10G10B10, .backBuffer = kA2R10G10B10},
   {   .adapter = kX8R8G8B8,    .backBuffer = kX8R8G8B8},
   {   .adapter = kX8R8G8B8,    .backBuffer = kA8R8G8B8},
   {     .adapter = kR5G6B5,      .backBuffer = kR5G6B5},
  });

  const auto        In = [](D3D9Format format, dakt::initializer_list<D3D9Format> list) -> bool {
    return dakt::ranges::contains(list, format);
  };

  for (const test::FormatRow& row : test::kFormatRows) {
    const D3D9Format Format = row.format;

    checker.check(getMonitorFormatBpp(Format)
                    == (In(Format, {kA1R5G5B5, kX1R5G5B5, kR5G6B5}) ? kBpp16 : kBpp32),
                  "bits per pixel");
    checker.check(isSupportedAdapterFormat(Format)
                    == In(Format, {kA2R10G10B10, kX8R8G8B8, kX1R5G5B5, kR5G6B5}),
                  "adapter format");
    checker.check(isSupportedModeFormat(Format) == In(Format, {kA2R10G10B10, kX8R8G8B8, kR5G6B5}),
                  "mode format");
    checker.check(
      isSupportedBackBufferFormat(Format)
        == In(Format,
              {kA2R10G10B10, kA8R8G8B8, kX8R8G8B8, kA1R5G5B5, kX1R5G5B5, kR5G6B5, kUnknown}),
      "back buffer format");

    for (const test::FormatRow& adapter : test::kFormatRows) {
      checker.check(
        isSupportedBackBufferFormat(adapter.format, Format, true)
          == In(Format, {kA8R8G8B8, kX8R8G8B8, kA1R5G5B5, kX1R5G5B5, kR5G6B5, kUnknown}),
        "windowed back buffer format");
      checker.check(isSupportedBackBufferFormat(adapter.format, Format, false)
                      == dakt::ranges::contains(
                        kFullscreen, FormatPair{.adapter = adapter.format, .backBuffer = Format}),
                    "fullscreen back buffer format");
    }
  }
}

void checkModes(test::Checker& checker) {
  constexpr uint32t          kWidth       = 1'920U;
  constexpr uint32t          kHeight      = 1'080U;
  constexpr uint32t          kRefreshRate = 59U;
  constexpr uint32t          kBpp16       = 16U;

  constexpr D3DDISPLAYMODEEX kMode        = {
   .Size             = sizeof(D3DDISPLAYMODEEX),
   .Width            = kWidth,
   .Height           = kHeight,
   .RefreshRate      = kRefreshRate,
   .Format           = D3DFMT_R5G6B5,
   .ScanLineOrdering = D3DSCANLINEORDERING_INTERLACED,
  };

  wsi::WsiMode wsiMode = convertDisplayMode(kMode);
  checker.check(wsiMode.width
                  == kWidth
                  && wsiMode.height
                  == kHeight
                  && wsiMode.refreshRate.numerator
                  == kRefreshRate
                  && wsiMode.refreshRate.denominator
                  == 1U
                  && wsiMode.bitsPerPixel
                  == kBpp16
                  && wsiMode.interlaced,
                "display mode to window system");

  // 59.94 Hz is reported as 59
  constexpr wsi::WsiRational kNtscRate = {.numerator = 60'000U, .denominator = 1'001U};
  wsiMode.refreshRate                  = kNtscRate;
  D3DDISPLAYMODEEX mode                = convertDisplayMode(wsiMode);
  checker.check(mode.Size
                  == sizeof(D3DDISPLAYMODEEX)
                  && mode.Width
                  == kWidth
                  && mode.Height
                  == kHeight
                  && mode.RefreshRate
                  == kRefreshRate
                  && mode.Format
                  == D3DFMT_X8R8G8B8
                  && mode.ScanLineOrdering
                  == D3DSCANLINEORDERING_INTERLACED,
                "display mode from window system");

  // The default of the display, whatever that is
  for (const wsi::WsiRational& rate : {
        wsi::WsiRational{.numerator = 0U, .denominator = 1U},
        wsi::WsiRational{.numerator = 1U, .denominator = 1U},
        wsi::WsiRational{}
  }) {
    wsiMode.refreshRate = rate;
    checker.check(convertDisplayMode(wsiMode).RefreshRate == 0U, "unknown refresh rate");
  }

  wsiMode.interlaced = false;
  mode               = convertDisplayMode(wsiMode);
  checker.check(mode.ScanLineOrdering
                  == D3DSCANLINEORDERING_PROGRESSIVE
                  && !convertDisplayMode(mode).interlaced,
                "progressive display mode");
}

auto run() -> int {
  test::Checker checker;

  checkFormats(checker);
  checkModes(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
