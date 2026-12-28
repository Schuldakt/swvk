/// @file texture_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Fills and copies textures on the Vulkan driver of the machine, and compares every texel
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/include.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <d3d9/util.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/framebuffer.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/util.hxx>
#include <sync/signal.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using test::DeviceSetup;
using test::real::RealDevice;
using Bytes                     = dakt::vector<dakt::byte>;

constexpr uint32t kRowAlignment = 4U;
constexpr uint32t kFaces        = 6U;
constexpr UINT    kSize         = 64U;

/// The formats that the game has textures in, and one of each other kind of size
constexpr auto kFormats         = dakt::to_array<D3DFORMAT>({
 D3DFMT_DXT1,
 D3DFMT_DXT3,
 D3DFMT_DXT5,
 D3DFMT_A8R8G8B8,
 D3DFMT_X8R8G8B8,
 D3DFMT_A8,
 D3DFMT_L8,
 D3DFMT_R5G6B5,
 D3DFMT_R32F,
 D3DFMT_A16B16G16R16F,
});

// Running commands

/// @brief Runs a command on the CS thread, after everything that was recorded so far
///
/// Only waits until the command is recorded.
template <typename Command> void runCommand(const DeviceSetup& setup, Command command) {
  const auto Recorded = makeRc<sync::Fence>();
  auto       wrapped  = [cCommand  = dakt::move(command),
                         cRecorded = Recorded](SwvkContext* context) mutable -> void {
    cCommand(context);
    cRecorded->signal(1U);
  };

  // Injected commands overtake those that wait, so there must not be any. This also hands over the
  // commands of the initializer.
  setup->flush();
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

  SwvkCsChunkRef chunk = setup->allocCsChunk();

  if (chunk->push(wrapped)) {
    setup->injectCsChunk(dakt::move(chunk));
    Recorded->wait(1U);
  }
}

/// @brief Submits everything and waits for the GPU
void finish(const DeviceSetup& setup) {
  setup->flush();
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  setup->getSwvkDevice()->waitForIdle();
}

/// @brief What the GPU read from one level of a texture
struct Reading {
    Rc<SwvkBuffer> result;
    VkDeviceSize   size = 0U;

    /// @returns The data, tightly packed. Only valid once the device is idle.
    [[nodiscard]] auto bytes() const -> Bytes {
      Bytes data(size);
      dakt::memcpy(data.data(), result->mapPtr(0U), size);
      return data;
    }
};

/// @brief Makes the GPU copy one level of a texture into a buffer
auto readLevel(const DeviceSetup& setup, const D3D9CommonTexture& texture, UINT subresource)
  -> Reading {
  const Rc<SwvkImage>& image        = texture.getImage();
  const VkFormat       PackedFormat = getPackedDepthStencilFormat(texture.desc().format);
  const VkFormat       DataFormat =
    PackedFormat != VK_FORMAT_UNDEFINED ? PackedFormat : image->info().format;
  const SwvkFormatInfo& formatInfo = *lookupFormatInfo(DataFormat);
  const VkExtent3D      Extent     = texture.getExtentMip(subresource);

  Reading               reading;
  reading.size   = util::flattenImageExtent(util::computeBlockCount(Extent, formatInfo.blockSize))
                   * formatInfo.elementSize;
  reading.result = setup->getSwvkDevice()->createBuffer(
    {
     .size   = align(reading.size, kRowAlignment),
     .usage  = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
     .stages = VK_PIPELINE_STAGE_TRANSFER_BIT
               | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
               | VK_PIPELINE_STAGE_HOST_BIT,
     .access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT,
    },
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
      | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
      | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);

  runCommand(setup,
             [cImage  = image,
              cResult = reading.result,
              cLayers = vk::makeSubresourceLayers(
                texture.getSubresourceFromIndex(image->formatInfo()->aspectMask, subresource)),
              cExtent = Extent,
              cFormat = PackedFormat](SwvkContext* context) -> void {
               context->copyImageToBuffer(
                 cResult, 0U, 0U, 0U, cFormat, cImage, cLayers, VkOffset3D(), cExtent);
             });
  return reading;
}

/// @brief Reads one level and waits for it
auto readNow(const DeviceSetup& setup, const D3D9CommonTexture& texture, UINT subresource)
  -> Bytes {
  const Reading Result = readLevel(setup, texture, subresource);
  finish(setup);
  return Result.bytes();
}

// Contents

/// @returns Bytes that depend on their position and on a seed
///
/// The highest bit of every second byte is 0, so that no floating-point number is a NaN.
auto makePattern(usize size, uint32t seed) -> Bytes {
  constexpr uint32t kStep  = 0x9E37'79B1U;
  constexpr uint32t kShift = 24U;
  constexpr uint32t kMask  = 0x3FU;

  Bytes             bytes(size);
  uint32t           state = (seed + 1U) * kStep;

  for (dakt::byte& value : bytes) {
    state += kStep;
    value  = static_cast<dakt::byte>(((state ^ (state >> (kShift / 2U))) >> kShift) & kMask);
  }

  return bytes;
}

/// @brief One level of a texture in memory, without gaps
struct Level {
    VkExtent3D blocks      = {};
    VkExtent3D blockSize   = {};
    usize      elementSize = 0U;
    Bytes      data;

    Level(const D3D9CommonTexture& texture, UINT subresource, uint32t seed)
        : blocks(util::computeBlockCount(texture.getExtentMip(subresource),
                                         texture.getFormatInfo().blockSize))
        , blockSize(texture.getFormatInfo().blockSize)
        , elementSize(texture.getFormatInfo().elementSize)
        , data(makePattern(util::flattenImageExtent(blocks) * elementSize, seed)) {}

    [[nodiscard]] auto row(uint32t slice, uint32t index) const -> dakt::span<const dakt::byte> {
      const usize Pitch = blocks.width * elementSize;
      return dakt::span(data).subspan(((usize{slice} * blocks.height) + index) * Pitch, Pitch);
    }

    [[nodiscard]] auto row(uint32t slice, uint32t index) -> dakt::span<dakt::byte> {
      const usize Pitch = blocks.width * elementSize;
      return dakt::span(data).subspan(((usize{slice} * blocks.height) + index) * Pitch, Pitch);
    }
};

/// @brief Writes a part of a level through the pointer of a lock
/// @param part The part in texels, starting at whole blocks
void writeLocked(const D3DLOCKED_BOX& locked, const Level& level, const D3DBOX& part) {
  const uint32t Left    = part.Left / level.blockSize.width;
  const uint32t Top     = part.Top / level.blockSize.height;
  const uint32t Right   = (part.Right + level.blockSize.width - 1U) / level.blockSize.width;
  const uint32t Bottom  = (part.Bottom + level.blockSize.height - 1U) / level.blockSize.height;
  const usize   Columns = (Right - Left) * level.elementSize;

  for (uint32t slice = part.Front; slice < part.Back; slice++) {
    for (uint32t row = Top; row < Bottom; row++) {
      const usize Offset = (usize{slice - part.Front} * static_cast<usize>(locked.SlicePitch))
                           + (usize{row - Top} * static_cast<usize>(locked.RowPitch));
      const auto  Source = level.row(slice, row).subspan(Left * level.elementSize, Columns);

      dakt::memcpy(
        dakt::next(static_cast<dakt::byte*>(locked.pBits), static_cast<ptrdifft>(Offset)),
        Source.data(),
        Source.size());
    }
  }
}

/// @brief Replaces a part of a level by another one
void copyPart(Level& target, const Level& source, const D3DBOX& part) {
  const uint32t Left   = part.Left / target.blockSize.width;
  const uint32t Right  = (part.Right + target.blockSize.width - 1U) / target.blockSize.width;
  const uint32t Bottom = (part.Bottom + target.blockSize.height - 1U) / target.blockSize.height;

  for (uint32t slice = part.Front; slice < part.Back; slice++) {
    for (uint32t row = part.Top / target.blockSize.height; row < Bottom; row++) {
      dakt::ranges::copy(source.row(slice, row)
                           .subspan(Left * target.elementSize, (Right - Left) * target.elementSize),
                         target.row(slice, row).subspan(Left * target.elementSize).begin());
    }
  }
}

auto wholeLevel(const D3D9CommonTexture& texture, UINT subresource) -> D3DBOX {
  const VkExtent3D Extent = texture.getExtentMip(subresource);
  return {
   .Left   = 0U,
   .Top    = 0U,
   .Right  = Extent.width,
   .Bottom = Extent.height,
   .Front  = 0U,
   .Back   = Extent.depth,
  };
}

/// @brief Locks a part of any texture, writes to it and unlocks it
/// @param part The part, or @c nullptr for everything
auto writeLevel(const DeviceSetup& setup,
                D3D9CommonTexture& texture,
                UINT               subresource,
                const Level&       level,
                const D3DBOX*      part  = nullptr,
                DWORD              flags = 0U) -> bool {
  const uint32t Levels = texture.desc().mipLevels;
  D3DLOCKED_BOX locked = {};

  if (setup->lockImage(texture, subresource / Levels, subresource % Levels, locked, part, flags)
      != D3D_OK) {
    return false;
  }

  writeLocked(locked, level, part != nullptr ? *part : wholeLevel(texture, subresource));
  return setup->unlockImage(texture, subresource / Levels, subresource % Levels) == D3D_OK;
}

// Creation

auto createTexture(const DeviceSetup& setup,
                   UINT               width,
                   UINT               height,
                   UINT               levels,
                   DWORD              usage,
                   D3DFORMAT          format,
                   D3DPOOL            pool) -> Com<IDirect3DTexture9> {
  Com<IDirect3DTexture9> texture;
  setup->CreateTexture(width, height, levels, usage, format, pool, &texture, nullptr);
  return texture;
}

auto createTarget(const DeviceSetup&  setup,
                  UINT                size,
                  D3DFORMAT           format,
                  D3DMULTISAMPLE_TYPE samples,
                  BOOL                lockable = FALSE) -> Com<IDirect3DSurface9> {
  Com<IDirect3DSurface9> surface;
  setup->CreateRenderTarget(size, size, format, samples, 0U, lockable, &surface, nullptr);
  return surface;
}

auto createDepth(const DeviceSetup& setup, UINT size, D3DMULTISAMPLE_TYPE samples)
  -> Com<IDirect3DSurface9> {
  Com<IDirect3DSurface9> surface;
  setup->CreateDepthStencilSurface(size, size, D3DFMT_D24S8, samples, 0U, FALSE, &surface, nullptr);
  return surface;
}

auto commonOf(const Com<IDirect3DSurface9>& surface) -> D3D9CommonTexture& {
  return *getSurface(surface.ptr())->getCommonTexture();
}

// Locks

/// @brief Fills every level of a dynamic texture, and then parts of it
void checkDynamic(test::Checker& checker, const DeviceSetup& setup, D3DFORMAT format) {
  constexpr RECT kFirst  = {.left = 8, .top = 4, .right = 24, .bottom = 20};
  constexpr RECT kSecond = {.left = 32, .top = 40, .right = 64, .bottom = 48};

  const auto     Texture =
    createTexture(setup, kSize, kSize / 2U * 2U, 0U, D3DUSAGE_DYNAMIC, format, D3DPOOL_DEFAULT);
  D3D9CommonTexture&    common = *getCommonTexture(Texture.ptr());
  dakt::vector<Level>   levels;
  dakt::vector<Reading> readings;

  // New textures are black, or whatever a block of zeroes is
  checker.check(
    dakt::ranges::all_of(readNow(setup, common, 0U),
                         [](dakt::byte value) -> bool { return value == dakt::byte{}; }),
    "a new texture is cleared");

  for (UINT level = 0U; level < common.countSubresources(); level++) {
    levels.emplace_back(common, level, level);
    checker.check(writeLevel(setup, common, level, levels.back()), "write a level");
  }

  readings.reserve(common.countSubresources());

  for (UINT level = 0U; level < common.countSubresources(); level++) {
    readings.push_back(readLevel(setup, common, level));
  }

  finish(setup);

  for (UINT level = 0U; level < common.countSubresources(); level++) {
    checker.check(readings[level].bytes() == levels[level].data, "every level");
  }

  for (const RECT& rect : {kFirst, kSecond}) {
    const Level Part(common, 0U, kSize + static_cast<uint32t>(rect.left));
    D3DBOX      box = wholeLevel(common, 0U);
    box.Left        = static_cast<UINT>(rect.left);
    box.Top         = static_cast<UINT>(rect.top);
    box.Right       = static_cast<UINT>(rect.right);
    box.Bottom      = static_cast<UINT>(rect.bottom);

    checker.check(writeLevel(setup, common, 0U, Part, &box), "write a part");
    copyPart(levels[0U], Part, box);
  }

  checker.check(readNow(setup, common, 0U) == levels[0U].data, "parts");

  const Level New(common, 0U, kSize * 2U);
  checker.check(writeLevel(setup, common, 0U, New, nullptr, D3DLOCK_DISCARD), "discard");
  checker.check(readNow(setup, common, 0U) == New.data, "after a discard");
  checker.check(common.countSubresources() < 2U || readNow(setup, common, 1U) == levels[1U].data,
                "other levels are as before");
}

/// @brief Fills textures in system memory and copies them to the GPU, as the game does
void checkUpdates(test::Checker& checker, const DeviceSetup& setup, D3DFORMAT format) {
  constexpr RECT     kRect  = {.left = 4, .top = 8, .right = 20, .bottom = 16};
  constexpr POINT    kPoint = {.x = 32, .y = 40};

  const auto         Source = createTexture(setup, kSize, kSize, 0U, 0U, format, D3DPOOL_SYSTEMMEM);
  const auto         Target = createTexture(setup, kSize, kSize, 0U, 0U, format, D3DPOOL_DEFAULT);
  D3D9CommonTexture& source = *getCommonTexture(Source.ptr());
  D3D9CommonTexture& target = *getCommonTexture(Target.ptr());
  dakt::vector<Level> levels;

  for (UINT level = 0U; level < source.countSubresources(); level++) {
    levels.emplace_back(source, level, level + kSize);
    checker.check(writeLevel(setup, source, level, levels.back()), "write a level");
  }

  checker.check(setup->UpdateTexture(Source.ptr(), Target.ptr()) == D3D_OK, "update");

  for (UINT level = 0U; level < source.countSubresources(); level++) {
    checker.check(readNow(setup, target, level) == levels[level].data, "every level");
  }

  // Only what is dirty is copied
  const Level New(source, 0U, 1U);
  D3DBOX      box = wholeLevel(source, 0U);
  box.Right       = kSize / 2U;
  box.Bottom      = kSize / 4U;
  checker.check(writeLevel(setup, source, 0U, New, &box), "write a part");
  checker.check(setup->UpdateTexture(Source.ptr(), Target.ptr()) == D3D_OK, "update");
  copyPart(levels[0U], New, box);
  checker.check(readNow(setup, target, 0U) == levels[0U].data, "a part");

  Com<IDirect3DSurface9> from;
  Com<IDirect3DSurface9> to;
  Source->GetSurfaceLevel(0U, &from);
  Target->GetSurfaceLevel(0U, &to);
  checker.check(setup->UpdateSurface(from.ptr(), &kRect, to.ptr(), &kPoint) == D3D_OK, "rectangle");

  const Level       Before      = levels[0U];
  const auto        BlockWidth  = Before.blockSize.width;
  const auto        BlockHeight = Before.blockSize.height;
  constexpr uint32t kWidth      = kRect.right - kRect.left;
  constexpr uint32t kHeight     = kRect.bottom - kRect.top;
  const usize       Count       = kWidth / BlockWidth * Before.elementSize;

  for (uint32t row = 0U; row < kHeight / BlockHeight; row++) {
    dakt::ranges::copy(
      Before.row(0U, (static_cast<uint32t>(kRect.top) / BlockHeight) + row)
        .subspan(static_cast<uint32t>(kRect.left) / BlockWidth * Before.elementSize, Count),
      levels[0U]
        .row(0U, (static_cast<uint32t>(kPoint.y) / BlockHeight) + row)
        .subspan(static_cast<uint32t>(kPoint.x) / BlockWidth * Before.elementSize)
        .begin());
  }

  checker.check(readNow(setup, target, 0U) == levels[0U].data, "a rectangle at another place");
}

/// @brief Fills every face of a cube texture and every slice of a volume
void checkOtherTypes(test::Checker& checker, const DeviceSetup& setup) {
  constexpr UINT               kDepth = 32U;

  Com<IDirect3DCubeTexture9>   cubeSource;
  Com<IDirect3DCubeTexture9>   cubeTarget;
  Com<IDirect3DVolumeTexture9> volumeSource;
  Com<IDirect3DVolumeTexture9> volumeTarget;

  setup->CreateCubeTexture(kSize, 0U, 0U, D3DFMT_DXT1, D3DPOOL_SYSTEMMEM, &cubeSource, nullptr);
  setup->CreateCubeTexture(kSize, 0U, 0U, D3DFMT_DXT1, D3DPOOL_DEFAULT, &cubeTarget, nullptr);
  setup->CreateVolumeTexture(kDepth,
                             kDepth,
                             kDepth,
                             0U,
                             D3DUSAGE_DYNAMIC,
                             D3DFMT_A8R8G8B8,
                             D3DPOOL_SYSTEMMEM,
                             &volumeSource,
                             nullptr);
  setup->CreateVolumeTexture(
    kDepth, kDepth, kDepth, 0U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &volumeTarget, nullptr);

  using Pair = dakt::pair<IDirect3DBaseTexture9*, IDirect3DBaseTexture9*>;

  for (const auto& [pSource, pTarget] :
       {Pair(cubeSource.ptr(), cubeTarget.ptr()), Pair(volumeSource.ptr(), volumeTarget.ptr())}) {
    D3D9CommonTexture&  source = *getCommonTexture(pSource);
    dakt::vector<Level> levels;

    for (UINT i = 0U; i < source.countSubresources(); i++) {
      levels.emplace_back(source, i, i);
      checker.check(writeLevel(setup, source, i, levels.back()), "write a level");
    }

    checker.check(setup->UpdateTexture(pSource, pTarget) == D3D_OK, "update");

    for (UINT i = 0U; i < source.countSubresources(); i++) {
      checker.check(readNow(setup, *getCommonTexture(pTarget), i) == levels[i].data,
                    "every face and level");
    }
  }

  checker.check(getCommonTexture(cubeTarget.ptr())->desc().arraySize == kFaces, "a cube");
}

void checkManaged(test::Checker& checker, const DeviceSetup& setup) {
  const auto Texture = createTexture(setup, kSize, kSize, 0U, 0U, D3DFMT_DXT5, D3DPOOL_MANAGED);
  D3D9CommonTexture&  common = *getCommonTexture(Texture.ptr());
  dakt::vector<Level> levels;

  for (UINT level = 0U; level < common.countSubresources(); level++) {
    levels.emplace_back(common, level, level);
    checker.check(writeLevel(setup, common, level, levels.back()), "write a level");
  }

  Texture->PreLoad();

  for (UINT level = 0U; level < common.countSubresources(); level++) {
    checker.check(readNow(setup, common, level) == levels[level].data, "uploaded before its use");
  }
}

// Surfaces

/// @returns A surface with 4 bytes per texel, as the GPU sees it
auto readColors(const DeviceSetup& setup, const Com<IDirect3DSurface9>& surface)
  -> dakt::vector<D3DCOLOR> {
  const Bytes Data = readNow(setup, commonOf(surface), getSurface(surface.ptr())->getSubresource());
  dakt::vector<D3DCOLOR> colors(Data.size() / sizeof(D3DCOLOR));
  dakt::memcpy(colors.data(), Data.data(), Data.size());
  return colors;
}

constexpr D3DCOLOR kBack       = 0xFF20'4060U;
constexpr D3DCOLOR kFront      = 0x80C0'E010U;
constexpr UINT     kTargetSize = 32U;
constexpr RECT     kFrontRect  = {.left = 4, .top = 8, .right = 20, .bottom = 24};

/// @brief Fills a surface with a color and a rectangle in it with another one
void fillTarget(test::Checker& checker, const DeviceSetup& setup, IDirect3DSurface9* surface) {
  checker.check(setup->ColorFill(surface, nullptr, kBack) == D3D_OK, "fill everything");
  checker.check(setup->ColorFill(surface, &kFrontRect, kFront) == D3D_OK, "fill a part");
}

/// @returns The color that @ref fillTarget gives to a texel
auto targetColor(uint32t x, uint32t y) -> D3DCOLOR {
  const bool bInside = dakt::cmp_greater_equal(x, kFrontRect.left)
                       && dakt::cmp_less(x, kFrontRect.right)
                       && dakt::cmp_greater_equal(y, kFrontRect.top)
                       && dakt::cmp_less(y, kFrontRect.bottom);
  return bInside ? kFront : kBack;
}

/// @returns Whether a surface has the colors of @ref fillTarget
/// @param scale Number of texels in each direction for one of the original
auto isTarget(dakt::span<const D3DCOLOR> colors, uint32t scale = 1U) -> bool {
  const uint32t Width = kTargetSize * scale;

  for (uint32t i = 0U; i < colors.size(); i++) {
    if (colors[i] != targetColor(i % Width / scale, i / Width / scale)) {
      return false;
    }
  }

  return colors.size() == usize{Width} * Width;
}

/// @returns Whether all components of two colors differ by no more than a tolerance
auto isClose(D3DCOLOR a, D3DCOLOR b, int32t tolerance) -> bool {
  constexpr uint32t kByte = 0xFFU;
  constexpr uint32t kBits = 8U;

  for (uint32t shift = 0U; shift < sizeof(D3DCOLOR) * kBits; shift += kBits) {
    if (dakt::abs(static_cast<int32t>((a >> shift) & kByte)
                  - static_cast<int32t>((b >> shift) & kByte))
        > tolerance) {
      return false;
    }
  }

  return true;
}

/// @brief Copies, resolves and scales color surfaces
void checkStretch(test::Checker& checker, const DeviceSetup& setup) {
  const auto Source  = createTarget(setup, kTargetSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE);
  const auto Samples = createTarget(setup, kTargetSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_4_SAMPLES);
  const auto Texture = createTexture(
    setup, kTargetSize, kTargetSize, 1U, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT);
  Com<IDirect3DSurface9> level;
  Texture->GetSurfaceLevel(0U, &level);

  fillTarget(checker, setup, Source.ptr());
  fillTarget(checker, setup, Samples.ptr());
  checker.check(isTarget(readColors(setup, Source)), "filled");

  // The two that the game does in every frame are the first of these
  checker.check(setup->StretchRect(Samples.ptr(), nullptr, level.ptr(), nullptr, D3DTEXF_NONE)
                  == D3D_OK,
                "resolve");
  checker.check(isTarget(readColors(setup, level)), "resolved");

  const auto Copy = createTarget(setup, kTargetSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE);
  checker.check(
    setup->StretchRect(Source.ptr(), nullptr, Copy.ptr(), nullptr, D3DTEXF_NONE) == D3D_OK, "copy");
  checker.check(isTarget(readColors(setup, Copy)), "copied");

  // From one sample to several, and back
  const auto More = createTarget(setup, kTargetSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_4_SAMPLES);
  const auto Back = createTarget(setup, kTargetSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE);
  checker.check(setup->StretchRect(Source.ptr(), nullptr, More.ptr(), nullptr, D3DTEXF_NONE)
                  == D3D_OK,
                "to more samples");
  checker.check(setup->StretchRect(More.ptr(), nullptr, Back.ptr(), nullptr, D3DTEXF_NONE)
                  == D3D_OK,
                "and back");
  checker.check(isTarget(readColors(setup, Back)), "the same colors");

  const auto Large = createTarget(setup, kTargetSize * 2U, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE);
  checker.check(setup->StretchRect(Source.ptr(), nullptr, Large.ptr(), nullptr, D3DTEXF_POINT)
                  == D3D_OK,
                "twice the size");
  checker.check(isTarget(readColors(setup, Large), 2U), "every texel four times");

  // The rectangle starts at an even texel, so each new texel is the average of four equal ones
  const auto Small = createTarget(setup, kTargetSize / 2U, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE);
  checker.check(setup->StretchRect(Source.ptr(), nullptr, Small.ptr(), nullptr, D3DTEXF_LINEAR)
                  == D3D_OK,
                "half the size");
  const dakt::vector<D3DCOLOR> Colors = readColors(setup, Small);
  uint32t                      close  = 0U;

  for (uint32t i = 0U; i < Colors.size(); i++) {
    const D3DCOLOR Expected = targetColor(i % (kTargetSize / 2U) * 2U, i / (kTargetSize / 2U) * 2U);
    close += isClose(Colors[i], Expected, 1) ? 1U : 0U;
  }

  checker.check(close == Colors.size(), "scaled down");

  // A part of a multisampled surface to another place
  constexpr uint32t kPart = 16U;
  constexpr RECT    kTo   = {.left = 0, .top = 0, .right = kPart, .bottom = kPart};
  checker.check(setup->ColorFill(Copy.ptr(), nullptr, 0U) == D3D_OK, "clear");
  checker.check(setup->StretchRect(Samples.ptr(), &kFrontRect, Copy.ptr(), &kTo, D3DTEXF_NONE)
                  == D3D_OK,
                "resolve a part");
  const dakt::vector<D3DCOLOR> Part = readColors(setup, Copy);
  checker.check(Part[0U]
                  == kFront
                  && Part[((usize{kTargetSize} + 1U) * kPart) - kTargetSize - 1U]
                  == kFront
                  && Part[kPart]
                  == 0U
                  && Part[usize{kTargetSize} * kPart]
                  == 0U,
                "only that part");
}

/// @brief Writes depth and stencil, as a clear of the device will
void clearDepth(const DeviceSetup&            setup,
                const Com<IDirect3DSurface9>& surface,
                float                         depth,
                uint32t                       stencil) {
  runCommand(setup,
             [cView  = getSurface(surface.ptr())->getDepthStencilView(true),
              cValue = dakt::bit_cast<VkClearValue>(dakt::array<uint32t, 4U>{
               dakt::bit_cast<uint32t>(depth), stencil, 0U, 0U})](SwvkContext* context) -> void {
               context->clearRenderTarget(SwvkAttachment{.view = cView},
                                          VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
                                          cValue,
                                          0U);
             });

  // This goes past the device, which only resolves the bits that it knows to be set
  getSurface(surface.ptr())->getCommonTexture()->setStencilBits(stencil);
}

/// @brief Copies depth surfaces, with and without a resolve
void checkDepthStretch(test::Checker& checker, const DeviceSetup& setup) {
  constexpr float   kDepth       = 0.25F;
  constexpr uint32t kDepthBits   = 0x0040'0000U;
  constexpr uint32t kStencil     = 0xA5U;
  constexpr uint32t kStencilBits = kStencil << 24U;
  constexpr uint32t kDepthMask   = 0x00FF'FFFFU;

  const auto        Samples      = createDepth(setup, kTargetSize, D3DMULTISAMPLE_4_SAMPLES);
  const auto        Single       = createDepth(setup, kTargetSize, D3DMULTISAMPLE_NONE);
  const auto        Copy         = createDepth(setup, kTargetSize, D3DMULTISAMPLE_NONE);
  const auto        More         = createDepth(setup, kTargetSize, D3DMULTISAMPLE_4_SAMPLES);
  const auto        Back         = createDepth(setup, kTargetSize, D3DMULTISAMPLE_NONE);

  // Depth in the lower bits, stencil in the upper ones
  const auto IsFilled            = [&setup](const Com<IDirect3DSurface9>& surface,
                                            uint32t                       stencilBits) -> bool {
    return dakt::ranges::all_of(readColors(setup, surface), [stencilBits](uint32t value) -> bool {
      const uint32t Depth = value & kDepthMask;
      return (value & ~kDepthMask)
             == stencilBits
             && Depth
             + 1U
             >= kDepthBits
             && Depth
             <= kDepthBits;
    });
  };

  clearDepth(setup, Samples, kDepth, kStencil);
  checker.check(setup->StretchRect(Samples.ptr(), nullptr, Single.ptr(), nullptr, D3DTEXF_NONE)
                  == D3D_OK,
                "resolve, as the game does in every frame");
  checker.check(IsFilled(Single, kStencilBits), "depth and stencil");

  checker.check(
    setup->StretchRect(Single.ptr(), nullptr, Copy.ptr(), nullptr, D3DTEXF_NONE) == D3D_OK, "copy");
  checker.check(IsFilled(Copy, kStencilBits), "depth and stencil");

  // The backend draws depth in this case, and stencil gets lost. As upstream, which does not even
  // get the depth right.
  checker.check(setup->StretchRect(Single.ptr(), nullptr, More.ptr(), nullptr, D3DTEXF_NONE)
                  == D3D_OK,
                "to more samples");
  checker.check(setup->StretchRect(More.ptr(), nullptr, Back.ptr(), nullptr, D3DTEXF_NONE)
                  == D3D_OK,
                "and back");
  checker.check(IsFilled(Back, 0U), "only depth");
}

/// @brief Reads render targets back to the application
void checkReadBack(test::Checker& checker, const DeviceSetup& setup) {
  const auto Target = createTarget(setup, kTargetSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, TRUE);
  Com<IDirect3DSurface9> system;
  setup->CreateOffscreenPlainSurface(
    kTargetSize, kTargetSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &system, nullptr);

  fillTarget(checker, setup, Target.ptr());
  checker.check(setup->GetRenderTargetData(Target.ptr(), system.ptr()) == D3D_OK, "read back");

  for (IDirect3DSurface9* pSurface : {system.ptr(), Target.ptr()}) {
    D3DLOCKED_RECT locked = {};
    checker.check(pSurface->LockRect(&locked, nullptr, D3DLOCK_READONLY)
                    == D3D_OK
                    && locked.Pitch
                    == INT{kTargetSize * sizeof(D3DCOLOR)},
                  "lock");
    checker.check(isTarget(dakt::span(static_cast<const D3DCOLOR*>(locked.pBits),
                                      usize{kTargetSize} * kTargetSize)),
                  "the colors that the GPU wrote");
    checker.check(pSurface->UnlockRect() == D3D_OK, "unlock");
  }
}

/// @brief Generates mip maps of quarters, whose averages are known
void checkGeneratedMips(test::Checker& checker, const DeviceSetup& setup) {
  const auto         Texture = createTexture(setup,
                                             kSize,
                                             kSize,
                                             0U,
                                             D3DUSAGE_AUTOGENMIPMAP | D3DUSAGE_DYNAMIC,
                                             D3DFMT_A8R8G8B8,
                                             D3DPOOL_DEFAULT);
  D3D9CommonTexture& common  = *getCommonTexture(Texture.ptr());

  // Four quarters of a single color. All levels down to 2x2 have the same ones.
  constexpr auto kColors =
    dakt::to_array<D3DCOLOR>({0xFF00'0000U, 0xFFFF'0000U, 0xFF00'FF00U, 0xFF00'00FFU});
  Level level(common, 0U, 0U);

  for (uint32t y = 0U; y < kSize; y++) {
    for (uint32t x = 0U; x < kSize; x++) {
      const D3DCOLOR Color = kColors[(y / (kSize / 2U) * 2U) + (x / (kSize / 2U))];
      dakt::memcpy(level.row(0U, y).subspan(x * sizeof(Color)).data(), &Color, sizeof(Color));
    }
  }

  checker.check(writeLevel(setup, common, 0U, level) && common.needsMipGen(), "write");
  Texture->GenerateMipSubLevels();
  checker.check(!common.needsMipGen(), "generated");

  for (UINT index = 1U; index + 1U < common.countSubresources(); index++) {
    const uint32t          Size = kSize >> index;
    const Bytes            Data = readNow(setup, common, index);
    dakt::vector<D3DCOLOR> colors(Data.size() / sizeof(D3DCOLOR));
    dakt::memcpy(colors.data(), Data.data(), Data.size());
    uint32t close = 0U;

    for (uint32t i = 0U; i < colors.size(); i++) {
      close +=
        isClose(colors[i], kColors[(i / Size / (Size / 2U) * 2U) + (i % Size / (Size / 2U))], 1)
          ? 1U
          : 0U;
    }

    checker.check(close == colors.size(), "a level with the same quarters");
  }

  // The last level is the average of all
  constexpr D3DCOLOR kAverage = 0xFF40'4040U;
  const Bytes        Last     = readNow(setup, common, common.countSubresources() - 1U);
  D3DCOLOR           color    = 0U;
  dakt::memcpy(&color, Last.data(), sizeof(color));
  checker.check(isClose(color, kAverage, 2), "the average");
}

/// @brief Uploads the formats that a compute shader converts. No game texture needs it.
void checkConversions(test::Checker& checker, const DeviceSetup& setup) {
  struct Conversion {
      D3DFORMAT format;
      /// Four bytes that every group of four bytes has
      uint32t  source;
      D3DCOLOR expected;
  };

  // White in luma and no color. The packed formats store luma in every second byte.
  constexpr DWORD  kNv12      = MAKEFOURCC('N', 'V', '1', '2');
  constexpr auto   kCases     = dakt::to_array<Conversion>({
   {                     .format = D3DFMT_UYVY, .source = 0xEB80'EB80U, .expected = 0xFFFF'FFFFU},
   {                     .format = D3DFMT_YUY2, .source = 0x80EB'80EBU, .expected = 0xFFFF'FFFFU},
   {.format = dakt::bit_cast<D3DFORMAT>(kNv12), .source = 0x8080'8080U, .expected = 0xFF82'8282U},
  });
  constexpr int32t kTolerance = 2;

  for (const Conversion& conversion : kCases) {
    const auto Texture =
      createTexture(setup, kSize, kSize, 1U, D3DUSAGE_DYNAMIC, conversion.format, D3DPOOL_DEFAULT);
    D3D9CommonTexture& common = *getCommonTexture(Texture.ptr());
    D3DLOCKED_RECT     locked = {};
    checker.check(Texture->LockRect(0U, &locked, nullptr, 0U) == D3D_OK, "lock");

    dakt::vector<uint32t> words(common.getSubresourceSize(0U) / sizeof(uint32t), conversion.source);
    dakt::memcpy(locked.pBits, words.data(), words.size() * sizeof(uint32t));
    checker.check(Texture->UnlockRect(0U) == D3D_OK, "unlock");

    Com<IDirect3DSurface9> level;
    Texture->GetSurfaceLevel(0U, &level);
    const dakt::vector<D3DCOLOR> Colors = readColors(setup, level);
    checker.check(Colors.size()
                    == usize{kSize}
                    * kSize
                    && dakt::ranges::all_of(Colors,
                                            [&conversion](D3DCOLOR color) -> bool {
                                              return isClose(
                                                color, conversion.expected, kTolerance);
                                            }),
                  "converted");
  }

  // The signed formats, whose images are not made of bytes
  for (const D3DFORMAT Format : {D3DFMT_L6V5U5, D3DFMT_X8L8V8U8, D3DFMT_A2W10V10U10}) {
    const auto Texture = createTexture(setup, kSize, kSize, 0U, 0U, Format, D3DPOOL_MANAGED);
    checker.check(Texture != nullptr, "create");
    Texture->PreLoad();
  }

  finish(setup);
}

/// @brief Fills a block-compressed image with a color
void checkCompressedFill(test::Checker& checker, const DeviceSetup& setup) {
  const auto     Texture = createTexture(setup, kSize, kSize, 0U, 0U, D3DFMT_DXT5, D3DPOOL_DEFAULT);
  constexpr RECT kRect   = {.left = 8, .top = 8, .right = 24, .bottom = 16};
  constexpr usize        kBlockSize = 16U;
  Com<IDirect3DSurface9> level;
  Texture->GetSurfaceLevel(0U, &level);

  checker.check(setup->ColorFill(level.ptr(), &kRect, kFront) == D3D_OK, "fill a part");
  const Bytes Data    = readNow(setup, commonOf(level), 0U);
  uint32t     correct = 0U;

  for (uint32t i = 0U; i < Data.size() / kBlockSize; i++) {
    const uint32t Column  = i % (kSize / 4U);
    const uint32t Row     = i / (kSize / 4U);
    const bool    bInside = Column >= 2U && Column < 6U && Row >= 2U && Row < 4U;
    const bool    bFilled =
      dakt::ranges::any_of(dakt::span(Data).subspan(i * kBlockSize, kBlockSize),
                           [](dakt::byte value) -> bool { return value != dakt::byte{}; });
    correct += bInside == bFilled ? 1U : 0U;
  }

  // Upstream fills four times as many blocks in both directions
  checker.check(correct == Data.size() / kBlockSize, "only the blocks of the rectangle");
}

// Streaming

/// @brief One texture that the GPU still copies when the application is done with it
struct StreamedLevel {
    Reading reading;
    Bytes   expected;
};

/// @brief Streams one texture as the game does: fills one in system memory, copies it into a new
/// one
///        and releases both
void streamTexture(test::Checker&               checker,
                   const DeviceSetup&           setup,
                   UINT                         size,
                   D3DFORMAT                    format,
                   uint32t                      seed,
                   dakt::vector<StreamedLevel>& result) {
  const auto          Source = createTexture(setup, size, size, 0U, 0U, format, D3DPOOL_SYSTEMMEM);
  const auto          Target = createTexture(setup, size, size, 0U, 0U, format, D3DPOOL_DEFAULT);
  D3D9CommonTexture&  source = *getCommonTexture(Source.ptr());
  dakt::vector<Level> levels;
  bool                written = true;

  for (UINT level = 0U; level < source.countSubresources(); level++) {
    D3DLOCKED_RECT locked = {};
    levels.emplace_back(source, level, seed + level);
    written = Source->LockRect(level, &locked, nullptr, 0U) == D3D_OK && written;
    writeLocked({.RowPitch = locked.Pitch, .SlicePitch = 0, .pBits = locked.pBits},
                levels.back(),
                wholeLevel(source, level));
    written = Source->UnlockRect(level) == D3D_OK && written;
  }

  checker.check(written && setup->UpdateTexture(Source.ptr(), Target.ptr()) == D3D_OK, "stream");
  // What a draw needs: a view of the texture, with everything uploaded
  checker.check(getCommonTexture(Target.ptr())->getSampleView(false)
                  != nullptr
                  && !getCommonTexture(Target.ptr())->needsAnyUpload(),
                "ready for a draw");

  // The first level and a small one
  for (const uint32t Index : {0U, source.countSubresources() - 2U}) {
    result.push_back({.reading  = readLevel(setup, *getCommonTexture(Target.ptr()), Index),
                      .expected = dakt::move(levels[Index].data)});
  }
}

void checkStreaming(test::Checker& checker, const DeviceSetup& setup) {
  constexpr uint32t           kTextures = 300U;
  constexpr uint32t           kKeep     = 32U;
  constexpr UINT              kTiny     = 32U;
  constexpr auto              kSizes    = dakt::to_array<UINT>({64U, 128U, 256U, 512U, 1'024U});

  dakt::vector<StreamedLevel> levels;
  uint32t                     correct = 0U;
  uint32t                     total   = 0U;

  const auto                  Verify  = [&]() -> void {
    finish(setup);

    for (const StreamedLevel& level : levels) {
      correct += level.reading.bytes() == level.expected ? 1U : 0U;
      total   += 1U;
    }

    levels.clear();
  };

  for (uint32t i = 0U; i < kTextures; i++) {
    const D3DFORMAT Format = i % 3U == 0U ? D3DFMT_DXT1 : D3DFMT_DXT5;

    // First the small copy, then the texture that replaces it
    streamTexture(checker, setup, kTiny, Format, i, levels);
    streamTexture(checker, setup, kSizes[i % kSizes.size()], Format, i + kTextures, levels);

    if (levels.size() >= usize{kKeep} * 4U) {
      Verify();
    }
  }

  Verify();
  checker.check(total == kTextures * 4U && correct == total, "no upload was lost or mixed up");
  checker.check(setup->getLosableCounter() == 0U, "all textures are gone");
}

void checkDevice(test::Checker& checker, const RealDevice& real) {
  const DeviceSetup Setup(real.device());

  for (const D3DFORMAT Format : kFormats) {
    checkDynamic(checker, Setup, Format);
    checkUpdates(checker, Setup, Format);
  }

  checkOtherTypes(checker, Setup);
  checkManaged(checker, Setup);
  checkStretch(checker, Setup);
  checkDepthStretch(checker, Setup);
  checkReadBack(checker, Setup);
  checkGeneratedMips(checker, Setup);
  checkConversions(checker, Setup);
  checkCompressedFill(checker, Setup);
  checkStreaming(checker, Setup);

  checker.check(Setup->getLosableCounter() == 0U, "all textures are gone");
}

void run(test::Checker& checker) {
  test::real::forEachModel(
    checker, [&checker](const RealDevice& real) -> void { checkDevice(checker, real); });
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
