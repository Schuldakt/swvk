/// @file texture.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Generated textures of the demo
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/include.hxx>
#include <d3d9_window/report.hxx>
#include <d3d9_window/texture.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

namespace {

constexpr uint32t kChannelBits = 8U;
constexpr uint32t kChannelMask = 0xFFU;

/// @param alpha,red,green,blue From 0 to 255
[[nodiscard]] constexpr auto
packColor(uint32t alpha, uint32t red, uint32t green, uint32t blue) noexcept -> D3DCOLOR {
  return (alpha << (3U * kChannelBits))
         | (red << (2U * kChannelBits))
         | (green << kChannelBits)
         | blue;
}

/// @brief Copies rows into a level of a texture
/// @param rows Rows without gaps between them
/// @param rowSize Size of a row in bytes
template <typename T>
void upload(Report&             report,
            IDirect3DTexture9&  texture,
            UINT                level,
            dakt::span<const T> rows,
            usize               rowCount) {
  D3DLOCKED_RECT locked = {};

  if (!report.check(texture.LockRect(level, &locked, nullptr, 0U), "LockRect (texture)")) {
    return;
  }

  const usize            Length = rows.size() / rowCount;
  const auto             Pitch  = static_cast<usize>(locked.Pitch);
  const dakt::span<char> Target(static_cast<char*>(locked.pBits), Pitch * rowCount);

  for (usize y = 0U; y < rowCount; y++) {
    dakt::memcpy(
      Target.subspan(y * Pitch).data(), rows.subspan(y * Length).data(), Length * sizeof(T));
  }

  report.check(texture.UnlockRect(level), "UnlockRect (texture)");
}

/// @returns The average of four pixels
[[nodiscard]] auto average(D3DCOLOR a, D3DCOLOR b, D3DCOLOR c, D3DCOLOR d) noexcept -> D3DCOLOR {
  D3DCOLOR result = 0U;

  for (uint32t channel = 0U; channel < 4U; channel++) {
    const uint32t Shift  = channel * kChannelBits;
    const uint32t Sum    = ((a >> Shift) & kChannelMask)
                           + ((b >> Shift) & kChannelMask)
                           + ((c >> Shift) & kChannelMask)
                           + ((d >> Shift) & kChannelMask);
    result              |= ((Sum + 2U) / 4U) << Shift;
  }

  return result;
}

/// @returns The next smaller level of a square picture
[[nodiscard]] auto halve(const dakt::vector<D3DCOLOR>& pixels, uint32t size)
  -> dakt::vector<D3DCOLOR> {
  const uint32t          Half = size / 2U;
  dakt::vector<D3DCOLOR> result(usize{Half} * Half);

  for (usize y = 0U; y < Half; y++) {
    for (usize x = 0U; x < Half; x++) {
      const usize Source     = (y * 2U * size) + (x * 2U);
      result[(y * Half) + x] = average(
        pixels[Source], pixels[Source + 1U], pixels[Source + size], pixels[Source + size + 1U]);
    }
  }

  return result;
}

/// @brief Creates a square texture with all mip levels from its largest one
[[nodiscard]] auto createMipMapped(Report&                report,
                                   IDirect3DDevice9&      device,
                                   dakt::vector<D3DCOLOR> pixels,
                                   uint32t                size) -> Com<IDirect3DTexture9> {
  const auto             Levels = static_cast<UINT>(dakt::bit_width(size));
  Com<IDirect3DTexture9> texture;

  if (!report.check(device.CreateTexture(
                      size, size, Levels, 0U, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture, nullptr),
                    "CreateTexture")) {
    return nullptr;
  }

  for (UINT level = 0U; level < Levels; level++) {
    const uint32t Size = size >> level;
    upload(report, *texture.ptr(), level, dakt::span<const D3DCOLOR>(pixels), Size);

    if (Size > 1U) {
      pixels = halve(pixels, Size);
    }
  }

  return texture;
}

} // namespace

