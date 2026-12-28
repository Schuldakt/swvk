/// @file device_texture_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks how textures are locked, uploaded and copied, on the fake Vulkan driver
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <com/include.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/include.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;
using test::DeviceSetup;

constexpr UINT  kSize    = 64U;
constexpr UINT  kLevels  = 7U;
constexpr DWORD kDynamic = D3DUSAGE_DYNAMIC;

/// @brief A 2D texture with all its levels
struct TestTexture {
    Com<IDirect3DTexture9> object;
    D3D9CommonTexture*     common = nullptr;

    TestTexture(const DeviceSetup& setup, D3DFORMAT format, DWORD usage, D3DPOOL pool)
        : object(create(setup, format, usage, pool))
        , common(getCommonTexture(object.ptr())) {}

    [[nodiscard]] static auto
    create(const DeviceSetup& setup, D3DFORMAT format, DWORD usage, D3DPOOL pool)
      -> Com<IDirect3DTexture9> {
      Com<IDirect3DTexture9> texture;
      setup->CreateTexture(kSize, kSize, 0U, usage, format, pool, &texture, nullptr);
      return texture;
    }

    /// @returns The pointer that a lock gives out, or null if it fails
    [[nodiscard]] auto lock(UINT level, const RECT* rect, DWORD flags) const -> dakt::byte* {
      D3DLOCKED_RECT locked = {};
      return object->LockRect(level, &locked, rect, flags) == D3D_OK
               ? static_cast<dakt::byte*>(locked.pBits)
               : nullptr;
    }

    [[nodiscard]] auto unlock(UINT level) const -> bool {
      return object->UnlockRect(level) == D3D_OK;
    }

    /// @returns Distance of the pointer of a lock from the start of the level
    [[nodiscard]] auto offsetOf(UINT level, const dakt::byte* data) const -> ptrdifft {
      return data - static_cast<const dakt::byte*>(common->getData(level));
    }
};

/// @brief Creates a device that only submits commands when it is told to
///
/// The commands of a submission are forgotten as soon as it is done, and the tests count them.
auto createDevice() -> Rc<SwvkDevice> {
  // Describes the physical device, which the second instance finds as well
  const Rc<SwvkDevice> First = fake::createDevice({});
  ::SetEnvironmentVariableA("SWVK_CONFIG", "d3d9.reproducibleCommandStream = True");

  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &fake::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @returns The number of commands of a kind that were recorded
auto countCommands(const DeviceSetup& setup, dakt::string_view name) -> usize {
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);

  usize count = 0U;

  for (const auto& pool : fake::state().pools) {
    for (const auto& buffer : pool->buffers) {
      count += static_cast<usize>(
        dakt::ranges::count_if(buffer->commands, [name](const dakt::string& command) -> bool {
          return command.starts_with(name);
        }));
    }
  }

  return count;
}

/// @brief Counts the uploads that something records
template <typename Fn> auto countUploads(const DeviceSetup& setup, const Fn& fn) -> usize {
  const usize Before = countCommands(setup, "CopyBufferToImage2");
  fn();
  return countCommands(setup, "CopyBufferToImage2") - Before;
}

/// @returns Whether a box is a rectangle of the first slice
auto isBox(const D3DBOX& box, const RECT& rect) -> bool {
  return dakt::cmp_equal(box.Left, rect.left)
         && dakt::cmp_equal(box.Top, rect.top)
         && dakt::cmp_equal(box.Right, rect.right)
         && dakt::cmp_equal(box.Bottom, rect.bottom);
}

constexpr RECT kEmpty = {};
constexpr RECT kAll   = {.left = 0, .top = 0, .right = kSize, .bottom = kSize};

void           checkLockRules(test::Checker& checker, const DeviceSetup& setup) {
  const TestTexture Static(setup, D3DFMT_A8R8G8B8, 0U, D3DPOOL_DEFAULT);
  const TestTexture Dynamic(setup, D3DFMT_A8R8G8B8, kDynamic, D3DPOOL_DEFAULT);

  checker.check(Static.lock(0U, nullptr, 0U) == nullptr, "static textures cannot be locked");
  checker.check(Dynamic.object->LockRect(0U, nullptr, nullptr, 0U) == D3DERR_INVALIDCALL,
                "no output");
  checker.check(Dynamic.lock(0U, nullptr, D3DLOCK_DISCARD | D3DLOCK_READONLY) == nullptr,
                "flags that contradict each other");

  checker.check(Dynamic.lock(0U, nullptr, 0U) != nullptr, "locked");
  checker.check(Dynamic.lock(0U, nullptr, 0U) == nullptr, "not twice");
  checker.check(Dynamic.lock(1U, nullptr, 0U) != nullptr, "but another level");
  checker.check(Dynamic.unlock(0U) && Dynamic.unlock(1U), "unlocked");
  checker.check(Dynamic.unlock(0U), "textures do not mind to be unlocked again");

  Com<IDirect3DSurface9> plain;
  setup->CreateOffscreenPlainSurface(
    kSize, kSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &plain, nullptr);
  checker.check(plain->UnlockRect() == D3DERR_INVALIDCALL, "surfaces do");

  // An error clears the output for D3DPOOL_DEFAULT
  D3DLOCKED_RECT locked = {.Pitch = 1, .pBits = &checker};
  Static.object->LockRect(0U, &locked, nullptr, 0U);
  checker.check(locked.Pitch == 0 && locked.pBits == nullptr, "cleared");
}

void checkRectangles(test::Checker& checker, const DeviceSetup& setup) {
  constexpr RECT     kInner     = {.left = 8, .top = 12, .right = 24, .bottom = 20};
  constexpr RECT     kUnaligned = {.left = 2, .top = 0, .right = 8, .bottom = 8};
  constexpr RECT     kOutside   = {.left = 0, .top = 0, .right = 68, .bottom = 8};
  constexpr RECT     kNothing   = {.left = 8, .top = 8, .right = 8, .bottom = 8};
  constexpr ptrdifft kColor     = ptrdifft{4} * ((12 * 64) + 8);
  constexpr ptrdifft kBlocks    = ptrdifft{16} * ((3 * 16) + 2);

  const TestTexture  Color(setup, D3DFMT_A8R8G8B8, kDynamic, D3DPOOL_DEFAULT);
  const TestTexture  Blocks(setup, D3DFMT_DXT5, kDynamic, D3DPOOL_DEFAULT);

  checker.check(Color.offsetOf(0U, Color.lock(0U, &kInner, 0U)) == kColor, "first texel");
  checker.check(Color.unlock(0U), "unlocked");
  checker.check(Blocks.offsetOf(0U, Blocks.lock(0U, &kInner, 0U)) == kBlocks, "first block");
  checker.check(Blocks.unlock(0U), "unlocked");

  checker.check(Color.lock(0U, &kUnaligned, 0U) != nullptr && Color.unlock(0U), "any rectangle");
  checker.check(Blocks.lock(0U, &kUnaligned, 0U) == nullptr, "only whole blocks");
  checker.check(Blocks.lock(0U, &kOutside, 0U) == nullptr, "outside");
  checker.check(Blocks.lock(0U, &kNothing, 0U) == nullptr, "empty");
}

void checkDirtyBoxes(test::Checker& checker, const DeviceSetup& setup) {
  constexpr RECT    kFirst  = {.left = 0, .top = 0, .right = 8, .bottom = 8};
  constexpr RECT    kSecond = {.left = 16, .top = 24, .right = 32, .bottom = 40};

  constexpr RECT    kBoth   = {.left = 0, .top = 0, .right = 32, .bottom = 40};
  constexpr RECT    kScaled = {.left = 0, .top = 0, .right = 16, .bottom = 16};

  const TestTexture System(setup, D3DFMT_A8R8G8B8, 0U, D3DPOOL_SYSTEMMEM);
  const auto        Lock = [&System](UINT level, const RECT* rect, DWORD flags) -> bool {
    return System.lock(level, rect, flags) != nullptr && System.unlock(level);
  };
  const D3DBOX& box = System.common->getDirtyBox(0U);

  checker.check(isBox(box, kAll), "dirty at first");

  System.common->clearDirtyBoxes();
  checker.check(Lock(0U, nullptr, D3DLOCK_READONLY) && isBox(box, kEmpty), "only read");
  checker.check(Lock(0U, nullptr, D3DLOCK_NO_DIRTY_UPDATE) && isBox(box, kEmpty),
                "the application does not want it");
  checker.check(Lock(0U, &kFirst, 0U) && isBox(box, kFirst), "a rectangle");
  checker.check(Lock(0U, &kSecond, 0U) && isBox(box, kBoth), "both of them");

  System.common->clearDirtyBoxes();
  checker.check(Lock(1U, &kFirst, 0U) && isBox(box, kScaled), "scaled to the first level");

  System.common->clearDirtyBoxes();
  System.object->AddDirtyRect(&kSecond);
  checker.check(isBox(box, kSecond), "added by the application");
  System.object->AddDirtyRect(nullptr);
  checker.check(isBox(box, kAll), "everything");

  // In D3DPOOL_DEFAULT, the flag has no effect
  const TestTexture Dynamic(setup, D3DFMT_A8R8G8B8, kDynamic, D3DPOOL_DEFAULT);
  const usize       Uploads = countUploads(setup, [&]() -> void {
    checker.check(Dynamic.lock(0U, nullptr, D3DLOCK_NO_DIRTY_UPDATE) != nullptr, "lock");
    checker.check(Dynamic.unlock(0U), "unlock");
  });
  checker.check(Uploads == 1U, "uploaded all the same");
}

/// @brief Checks what upstream did for this game: every upload clears the dirty boxes, unless
///        another level still needs them
void checkUploads(test::Checker& checker, const DeviceSetup& setup) {
  constexpr RECT    kFirst  = {.left = 0, .top = 0, .right = 8, .bottom = 8};
  constexpr RECT    kSecond = {.left = 16, .top = 24, .right = 32, .bottom = 40};

  const TestTexture Dynamic(setup, D3DFMT_A8R8G8B8, kDynamic, D3DPOOL_DEFAULT);
  const D3DBOX&     box   = Dynamic.common->getDirtyBox(0U);

  const usize       First = countUploads(setup, [&]() -> void {
    checker.check(Dynamic.lock(0U, nullptr, 0U) != nullptr && Dynamic.unlock(0U), "everything");
  });
  checker.check(First == 1U && isBox(box, kEmpty), "uploaded, nothing is dirty");

  checker.check(Dynamic.lock(0U, &kFirst, 0U) != nullptr && Dynamic.unlock(0U), "a part");
  checker.check(Dynamic.lock(0U, &kSecond, 0U) != nullptr && isBox(box, kSecond),
                "only the part that is locked now");
  checker.check(Dynamic.lock(1U, nullptr, 0U) != nullptr, "another level");

  const usize Second = countUploads(
    setup, [&]() -> void { checker.check(Dynamic.unlock(0U), "the first one is done"); });
  checker.check(Second == 1U && isBox(box, kAll), "the second level needs the box");
  checker.check(Dynamic.unlock(1U) && isBox(box, kEmpty), "both are done");

  const usize Third = countUploads(setup, [&]() -> void {
    checker.check(Dynamic.lock(0U, nullptr, D3DLOCK_READONLY) != nullptr, "read");
    checker.check(Dynamic.unlock(0U), "done");
  });
  checker.check(Third == 0U, "nothing to upload after reading");
  checker.check(Dynamic.common->getBuffer() != nullptr, "dynamic textures keep their memory");
}

void checkManaged(test::Checker& checker, const DeviceSetup& setup) {
  const TestTexture Managed(setup, D3DFMT_DXT1, 0U, D3DPOOL_MANAGED);

  const usize       Locks = countUploads(setup, [&]() -> void {
    for (UINT level = 0U; level < kLevels; level++) {
      checker.check(Managed.lock(level, nullptr, 0U) != nullptr && Managed.unlock(level),
                    "a level");
    }
  });
  checker.check(Locks == 0U && Managed.common->needsAnyUpload(), "not before it is used");

  const usize Preload = countUploads(setup, [&]() -> void { Managed.object->PreLoad(); });
  checker.check(Preload == kLevels && !Managed.common->needsUpload(0U), "all levels");
  checker.check(countUploads(setup, [&]() -> void { Managed.object->PreLoad(); }) <= kLevels,
                "no more than before");
}

/// @brief What the game does for every texture that it streams
void checkStreaming(test::Checker& checker, const DeviceSetup& setup) {
  for (const D3DFORMAT Format : {D3DFMT_DXT1, D3DFMT_DXT5, D3DFMT_A8R8G8B8}) {
    TestTexture       source(setup, Format, 0U, D3DPOOL_SYSTEMMEM);
    const TestTexture Target(setup, Format, 0U, D3DPOOL_DEFAULT);

    for (UINT level = 0U; level < kLevels; level++) {
      const dakt::byte* pData = source.lock(level, nullptr, 0U);
      checker.check(pData != nullptr && source.offsetOf(level, pData) == 0, "lock");
      dakt::ranges::fill(
        source.common->getDataBytes(level).first(source.common->getSubresourceSize(level)),
        static_cast<dakt::byte>(level + 1U));
      checker.check(source.unlock(level), "unlock");
    }

    const usize Uploads = countUploads(setup, [&]() -> void {
      checker.check(setup->UpdateTexture(source.object.ptr(), Target.object.ptr()) == D3D_OK,
                    "update");
    });
    checker.check(Uploads == kLevels, "every level once");
    checker.check(isBox(source.common->getDirtyBox(0U), kEmpty), "nothing is dirty");

    const usize Again = countUploads(setup, [&]() -> void {
      checker.check(setup->UpdateTexture(source.object.ptr(), Target.object.ptr()) == D3D_OK,
                    "update");
    });
    checker.check(Again == 0U, "nothing has changed");

    checker.check(Target.common->getBuffer() == nullptr && Target.common->needsReadback(0U),
                  "the target needs no memory for the CPU");
    source.object = nullptr;
  }
}

