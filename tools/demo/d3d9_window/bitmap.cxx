/// @file bitmap.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Saves pictures of the back buffer and of the window
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <bit>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9_window/bitmap.hxx>
#include <d3d9_window/options.hxx>
#include <d3d9_window/report.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

namespace {

constexpr usize kBytesPerPixel = 4U;

/// @returns The header of a picture whose first row is the top one
[[nodiscard]] auto makeInfo(Extent extent, WORD bitsPerPixel) noexcept -> BITMAPINFOHEADER {
  return {
   .biSize          = sizeof(BITMAPINFOHEADER),
   .biWidth         = static_cast<LONG>(extent.width),
   .biHeight        = -static_cast<LONG>(extent.height),
   .biPlanes        = 1U,
   .biBitCount      = bitsPerPixel,
   .biCompression   = BI_RGB,
   .biSizeImage     = 0U,
   .biXPelsPerMeter = 0,
   .biYPelsPerMeter = 0,
   .biClrUsed       = 0U,
   .biClrImportant  = 0U,
  };
}

template <typename T> void writeObject(dakt::ofstream& stream, const T& object) {
  const auto Bytes = dakt::bit_cast<dakt::array<char, sizeof(T)>>(object);
  stream.write(Bytes.data(), sizeof(T));
}

/// @brief Writes a BMP file with 24 bits for each pixel, because many programs mistake the
///        fourth byte for transparency
/// @param pixels Rows of BGRA pixels
/// @param pitch Bytes from one row to the next
void writeBitmap(Report&                       report,
                 const dakt::filesystem::path& path,
                 Extent                        extent,
                 dakt::span<const char>        pixels,
                 usize                         pitch) {
  constexpr WORD     kSignature = 0x4D42U; // "BM"
  constexpr WORD     kBits      = 24U;
  constexpr usize    kChannels  = 3U;
  constexpr usize    kAlignment = 4U;
  constexpr DWORD    kOffset    = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);

  const usize        RowSize = ((extent.width * kChannels) + kAlignment - 1U) & ~(kAlignment - 1U);

  dakt::vector<char> row(RowSize);
  dakt::ofstream     stream(path, dakt::ios::binary);

  writeObject(stream,
              BITMAPFILEHEADER{
               .bfType      = kSignature,
               .bfSize      = kOffset + static_cast<DWORD>(RowSize * extent.height),
               .bfReserved1 = 0U,
               .bfReserved2 = 0U,
               .bfOffBits   = kOffset,
              });
  writeObject(stream, makeInfo(extent, kBits));

  for (usize y = 0U; y < extent.height; y++) {
    for (usize x = 0U; x < extent.width; x++) {
      for (usize channel = 0U; channel < kChannels; channel++) {
        row[(x * kChannels) + channel] = pixels[(y * pitch) + (x * kBytesPerPixel) + channel];
      }
    }

    stream.write(row.data(), static_cast<dakt::streamsize>(RowSize));
  }

  stream.close();
  report.require(!stream.fail(), "write a picture");
}

} // namespace

void saveBackBuffer(Report& report, IDirect3DDevice9& device, const dakt::filesystem::path& path) {
  Com<IDirect3DSurface9> back;
  Com<IDirect3DSurface9> resolved;
  Com<IDirect3DSurface9> copy;
  auto desc = dakt::bit_cast<D3DSURFACE_DESC>(dakt::array<dakt::byte, sizeof(D3DSURFACE_DESC)>{});

  if (!report.check(device.GetBackBuffer(0U, 0U, D3DBACKBUFFER_TYPE_MONO, &back), "GetBackBuffer")
      || !report.check(back->GetDesc(&desc), "GetDesc")
      || !report.check(
        device.CreateRenderTarget(
          desc.Width, desc.Height, desc.Format, D3DMULTISAMPLE_NONE, 0U, FALSE, &resolved, nullptr),
        "CreateRenderTarget (screenshot)")
      || !report.check(
        device.StretchRect(back.ptr(), nullptr, resolved.ptr(), nullptr, D3DTEXF_NONE),
        "StretchRect (screenshot)")
      || !report.check(device.CreateOffscreenPlainSurface(
                         desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr),
                       "CreateOffscreenPlainSurface")
      || !report.check(device.GetRenderTargetData(resolved.ptr(), copy.ptr()),
                       "GetRenderTargetData")) {
    return;
  }

  D3DLOCKED_RECT locked = {};

  if (report.check(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY), "LockRect (screenshot)")) {
    const auto                   Pitch = static_cast<usize>(locked.Pitch);
    const dakt::span<const char> Pixels(static_cast<const char*>(locked.pBits),
                                        Pitch * desc.Height);

    writeBitmap(report, path, {.width = desc.Width, .height = desc.Height}, Pixels, Pitch);
    report.check(copy->UnlockRect(), "UnlockRect (screenshot)");
  }
}

void saveWindow(Report& report, HWND window, const dakt::filesystem::path& path) {
  constexpr WORD kBits         = 32U;
  // PW_CLIENTONLY, and PW_RENDERFULLCONTENT for windows that a graphics card draws
  constexpr UINT kPrintContent = 3U;

  RECT           client        = {};
  report.require(::GetClientRect(window, &client) != FALSE, "GetClientRect");

  const Extent Size    = {.width  = static_cast<uint32t>(client.right),
                          .height = static_cast<uint32t>(client.bottom)};
  void*        pPixels = nullptr;
  HDC          Context = ::CreateCompatibleDC(nullptr);
  BITMAPINFO   info    = {};
  info.bmiHeader       = makeInfo(Size, kBits);
  HBITMAP Bitmap       = ::CreateDIBSection(Context, &info, DIB_RGB_COLORS, &pPixels, nullptr, 0U);

  if (report.require(Bitmap != nullptr && pPixels != nullptr, "CreateDIBSection")) {
    HGDIOBJ Previous = ::SelectObject(Context, Bitmap);
    report.require(::PrintWindow(window, Context, kPrintContent) != FALSE, "PrintWindow");
    ::GdiFlush();

    const usize Pitch = Size.width * kBytesPerPixel;
    writeBitmap(report,
                path,
                Size,
                dakt::span<const char>(static_cast<const char*>(pPixels), Pitch * Size.height),
                Pitch);

    ::SelectObject(Context, Previous);
    ::DeleteObject(Bitmap);
  }

  ::DeleteDC(Context);
}

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK
