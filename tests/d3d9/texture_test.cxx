/// @file texture_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the texture, surface and volume objects as an application sees them, on the fake
///        Vulkan driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <span>
#include <string_view>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/include.hxx>
#include <d3d9/surface.hxx>
#include <d3d9/texture.hxx>
#include <d3d9/volume.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/image.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;
using test::DeviceSetup;

constexpr UINT kSize   = 16U;
constexpr UINT kLevels = 5U;

constexpr GUID kGuid   = {
 .Data1 = 0x6F3B'52C1U,
 .Data2 = 0x1D07U,
 .Data3 = 0x4E9AU,
 .Data4 = {0x8BU, 0x21U, 0x5CU, 0x40U, 0x9EU, 0x77U, 0x13U, 0xA0U},
};

auto createTexture(const DeviceSetup& setup,
                   DWORD              usage,
                   D3DPOOL            pool,
                   D3DFORMAT          format = D3DFMT_A8R8G8B8) -> Com<IDirect3DTexture9> {
  Com<IDirect3DTexture9> texture;
  setup->CreateTexture(kSize, kSize, 0U, usage, format, pool, &texture, nullptr);
  return texture;
}

auto createCube(const DeviceSetup& setup, D3DPOOL pool) -> Com<IDirect3DCubeTexture9> {
  Com<IDirect3DCubeTexture9> texture;
  setup->CreateCubeTexture(kSize, 0U, 0U, D3DFMT_A8R8G8B8, pool, &texture, nullptr);
  return texture;
}

auto createVolume(const DeviceSetup& setup, D3DPOOL pool) -> Com<IDirect3DVolumeTexture9> {
  Com<IDirect3DVolumeTexture9> texture;
  setup->CreateVolumeTexture(kSize, kSize, kSize, 0U, 0U, D3DFMT_A8R8G8B8, pool, &texture, nullptr);
  return texture;
}

/// @returns A description of zeroes. The type has no such value, so it cannot be initialized with
/// it.
template <typename Desc> auto emptyDesc() -> Desc {
  return dakt::bit_cast<Desc>(dakt::array<dakt::byte, sizeof(Desc)>{});
}

/// @returns The number of public references to an object
auto countReferences(IUnknown* object) -> ULONG {
  const ULONG ulCount = object->AddRef();

  // Hands the new reference to a pointer that releases it
  Com<IUnknown> extra;
  *&extra = object;

  return ulCount - 1U;
}

/// @brief Asks an object for interfaces and counts those that it has
auto countInterfaces(IUnknown* object, dakt::span<const IID> ids) -> usize {
  usize count = 0U;

  for (const IID& id : ids) {
    Com<IUnknown> result;
    void*         pResult = nullptr;

    if (object->QueryInterface(id, &pResult) == S_OK) {
      // The object is the same one, and has another reference now
      count += pResult == object ? 1U : 0U;
      object->Release();
    }
  }

  return count;
}

/// @brief Checks that references to a part of a texture are references to the texture
/// @param texture The texture
/// @param part A surface or volume of it, with the only other reference
template <typename Texture, typename Part>
void checkForwarding(test::Checker& checker, Texture* texture, Part* part) {
  checker.check(countReferences(texture) == 2U && countReferences(part) == 2U,
                "a reference to the part is one to the texture");

  {
    const Com<Part> Public(part);
    checker.check(countReferences(texture) == 3U, "the counters of both are the same one");
  }

  const ULONG ulPrivate = texture->privateRefCount();

  {
    const Com<Part, false> Private(part);
    checker.check(texture->privateRefCount() == ulPrivate + 1U && part->privateRefCount() == 0U,
                  "private references go to the texture, too");
  }

  checker.check(texture->privateRefCount() == ulPrivate, "released");
}