auto createChecker(Report& report, IDirect3DDevice9& device) -> Com<IDirect3DTexture9> {
  constexpr uint32t      kSize     = 256U;
  constexpr uint32t      kField    = 32U;
  constexpr uint32t      kBright   = 235U;
  constexpr uint32t      kDark     = 40U;
  constexpr uint32t      kGradient = 4U;

  dakt::vector<D3DCOLOR> pixels;
  pixels.reserve(usize{kSize} * kSize);

  for (uint32t y = 0U; y < kSize; y++) {
    for (uint32t x = 0U; x < kSize; x++) {
      const bool bBright = ((x / kField) + (y / kField)) % 2U == 0U;
      pixels.push_back(
        bBright
          ? packColor(kChannelMask, kBright, kBright - (x / kGradient), kBright - (y / kGradient))
          : packColor(kChannelMask, kDark, kDark + (y / kGradient), kDark + (x / kGradient)));
    }
  }

  return createMipMapped(report, device, dakt::move(pixels), kSize);
}

auto createGrid(Report& report, IDirect3DDevice9& device) -> Com<IDirect3DTexture9> {
  constexpr uint32t      kSize   = 128U;
  constexpr uint32t      kField  = 32U;
  constexpr float        kRadius = 11.0F;
  constexpr float        kHalf   = 0.5F;
  constexpr D3DCOLOR     kColor  = packColor(0U, 230U, 170U, 40U);

  dakt::vector<D3DCOLOR> pixels;
  pixels.reserve(usize{kSize} * kSize);

  for (uint32t y = 0U; y < kSize; y++) {
    for (uint32t x = 0U; x < kSize; x++) {
      constexpr float kCenter = static_cast<float>(kField) * kHalf;
      const float     fX      = static_cast<float>(x % kField) + kHalf - kCenter;
      const float     fY      = static_cast<float>(y % kField) + kHalf - kCenter;
      // One pixel wide edge
      const float fCoverage   = dakt::clamp(dakt::hypot(fX, fY) - kRadius + kHalf, 0.0F, 1.0F);
      const auto  Alpha       = static_cast<uint32t>(fCoverage * static_cast<float>(kChannelMask));
      pixels.push_back(kColor | packColor(Alpha, 0U, 0U, 0U));
    }
  }

  return createMipMapped(report, device, dakt::move(pixels), kSize);
}

auto createTiles(Report& report, IDirect3DDevice9& device) -> Com<IDirect3DTexture9> {
  constexpr uint32t kBlockSize = 4U;
  constexpr uint32t kBlocks    = 32U;
  constexpr uint32t kTile      = 8U;
  constexpr uint32t kTileColor = 0x3D7FU; // Light blue, 5:6:5 bits
  constexpr uint32t kOther     = 0xFC60U; // Orange
  constexpr uint32t kEdge      = 0x18C3U; // Dark gray

  /// Both end colors, of which all pixels take the first one
  struct Block {
      uint32t colors  = 0U;
      uint32t indices = 0U;
  };

  dakt::vector<Block> blocks;
  blocks.reserve(usize{kBlocks} * kBlocks);

  for (uint32t y = 0U; y < kBlocks; y++) {
    for (uint32t x = 0U; x < kBlocks; x++) {
      const bool    bEdge = x % kTile == 0U || y % kTile == 0U;
      const uint32t Tile  = ((x / kTile) + (y / kTile)) % 2U == 0U ? kTileColor : kOther;
      blocks.push_back({.colors = bEdge ? kEdge : Tile});
    }
  }

  constexpr uint32t      kSize = kBlocks * kBlockSize;
  Com<IDirect3DTexture9> texture;

  if (report.check(
        device.CreateTexture(kSize, kSize, 1U, 0U, D3DFMT_DXT1, D3DPOOL_MANAGED, &texture, nullptr),
        "CreateTexture (DXT1)")) {
    upload(report, *texture.ptr(), 0U, dakt::span<const Block>(blocks), kBlocks);
  }

  return texture;
}

auto createWhite(Report& report, IDirect3DDevice9& device) -> Com<IDirect3DTexture9> {
  return createMipMapped(report, device, {~D3DCOLOR{0U}}, 1U);
}

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK
