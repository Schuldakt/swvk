/// @file common_texture_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks which textures can be described and how they are laid out, on the fake Vulkan
/// driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <string_view>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/texture.hxx>
#include <d3d9/util.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

using MapMode  = D3D9CommonTextureMapMode;
using test::DeviceSetup;

constexpr auto kFormats = dakt::to_array<D3D9Format>({
 D3D9Format::kA8R8G8B8, D3D9Format::kX8R8G8B8,    D3D9Format::kR8G8B8,       D3D9Format::kR5G6B5,
 D3D9Format::kA8,       D3D9Format::kL8,          D3D9Format::kP8,           D3D9Format::kDXT1,
 D3D9Format::kDXT2,     D3D9Format::kDXT3,        D3D9Format::kDXT4,         D3D9Format::kDXT5,
 D3D9Format::kATI1,     D3D9Format::kATI2,        D3D9Format::kD24S8,        D3D9Format::kD24X8,
 D3D9Format::kD16,      D3D9Format::kD16Lockable, D3D9Format::kD32FLockable, D3D9Format::kINTZ,
 D3D9Format::kR32F,     D3D9Format::kNullFormat,  D3D9Format::kUYVY,         D3D9Format::kUnknown,
});

constexpr auto kPools   = dakt::to_array<D3DPOOL>(
  {D3DPOOL_DEFAULT, D3DPOOL_MANAGED, D3DPOOL_SYSTEMMEM, D3DPOOL_SCRATCH, kD3DPoolManagedEx});

constexpr auto kTypes = dakt::to_array<D3DRESOURCETYPE>(
  {D3DRTYPE_TEXTURE, D3DRTYPE_CUBETEXTURE, D3DRTYPE_VOLUMETEXTURE, D3DRTYPE_SURFACE});

constexpr auto kUsages = dakt::to_array<DWORD>({D3DUSAGE_RENDERTARGET,
                                                D3DUSAGE_DEPTHSTENCIL,
                                                D3DUSAGE_DYNAMIC,
                                                D3DUSAGE_AUTOGENMIPMAP,
                                                D3DUSAGE_WRITEONLY});

constexpr UINT kSize   = 16U;

/// @returns The rules for the pool, the usage and the format of a texture, as Direct3D 9 has them
auto isAllowed(const DeviceSetup& setup, D3DRESOURCETYPE type, const D3D9CommonTextureDesc& desc)
  -> bool {
  const auto Has = [&desc](DWORD usage) noexcept -> bool { return (desc.usage & usage) != 0U; };

  const D3D9VkFormatMapping Mapping     = setup->getAdapter().getFormatMapping(desc.format);
  const bool                bDepth      = isDepthStencilFormat(desc.format);
  const bool                bDefault    = desc.pool == D3DPOOL_DEFAULT;
  const bool                bAttachment = Has(D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL);
  const bool                bPlain      = type == D3DRTYPE_SURFACE && !bAttachment;
  const bool bKnown = Mapping.isValid()
                      || desc.format
                      == D3D9Format::kNullFormat
                      || (desc.pool
                          == D3DPOOL_SCRATCH
                          && setup->getAdapter().getUnsupportedFormatInfo(desc.format)->elementSize
                          != 0U);

  // Each of these alone makes a description invalid
  const dakt::array<bool, 15U> Problems = {
   !bKnown,
   type == D3DRTYPE_CUBETEXTURE && Mapping.aspect != VK_IMAGE_ASPECT_COLOR_BIT,
   setup->isExtended() && desc.pool == D3DPOOL_MANAGED,
   isPoolManaged(desc.pool) && Has(D3DUSAGE_DYNAMIC),
   Has(D3DUSAGE_WRITEONLY),
   bAttachment && !bDefault,
   bAttachment && Has(D3DUSAGE_DYNAMIC),
   bDepth && !bDefault && !bPlain,
   bDepth && Has(D3DUSAGE_RENDERTARGET),
   !bDepth && Has(D3DUSAGE_DEPTHSTENCIL),
   type == D3DRTYPE_VOLUMETEXTURE && Has(D3DUSAGE_RENDERTARGET),
   type == D3DRTYPE_VOLUMETEXTURE && desc.pool == D3DPOOL_SCRATCH && Has(D3DUSAGE_DYNAMIC),
   type == D3DRTYPE_SURFACE && (Has(D3DUSAGE_AUTOGENMIPMAP) || desc.pool == D3DPOOL_MANAGED),
   desc.format == D3D9Format::kATI2 && Has(D3DUSAGE_RENDERTARGET),
   desc.format
     == D3D9Format::kATI2
     && setup->isExtended()
     && bPlain
     && desc.pool
     != D3DPOOL_SCRATCH,
  };

  return dakt::ranges::none_of(Problems, [](bool problem) -> bool { return problem; });
}

auto makeDesc(D3D9Format format, D3DPOOL pool, DWORD usage) -> D3D9CommonTextureDesc {
  D3D9CommonTextureDesc desc;
  desc.width     = kSize;
  desc.height    = kSize;
  desc.depth     = 1U;
  desc.arraySize = 1U;
  desc.format    = format;
  desc.pool      = pool;
  desc.usage     = usage;
  return desc;
}

/// @returns The usage flags whose bits are set
auto combineUsages(uint32t bits) -> DWORD {
  DWORD usage = 0U;

  for (uint32t i = 0U; i < kUsages.size(); i++) {
    usage |= ((bits >> i) & 1U) != 0U ? kUsages[i] : 0U;
  }

  return usage;
}

/// @brief Checks a format with every pool and combination of usages
void checkFormat(test::Checker&     checker,
                 const DeviceSetup& setup,
                 D3DRESOURCETYPE    type,
                 D3D9Format         format) {
  for (const D3DPOOL Pool : kPools) {
    for (uint32t bits = 0U; bits < (1U << kUsages.size()); bits++) {
      D3D9CommonTextureDesc desc     = makeDesc(format, Pool, combineUsages(bits));
      const bool            bAllowed = isAllowed(setup, type, desc);
      const HRESULT         Result =
        D3D9CommonTexture::normalizeTextureProperties(*setup.device(), type, desc);

      checker.check(Result == (bAllowed ? D3D_OK : D3DERR_INVALIDCALL),
                    "format, pool, usage and type");
    }
  }
}

void checkCombinations(test::Checker& checker, const DeviceSetup& setup) {
  for (const D3DRESOURCETYPE Type : kTypes) {
    for (const D3D9Format Format : kFormats) {
      // A surface asks the adapter as well, which does not know this format
      if (Type != D3DRTYPE_SURFACE || Format != D3D9Format::kUnknown) {
        checkFormat(checker, setup, Type, Format);
      }
    }
  }
}

/// @returns The number of levels after the description was checked, 0 if it is not valid
auto normalizeLevels(const DeviceSetup& setup, D3D9CommonTextureDesc desc, D3DRESOURCETYPE type)
  -> uint32t {
  const HRESULT Result = D3D9CommonTexture::normalizeTextureProperties(*setup.device(), type, desc);
  return SUCCEEDED(Result) ? desc.mipLevels : 0U;
}

void checkSizes(test::Checker& checker, const DeviceSetup& setup) {
  constexpr uint32t     kLargest       = 16'384U;
  constexpr uint32t     kLargestVolume = 8'192U;
  constexpr uint32t     kMaxLevels     = 20U;

  D3D9CommonTextureDesc desc           = makeDesc(D3D9Format::kA8R8G8B8, D3DPOOL_SYSTEMMEM, 0U);

  for (uint32t width = 1U; width <= kLargest; width = (width * 2U) + (width % 3U)) {
    desc.width            = width;
    const uint32t Largest = dakt::max(width, desc.height);
    const auto    Levels  = static_cast<uint32t>(dakt::bit_width(Largest));

    for (uint32t levels = 0U; levels < kMaxLevels; levels++) {
      desc.mipLevels         = levels;
      const uint32t Expected = levels == 0U || levels > Levels ? Levels : levels;
      checker.check(normalizeLevels(setup, desc, D3DRTYPE_TEXTURE) == Expected, "levels");
    }

    desc.usage = D3DUSAGE_AUTOGENMIPMAP;
    checker.check(normalizeLevels(setup, desc, D3DRTYPE_TEXTURE) == Levels, "generated levels");
    desc.usage = 0U;
  }

  desc.width = kLargest;
  checker.check(normalizeLevels(setup, desc, D3DRTYPE_TEXTURE) != 0U, "the largest texture");
  checker.check(normalizeLevels(setup, desc, D3DRTYPE_VOLUMETEXTURE) == 0U, "too large");
  desc.width = kLargest + 1U;
  checker.check(normalizeLevels(setup, desc, D3DRTYPE_TEXTURE) == 0U, "too large");
  desc.width = kLargestVolume;
  desc.depth = kLargestVolume + 1U;
  checker.check(normalizeLevels(setup, desc, D3DRTYPE_VOLUMETEXTURE) == 0U, "too deep");
  desc.depth = 0U;
  checker.check(normalizeLevels(setup, desc, D3DRTYPE_VOLUMETEXTURE) == 0U, "empty");

  for (const D3D9Format Format : {D3D9Format::kDXT1, D3D9Format::kDXT3, D3D9Format::kDXT5}) {
    for (uint32t size = 1U; size <= kSize; size++) {
      desc              = makeDesc(Format, D3DPOOL_SYSTEMMEM, 0U);
      desc.width        = size;
      desc.height       = kSize;
      const bool bValid = size % 4U == 0U;
      checker.check((normalizeLevels(setup, desc, D3DRTYPE_TEXTURE) != 0U) == bValid, "blocks");
      desc.width  = kSize;
      desc.height = size;
      checker.check((normalizeLevels(setup, desc, D3DRTYPE_TEXTURE) != 0U) == bValid, "blocks");
    }
  }
}