void checkUpdateErrors(test::Checker& checker, const DeviceSetup& setup) {
  const TestTexture System(setup, D3DFMT_DXT1, 0U, D3DPOOL_SYSTEMMEM);
  const TestTexture Default(setup, D3DFMT_DXT1, 0U, D3DPOOL_DEFAULT);
  const TestTexture Other(setup, D3DFMT_DXT5, 0U, D3DPOOL_DEFAULT);
  const auto Update = [&setup](const TestTexture& source, const TestTexture& target) -> HRESULT {
    return setup->UpdateTexture(source.object.ptr(), target.object.ptr());
  };

  checker.check(setup->UpdateTexture(nullptr, Default.object.ptr()) == D3DERR_INVALIDCALL, "null");
  checker.check(Update(Default, System) == D3DERR_INVALIDCALL, "the wrong direction");
  checker.check(Update(System, Other) == D3DERR_INVALIDCALL, "another format");

  constexpr RECT         kRect   = {.left = 4, .top = 4, .right = 12, .bottom = 12};
  constexpr RECT         kSplit  = {.left = 2, .top = 4, .right = 10, .bottom = 12};
  constexpr RECT         kFar    = {.left = 60, .top = 60, .right = 80, .bottom = 80};
  constexpr POINT        kPoint  = {.x = 8, .y = 8};
  constexpr POINT        kInside = {.x = 9, .y = 8};

  Com<IDirect3DSurface9> source;
  Com<IDirect3DSurface9> target;
  System.object->GetSurfaceLevel(0U, &source);
  Default.object->GetSurfaceLevel(0U, &target);

  checker.check(setup->UpdateSurface(source.ptr(), &kRect, target.ptr(), &kPoint) == D3D_OK,
                "copy");
  checker.check(setup->UpdateSurface(source.ptr(), &kSplit, target.ptr(), nullptr)
                  == D3DERR_INVALIDCALL,
                "a rectangle inside of blocks");
  checker.check(setup->UpdateSurface(source.ptr(), &kRect, target.ptr(), &kInside)
                  == D3DERR_INVALIDCALL,
                "a point inside of a block");
  checker.check(setup->UpdateSurface(target.ptr(), nullptr, source.ptr(), nullptr)
                  == D3DERR_INVALIDCALL,
                "the wrong direction");

  // Upstream reads past the end of the memory
  const usize Uploads = countUploads(setup, [&]() -> void {
    checker.check(setup->UpdateSurface(source.ptr(), &kFar, target.ptr(), nullptr) == D3D_OK,
                  "a rectangle that ends outside");
  });
  checker.check(Uploads == 1U, "the part inside is copied");
}

void checkSurfaceCreation(test::Checker& checker, const DeviceSetup& setup) {
  Com<IDirect3DSurface9> surface;
  HANDLE                 hShared = nullptr;

  checker.check(
    setup->CreateRenderTarget(
      kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_4_SAMPLES, 0U, FALSE, nullptr, nullptr)
      == D3DERR_INVALIDCALL,
    "no output");
  checker.check(setup->CreateOffscreenPlainSurface(
                  kSize, kSize, D3DFMT_D24S8, D3DPOOL_DEFAULT, &surface, nullptr)
                  == D3DERR_INVALIDCALL,
                "plain surfaces have formats that can be locked");
  checker.check(setup->CreateRenderTargetEx(kSize,
                                            kSize,
                                            D3DFMT_A8R8G8B8,
                                            D3DMULTISAMPLE_NONE,
                                            0U,
                                            FALSE,
                                            &surface,
                                            nullptr,
                                            D3DUSAGE_RENDERTARGET)
                  == D3DERR_INVALIDCALL,
                "the usage is implied");

  // Sharing is not supported, which the application can see from the handle
  Com<IDirect3DTexture9> texture;
  checker.check(
    setup->CreateTexture(
      kSize, kSize, 1U, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &texture, &hShared)
      == D3D_OK
      && hShared
      == INVALID_HANDLE_VALUE,
    "created, but not shared");
  texture = nullptr;
  checker.check(
    setup->CreateTexture(
      kSize, kSize, 1U, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &texture, &hShared)
      == E_INVALIDARG
      && texture
      == nullptr,
    "nothing to open");
}