void checkReferences(test::Checker& checker, const DeviceSetup& setup) {
  const ULONG ulDevice = countReferences(setup.device());

  {
    const auto Flat   = createTexture(setup, 0U, D3DPOOL_DEFAULT);
    const auto Cube   = createCube(setup, D3DPOOL_DEFAULT);
    const auto Volume = createVolume(setup, D3DPOOL_SYSTEMMEM);

    checker.check(countReferences(setup.device()) == ulDevice + 3U,
                  "every object has one reference to the device");

    Com<IDirect3DSurface9> level;
    checker.check(Flat->GetSurfaceLevel(1U, &level) == D3D_OK, "a level");
    checkForwarding(checker, dynamic_cast<D3D9Texture2D*>(Flat.ptr()), getSurface(level.ptr()));
    level = nullptr;

    Com<IDirect3DSurface9> face;
    checker.check(Cube->GetCubeMapSurface(D3DCUBEMAP_FACE_NEGATIVE_Z, 2U, &face) == D3D_OK,
                  "a level of a face");
    checker.check(getSurface(face.ptr())->getFace()
                    == static_cast<UINT>(D3DCUBEMAP_FACE_NEGATIVE_Z)
                    && getSurface(face.ptr())->getMipLevel()
                    == 2U,
                  "the right one");
    checkForwarding(checker, dynamic_cast<D3D9TextureCube*>(Cube.ptr()), getSurface(face.ptr()));
    face = nullptr;

    Com<IDirect3DVolume9> slice;
    checker.check(Volume->GetVolumeLevel(0U, &slice) == D3D_OK, "a volume");
    checkForwarding(
      checker, dynamic_cast<D3D9Texture3D*>(Volume.ptr()), dynamic_cast<D3D9Volume*>(slice.ptr()));
    slice = nullptr;

    checker.check(countReferences(setup.device()) == ulDevice + 3U, "still one for each");
  }

  checker.check(countReferences(setup.device()) == ulDevice && setup->getLosableCounter() == 0U,
                "all objects are gone");

  {
    // A surface is enough to keep its texture
    Com<IDirect3DTexture9> texture = createTexture(setup, 0U, D3DPOOL_DEFAULT);
    Com<IDirect3DSurface9> level;
    texture->GetSurfaceLevel(0U, &level);
    texture = nullptr;

    checker.check(setup->getLosableCounter() == 1U && countReferences(level.ptr()) == 1U,
                  "kept by a surface");

    // Something in the device that still uses it is, too, without a reference of the application
    const Com<D3D9Surface, false> Private(getSurface(level.ptr()));
    level = nullptr;
    checker.check(setup->getLosableCounter() == 1U, "kept by a private reference to a surface");
    checker.check(countReferences(setup.device()) == ulDevice, "which the device does not count");
  }

  checker.check(setup->getLosableCounter() == 0U, "gone");
}