void checkSamples(test::Checker& checker, const DeviceSetup& setup) {
  const auto Check = [&setup](D3D9CommonTextureDesc desc, D3DRESOURCETYPE type) -> HRESULT {
    return D3D9CommonTexture::normalizeTextureProperties(*setup.device(), type, desc);
  };

  D3D9CommonTextureDesc desc =
    makeDesc(D3D9Format::kA8R8G8B8, D3DPOOL_DEFAULT, D3DUSAGE_RENDERTARGET);
  desc.multiSample = D3DMULTISAMPLE_4_SAMPLES;
  checker.check(Check(desc, D3DRTYPE_SURFACE) == D3D_OK, "4 samples");
  checker.check(Check(desc, D3DRTYPE_TEXTURE) == D3DERR_INVALIDCALL, "textures have one");

  desc.isLockable = true;
  checker.check(Check(desc, D3DRTYPE_SURFACE) == D3DERR_INVALIDCALL, "not lockable");
  desc.isLockable  = false;

  desc.multiSample = D3DMULTISAMPLE_3_SAMPLES;
  checker.check(Check(desc, D3DRTYPE_SURFACE) == D3DERR_NOTAVAILABLE, "no power of two");

  desc         = makeDesc(D3D9Format::kD24S8, D3DPOOL_DEFAULT, D3DUSAGE_DEPTHSTENCIL);
  desc.discard = true;
  checker.check(Check(desc, D3DRTYPE_SURFACE) == D3D_OK, "depth can be discarded");
  desc.format = D3D9Format::kD16Lockable;
  checker.check(FAILED(Check(desc, D3DRTYPE_SURFACE)), "not if it can be locked");
}

/// @returns A texture, which has to be possible
auto createTexture(test::Checker&     checker,
                   const DeviceSetup& setup,
                   UINT               width,
                   UINT               height,
                   DWORD              usage,
                   D3D9Format         format,
                   D3DPOOL            pool) -> Com<IDirect3DTexture9> {
  Com<IDirect3DTexture9> texture;
  const HRESULT          Result = setup->CreateTexture(
    width, height, 0U, usage, dakt::bit_cast<D3DFORMAT>(format), pool, &texture, nullptr);
  checker.check(Result == D3D_OK, "create a texture");
  return texture;
}

void checkLayout(test::Checker& checker, const DeviceSetup& setup) {
  struct Format {
      D3D9Format format;
      UINT       elementSize;
      UINT       blockSize;
  };

  constexpr auto kCases    = dakt::to_array<Format>({
   {    .format = D3D9Format::kDXT1,  .elementSize = 8U, .blockSize = 4U},
   {    .format = D3D9Format::kDXT5, .elementSize = 16U, .blockSize = 4U},
   {.format = D3D9Format::kA8R8G8B8,  .elementSize = 4U, .blockSize = 1U},
   {  .format = D3D9Format::kR5G6B5,  .elementSize = 2U, .blockSize = 1U},
   {      .format = D3D9Format::kA8,  .elementSize = 1U, .blockSize = 1U},
  });
  constexpr UINT kWidth    = 64U;
  constexpr UINT kHeight   = 20U;
  constexpr UINT kRowAlign = 4U;
  constexpr UINT kPadding  = 64U;

  for (const Format& entry : kCases) {
    const auto Texture =
      createTexture(checker, setup, kWidth, kHeight, 0U, entry.format, D3DPOOL_SYSTEMMEM);
    D3D9CommonTexture& common = *getCommonTexture(Texture.ptr());
    UINT               total  = 0U;

    checker.check(common.countSubresources() == static_cast<UINT>(dakt::bit_width(kWidth)),
                  "a full chain");

    for (UINT level = 0U; level < common.countSubresources(); level++) {
      const uint32t Columns =
        (dakt::max(kWidth >> level, 1U) + entry.blockSize - 1U) / entry.blockSize;
      const uint32t Rows =
        (dakt::max(kHeight >> level, 1U) + entry.blockSize - 1U) / entry.blockSize;
      const uint32t Pitch = align(Columns * entry.elementSize, kRowAlign);

      checker.check(common.getSubresourceSize(level) == VkDeviceSize{Pitch} * Rows,
                    "size of a level");
      checker.check(common.getDataBytes(level).data()
                      == common.getDataBytes(0U).subspan(total).data(),
                    "levels follow each other");
      total += Pitch * Rows;
    }

    checker.check(common.getTotalSize() > total && common.getTotalSize() <= total + kPadding,
                  "some padding");
  }
}