/// @brief The application can provide the memory of a texture
void checkImportedMemory(test::Checker& checker, const DeviceSetup& setup) {
  constexpr usize                 kBytes = usize{kSize} * kSize * 4U;
  constexpr dakt::byte            kValue{0x5AU};

  dakt::array<dakt::byte, kBytes> memory = {};
  memory.fill(kValue);

  HANDLE                 hShared = memory.data();
  Com<IDirect3DTexture9> texture;
  checker.check(setup->CreateTexture(
                  kSize, kSize, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &texture, &hShared)
                  == D3D_OK,
                "create");

  D3DLOCKED_RECT locked = {};
  checker.check(texture->LockRect(0U, &locked, nullptr, 0U)
                  == D3D_OK
                  && locked.pBits
                  == memory.data()
                  && texture->UnlockRect(0U)
                  == D3D_OK,
                "locks give out the memory of the application");
  checker.check(dakt::ranges::count(memory, kValue) == ptrdifft{kBytes}, "it was not cleared");
}

void checkBuffers(test::Checker& checker, const DeviceSetup& setup) {
  constexpr UINT              kBytes = 256U;

  Com<IDirect3DVertexBuffer9> vertices;
  Com<IDirect3DIndexBuffer9>  indices;
  HANDLE                      hShared = nullptr;

  checker.check(setup->CreateVertexBuffer(kBytes, 0U, 0U, D3DPOOL_DEFAULT, &vertices, nullptr)
                  == D3D_OK,
                "vertices");
  checker.check(setup->CreateIndexBuffer(
                  kBytes, D3DUSAGE_DYNAMIC, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &indices, nullptr)
                  == D3D_OK,
                "indices");
  checker.check(setup->getLosableCounter() == 2U, "two resources");

  void* pData = nullptr;
  checker.check(vertices->Lock(0U, 0U, &pData, 0U) == D3D_OK, "lock");
  const dakt::span Bytes(static_cast<const dakt::byte*>(pData), kBytes);
  checker.check(
    dakt::ranges::all_of(Bytes, [](dakt::byte value) -> bool { return value == dakt::byte{0U}; }),
    "new buffers are empty");
  vertices->Unlock();

  vertices = nullptr;
  checker.check(setup->CreateVertexBuffer(0U, 0U, 0U, D3DPOOL_DEFAULT, &vertices, nullptr)
                  == D3DERR_INVALIDCALL,
                "no size");
  checker.check(setup->CreateVertexBuffer(kBytes, 0U, 0U, D3DPOOL_DEFAULT, nullptr, nullptr)
                  == D3DERR_INVALIDCALL,
                "no output");
  checker.check(setup->CreateVertexBuffer(kBytes, 0U, 0U, D3DPOOL_SYSTEMMEM, &vertices, &hShared)
                  == D3DERR_NOTAVAILABLE,
                "nothing to share");
  indices = nullptr;
  checker.check(setup->getLosableCounter() == 0U, "both are gone");
}

/// @brief The fake driver has no images with more than one slice
void checkFailure(test::Checker& checker, const DeviceSetup& setup) {
  Com<IDirect3DVolumeTexture9> texture;
  checker.check(setup->CreateVolumeTexture(
                  kSize, kSize, 2U, 1U, 0U, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &texture, nullptr)
                  == D3DERR_OUTOFVIDEOMEMORY,
                "an image that the driver does not support");
  checker.check(texture == nullptr && setup->getLosableCounter() == 0U, "nothing was counted");
}

auto run() -> int {
  test::Checker checker;

  fake::install();
  fake::reset();

  for (const bool bExtended : {false, true}) {
    const DeviceSetup Setup(createDevice(), bExtended);

    checkLockRules(checker, Setup);
    checkRectangles(checker, Setup);
    checkDirtyBoxes(checker, Setup);
    checkUploads(checker, Setup);
    checkStreaming(checker, Setup);
    checkUpdateErrors(checker, Setup);
    checkSurfaceCreation(checker, Setup);
    checkImportedMemory(checker, Setup);
    checkBuffers(checker, Setup);
    checkFailure(checker, Setup);

    if (!bExtended) {
      checkManaged(checker, Setup);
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