void checkInterfaces(test::Checker& checker, const DeviceSetup& setup) {
  const dakt::array<IID, 9U> Ids = {
   __uuidof(IUnknown),
   __uuidof(IDirect3DResource9),
   __uuidof(IDirect3DBaseTexture9),
   __uuidof(IDirect3DTexture9),
   __uuidof(IDirect3DCubeTexture9),
   __uuidof(IDirect3DVolumeTexture9),
   __uuidof(IDirect3DSurface9),
   __uuidof(IDirect3DVolume9),
   __uuidof(IDirect3DDevice9),
  };

  const auto             Flat   = createTexture(setup, 0U, D3DPOOL_DEFAULT);
  const auto             Cube   = createCube(setup, D3DPOOL_DEFAULT);
  const auto             Volume = createVolume(setup, D3DPOOL_SYSTEMMEM);

  Com<IDirect3DSurface9> level;
  Com<IDirect3DVolume9>  slice;
  Flat->GetSurfaceLevel(0U, &level);
  Volume->GetVolumeLevel(0U, &slice);

  checker.check(countInterfaces(Flat.ptr(), Ids) == 4U, "2D texture");
  checker.check(countInterfaces(Cube.ptr(), Ids) == 4U, "cube texture");
  checker.check(countInterfaces(Volume.ptr(), Ids) == 4U, "volume texture");
  checker.check(countInterfaces(level.ptr(), Ids) == 3U, "surface");
  checker.check(countInterfaces(slice.ptr(), Ids) == 3U, "volume");
  checker.check(Flat->QueryInterface(__uuidof(IUnknown), nullptr) == E_POINTER, "no output");

  checker.check(Flat->GetType()
                  == D3DRTYPE_TEXTURE
                  && Cube->GetType()
                  == D3DRTYPE_CUBETEXTURE
                  && Volume->GetType()
                  == D3DRTYPE_VOLUMETEXTURE
                  && level->GetType()
                  == D3DRTYPE_SURFACE,
                "types");

  void* pContainer = nullptr;
  checker.check(level->GetContainer(__uuidof(IDirect3DTexture9), &pContainer)
                  == S_OK
                  && pContainer
                  == Flat.ptr(),
                "a level is contained in its texture");
  Flat->Release();
  checker.check(slice->GetContainer(__uuidof(IDirect3DVolumeTexture9), &pContainer)
                  == S_OK
                  && pContainer
                  == Volume.ptr(),
                "a volume as well");
  Volume->Release();
  checker.check(level->GetContainer(__uuidof(IDirect3DDevice9), &pContainer) == E_NOINTERFACE,
                "but not in the device");

  Com<IDirect3DSurface9> target;
  setup->CreateRenderTarget(
    kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0U, FALSE, &target, nullptr);
  checker.check(target->GetContainer(__uuidof(IDirect3DDevice9), &pContainer)
                  == S_OK
                  && pContainer
                  == static_cast<IDirect3DDevice9*>(setup.device()),
                "a surface of its own is contained in the device");
  setup->Release();

  Com<IDirect3DDevice9> device;
  checker.check(level->GetDevice(&device) == D3D_OK && device == setup.device(), "the device");
}

void checkPrivateData(test::Checker& checker, const DeviceSetup& setup) {
  constexpr uint32t      kValue  = 42U;

  const auto             Texture = createTexture(setup, 0U, D3DPOOL_DEFAULT);
  Com<IDirect3DSurface9> level;
  Texture->GetSurfaceLevel(0U, &level);

  checker.check(level->SetPrivateData(kGuid, &kValue, sizeof(kValue), 0U) == D3D_OK, "set");

  uint32t value     = 0U;
  DWORD   valueSize = sizeof(value);
  checker.check(level->GetPrivateData(kGuid, &value, &valueSize) == D3D_OK && value == kValue,
                "get");
  checker.check(Texture->GetPrivateData(kGuid, &value, &valueSize) == D3DERR_NOTFOUND,
                "the texture has its own");
}