void checkProperties(test::Checker& checker, const DeviceSetup& setup) {
  const auto Static =
    createTexture(checker, setup, kSize, kSize, 0U, D3D9Format::kDXT5, D3DPOOL_DEFAULT);
  const auto System =
    createTexture(checker, setup, kSize, kSize, 0U, D3D9Format::kDXT5, D3DPOOL_SYSTEMMEM);
  const auto Managed =
    createTexture(checker, setup, kSize, kSize, 0U, D3D9Format::kDXT5, D3DPOOL_MANAGED);
  const auto Generated = createTexture(
    checker, setup, kSize, kSize, D3DUSAGE_AUTOGENMIPMAP, D3D9Format::kA8R8G8B8, D3DPOOL_DEFAULT);
  const auto Shadow = createTexture(
    checker, setup, kSize, kSize, D3DUSAGE_DEPTHSTENCIL, D3D9Format::kD24S8, D3DPOOL_DEFAULT);
  const auto Null = createTexture(
    checker, setup, kSize, kSize, D3DUSAGE_RENDERTARGET, D3D9Format::kNullFormat, D3DPOOL_DEFAULT);

  const D3D9CommonTexture& first = *getCommonTexture(Static.ptr());
  checker.check(first.getMapMode()
                  == MapMode::kBacked
                  && first.getImage()
                  != nullptr
                  && first.getBuffer()
                  == nullptr
                  && !first.desc().isLockable
                  && !first.needsAnyUpload(),
                "static textures have no mapping buffer");

  const D3D9CommonTexture& second = *getCommonTexture(System.ptr());
  checker.check(second.getMapMode()
                  == MapMode::kSystemMem
                  && second.getImage()
                  == nullptr
                  && second.getBuffer()
                  != nullptr,
                "textures in system memory have no image");

  const D3D9CommonTexture& third = *getCommonTexture(Managed.ptr());
  checker.check(
    third.getImage() != nullptr && third.getBuffer() != nullptr && third.needsUpload(0U),
    "managed textures have both, and start with an upload");

  const D3D9CommonTexture& fourth = *getCommonTexture(Generated.ptr());
  checker.check(fourth.exposedMipLevels() == 1U && fourth.desc().mipLevels > 1U,
                "generated levels are not visible");

  const D3D9CommonTexture& fifth = *getCommonTexture(Shadow.ptr());
  checker.check(fifth.isShadow() && fifth.getSampleView(true) == fifth.getSampleView(false),
                "depth textures are compared, and have no sRGB view");
  checker.check(fifth.getSampleView(false)->info().aspects == VK_IMAGE_ASPECT_DEPTH_BIT,
                "only depth is sampled");

  const D3D9CommonTexture& sixth = *getCommonTexture(Null.ptr());
  checker.check(
    sixth.getMapMode() == MapMode::kNone && sixth.getImage() == nullptr && sixth.isNull(),
    "the format without contents");
}

void checkMemory(test::Checker& checker, const DeviceSetup& setup) {
  constexpr UINT kLarge   = 2'048U;

  const UINT     uiBefore = setup->GetAvailableTextureMem();

  {
    const auto Texture =
      createTexture(checker, setup, kLarge, kLarge, 0U, D3D9Format::kA8R8G8B8, D3DPOOL_DEFAULT);
    checker.check(setup->isExtended() == (setup->GetAvailableTextureMem() == uiBefore),
                  "less memory, but only for Direct3D 9");
    checker.check(setup->getLosableCounter() == 1U, "one resource");
  }

  checker.check(setup->GetAvailableTextureMem() == uiBefore && setup->getLosableCounter() == 0U,
                "the memory is back");
}

auto run() -> int {
  test::Checker checker;

  fake::install();
  fake::reset();

  for (const bool bExtended : {false, true}) {
    const DeviceSetup Setup(fake::createDevice({}), bExtended);

    checkCombinations(checker, Setup);
    checkSizes(checker, Setup);
    checkSamples(checker, Setup);
    checkLayout(checker, Setup);
    checkMemory(checker, Setup);

    if (!bExtended) {
      checkProperties(checker, Setup);
    }

    checker.check(Setup->getLosableCounter() == 0U, "all textures are gone");
  }

  checker.check(fake::isClean(), "nothing is left behind");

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