void checkDescriptions(test::Checker& checker, const DeviceSetup& setup) {
  const auto Flat   = createTexture(setup, D3DUSAGE_DYNAMIC, D3DPOOL_DEFAULT);
  const auto Volume = createVolume(setup, D3DPOOL_SYSTEMMEM);

  checker.check(Flat->GetLevelCount() == kLevels && Volume->GetLevelCount() == kLevels, "levels");

  for (UINT level = 0U; level < kLevels; level++) {
    const uint32t Size = kSize >> level;
    auto          desc = emptyDesc<D3DSURFACE_DESC>();
    checker.check(Flat->GetLevelDesc(level, &desc) == D3D_OK, "describe a level");
    checker.check(desc.Format
                    == D3DFMT_A8R8G8B8
                    && desc.Type
                    == D3DRTYPE_SURFACE
                    && desc.Usage
                    == D3DUSAGE_DYNAMIC
                    && desc.Pool
                    == D3DPOOL_DEFAULT
                    && desc.MultiSampleType
                    == D3DMULTISAMPLE_NONE
                    && desc.Width
                    == Size
                    && desc.Height
                    == Size,
                  "a level");

    auto volume = emptyDesc<D3DVOLUME_DESC>();
    checker.check(Volume->GetLevelDesc(level, &volume) == D3D_OK, "describe a volume");
    checker.check(volume.Type
                    == D3DRTYPE_VOLUME
                    && volume.Pool
                    == D3DPOOL_SYSTEMMEM
                    && volume.Width
                    == Size
                    && volume.Height
                    == Size
                    && volume.Depth
                    == Size,
                  "a volume");
  }

  auto                   desc = emptyDesc<D3DSURFACE_DESC>();
  D3DLOCKED_RECT         rect = {};
  Com<IDirect3DSurface9> level;
  checker.check(Flat->GetLevelDesc(kLevels, &desc) == D3DERR_INVALIDCALL, "no such level");
  checker.check(Flat->GetLevelDesc(0U, nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(Flat->GetSurfaceLevel(kLevels, &level) == D3DERR_INVALIDCALL, "no such level");
  checker.check(Flat->GetSurfaceLevel(0U, nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(Flat->LockRect(kLevels, &rect, nullptr, 0U) == D3DERR_INVALIDCALL, "no such level");
  checker.check(Flat->UnlockRect(kLevels) == D3DERR_INVALIDCALL, "no such level");
}

void checkFaces(test::Checker& checker, const DeviceSetup& setup) {
  constexpr UINT kFaces = 6U;

  const auto     Cube   = createCube(setup, D3DPOOL_SYSTEMMEM);

  for (UINT face = 0U; face < kFaces; face++) {
    const auto     Face = static_cast<D3DCUBEMAP_FACES>(face);
    D3DLOCKED_RECT rect = {};
    checker.check(Cube->LockRect(Face, 1U, &rect, nullptr, 0U) == D3D_OK, "lock a face");
    checker.check(rect.pBits
                    == getCommonTexture(Cube.ptr())->getData((face * kLevels) + 1U)
                    && Cube->UnlockRect(Face, 1U)
                    == D3D_OK,
                  "its own memory");
    checker.check(Cube->AddDirtyRect(Face, nullptr) == D3D_OK, "every face can be dirty");
  }

  // Not a value of the enumeration, but a call that the compiler lets pass
  const auto     NoFace = dakt::bit_cast<D3DCUBEMAP_FACES>(kFaces);
  D3DLOCKED_RECT rect   = {};
  checker.check(Cube->LockRect(NoFace, 0U, &rect, nullptr, 0U) == D3DERR_INVALIDCALL, "no face");
  checker.check(Cube->UnlockRect(NoFace, 0U) == D3DERR_INVALIDCALL, "no face");
  checker.check(Cube->AddDirtyRect(NoFace, nullptr) == D3DERR_INVALIDCALL, "no face");
}

void checkLod(test::Checker& checker, const DeviceSetup& setup) {
  const auto Static  = createTexture(setup, 0U, D3DPOOL_DEFAULT);
  const auto Managed = createTexture(setup, 0U, D3DPOOL_MANAGED);

  checker.check(Static->SetLOD(2U) == 0U && Static->GetLOD() == 0U, "only managed textures");

  const auto MipIndex = [&Managed]() -> uint32t {
    return getCommonTexture(Managed.ptr())->getSampleView(false)->info().mipIndex;
  };

  checker.check(Managed->SetLOD(2U) == 0U && Managed->GetLOD() == 2U && MipIndex() == 2U,
                "the view starts at the level");
  checker.check(Managed->SetLOD(kSize) == 2U && Managed->GetLOD() == kLevels - 1U, "the last one");
  checker.check(Managed->SetLOD(0U) == kLevels - 1U && MipIndex() == 0U, "back");
}

void checkGeneratedMips(test::Checker& checker, const DeviceSetup& setup) {
  const auto Generated = createTexture(setup, D3DUSAGE_AUTOGENMIPMAP, D3DPOOL_DEFAULT);
  const auto Ordinary  = createTexture(setup, 0U, D3DPOOL_DEFAULT);

  checker.check(Generated->GetLevelCount() == 1U, "only one level can be seen");
  checker.check(Generated->GetAutoGenFilterType() == D3DTEXF_LINEAR, "linear by default");
  checker.check(Generated->SetAutoGenFilterType(D3DTEXF_NONE) == D3DERR_INVALIDCALL, "no filter");

  const D3D9CommonTexture& common = *getCommonTexture(Generated.ptr());
  checker.check(!common.needsMipGen(), "nothing to do yet");
  checker.check(Generated->SetAutoGenFilterType(D3DTEXF_POINT)
                  == D3D_OK
                  && Generated->GetAutoGenFilterType()
                  == D3DTEXF_POINT
                  && common.needsMipGen(),
                "another filter needs other levels");
  // Generating them needs pipelines, which is left to the test on the real driver

  checker.check(Ordinary->SetAutoGenFilterType(D3DTEXF_POINT)
                  == D3D_OK
                  && !getCommonTexture(Ordinary.ptr())->needsMipGen(),
                "without an effect on other textures");
}

void checkGdi(test::Checker& checker, const DeviceSetup& setup) {
  Com<IDirect3DSurface9> surface;
  setup->CreateOffscreenPlainSurface(
    kSize, kSize, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &surface, nullptr);

  HDC Hdc = nullptr;
  checker.check(surface->GetDC(nullptr) == D3DERR_INVALIDCALL, "no output");
  checker.check(surface->GetDC(&Hdc) == D3D_OK, "a device context");
  checker.check(surface->GetDC(&Hdc) == D3DERR_INVALIDCALL, "only one at a time");
  checker.check(getSurface(surface.ptr())->getCommonTexture()->isLocked(0U), "locked meanwhile");
  checker.check(surface->ReleaseDC(nullptr) == D3DERR_INVALIDCALL, "not this one");

  if (Hdc != nullptr) {
    constexpr COLORREF kRed    = 0x0000'00FFU;
    constexpr DWORD    kPixel  = 0x00FF'0000U;
    constexpr DWORD    kColors = 0x00FF'FFFFU;

    ::SetPixel(Hdc, 1, 0, kRed);
    ::GdiFlush();

    const auto Pixels = getSurface(surface.ptr())->getCommonTexture()->getDataBytes(0U);
    DWORD      pixel  = 0U;
    dakt::ranges::copy(Pixels.subspan(sizeof(pixel), sizeof(pixel)),
                       dakt::as_writable_bytes(dakt::span(&pixel, 1U)).begin());
    checker.check((pixel & kColors) == kPixel, "GDI draws into the memory of the surface");
    checker.check(surface->ReleaseDC(Hdc) == D3D_OK, "released");
    checker.check(surface->ReleaseDC(Hdc) == D3DERR_INVALIDCALL, "only once");
  }

  Com<IDirect3DSurface9> compressed;
  setup->CreateOffscreenPlainSurface(
    kSize, kSize, D3DFMT_DXT1, D3DPOOL_SYSTEMMEM, &compressed, nullptr);
  checker.check(compressed->GetDC(&Hdc) == D3DERR_INVALIDCALL, "not with every format");
}

auto run() -> int {
  test::Checker checker;

  fake::install();
  fake::reset();

  for (const DWORD dwFlags : {DWORD{0U}, DWORD{D3DCREATE_MULTITHREADED}}) {
    const DeviceSetup Setup(fake::createDevice({}), false, dwFlags);

    checkReferences(checker, Setup);
    checkInterfaces(checker, Setup);
    checkPrivateData(checker, Setup);
    checkDescriptions(checker, Setup);
    checkFaces(checker, Setup);
    checkLod(checker, Setup);
    checkGdi(checker, Setup);

    if (dwFlags == 0U) {
      checkGeneratedMips(checker, Setup);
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
