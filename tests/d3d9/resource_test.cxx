/// @file resource_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the private data and the priority of Direct3D 9 resources, and the rules for
///        textures that need no device
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <concepts>
#include <cstdlib>
#include <string_view>

#include <com/include.hxx>
#include <com/object.hxx>
#include <com/pointer.hxx>
#include <d3d9/common_texture.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/resource.hxx>
#include <d3d9/subresource.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

using test::DeviceSetup;

/// @brief Size of an interface, as the application passes it
constexpr DWORD kInterfaceSize = sizeof(IUnknown*);

constexpr GUID  kGuidA         = {
 .Data1 = 0x6F3B'52C1U,
 .Data2 = 0x1D07U,
 .Data3 = 0x4E9AU,
 .Data4 = {0x8BU, 0x21U, 0x5CU, 0x40U, 0x9EU, 0x77U, 0x13U, 0xA0U},
};
constexpr GUID kGuidB = {
 .Data1 = 0x6F3B'52C2U,
 .Data2 = 0x1D07U,
 .Data3 = 0x4E9AU,
 .Data4 = {0x8BU, 0x21U, 0x5CU, 0x40U, 0x9EU, 0x77U, 0x13U, 0xA0U},
};

/// @brief The smallest resource. A vertex buffer is one that adds few methods.
class TestResource final : public D3D9Resource<IDirect3DVertexBuffer9> {

  public:
    using D3D9Resource::D3D9Resource;

    auto STDMETHODCALLTYPE QueryInterface(REFIID /*riid*/, void** ppvObject) -> HRESULT override {
      initReturnPtr(ppvObject);
      return E_NOINTERFACE;
    }

    void STDMETHODCALLTYPE PreLoad() override {}
    auto STDMETHODCALLTYPE GetType() -> D3DRESOURCETYPE override { return D3DRTYPE_VERTEXBUFFER; }
    auto STDMETHODCALLTYPE Lock(UINT /*OffsetToLock*/,
                                UINT /*SizeToLock*/,
                                void** /*ppbData*/,
                                DWORD /*Flags*/) -> HRESULT override {
      return E_NOTIMPL;
    }
    auto STDMETHODCALLTYPE Unlock() -> HRESULT override { return E_NOTIMPL; }
    auto STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC* /*pDesc*/) -> HRESULT override {
      return E_NOTIMPL;
    }
};

/// @brief An object of the application that can be attached to a resource
class TestObject final : public ComObject<IUnknown> {

  public:
    explicit TestObject(bool& destroyed) noexcept
        : m_destroyed(&destroyed) {}

    ~TestObject() override { *m_destroyed = true; }

    TestObject(const TestObject&)                                      = delete;
    TestObject(TestObject&&)                                           = delete;
    auto                   operator=(const TestObject&) -> TestObject& = delete;
    auto                   operator=(TestObject&&) -> TestObject&      = delete;

    [[nodiscard]] auto     count() const noexcept -> uint32t { return this->refCount(); }

    auto STDMETHODCALLTYPE QueryInterface(REFIID /*riid*/, void** ppvObject) -> HRESULT override {
      initReturnPtr(ppvObject);
      return E_NOINTERFACE;
    }

  private:
    bool* m_destroyed;
};

auto createResource(const DeviceSetup& setup,
                    D3DPOOL            pool       = D3DPOOL_DEFAULT,
                    bool               isExtended = false) -> Com<TestResource> {
  return makeCom<TestResource>(setup.device(), pool, isExtended);
}

constexpr usize kByteCount       = 8U;
using Bytes                      = dakt::array<uint8t, kByteCount>;

constexpr uint8t kUntouched      = 0xCDU;
constexpr Bytes  kUntouchedBytes = {
 kUntouched, kUntouched, kUntouched, kUntouched, kUntouched, kUntouched, kUntouched, kUntouched};

void checkBytes(test::Checker& checker, const DeviceSetup& setup) {
  constexpr Bytes         kData     = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U};
  constexpr DWORD         kPartSize = 5U;
  constexpr Bytes         kPart     = {1U, 2U, 3U, 4U, 5U, kUntouched, kUntouched, kUntouched};
  constexpr DWORD         kNoSize   = 77U;

  const Com<TestResource> Resource  = createResource(setup);
  Bytes                   source    = kData;
  Bytes                   buffer    = kUntouchedBytes;
  DWORD                   size      = sizeof(buffer);

  checker.check(Resource->SetPrivateData(kGuidA, source.data(), kPartSize, 0U) == D3D_OK,
                "set bytes");
  source.fill(0U);

  checker.check(Resource->GetPrivateData(kGuidA, nullptr, &size) == D3D_OK && size == kPartSize,
                "size query");
  size = 0U;
  checker.check(Resource->GetPrivateData(kGuidA, nullptr, &size) == D3D_OK && size == kPartSize,
                "a size query ignores the size passed in");

  size = kPartSize - 1U;
  checker.check(Resource->GetPrivateData(kGuidA, buffer.data(), &size)
                  == D3DERR_MOREDATA
                  && size
                  == kPartSize
                  && buffer
                  == kUntouchedBytes,
                "a small buffer is left alone and the needed size returned");
  checker.check(Resource->GetPrivateData(kGuidA, buffer.data(), &size)
                  == D3D_OK
                  && size
                  == kPartSize
                  && buffer
                  == kPart,
                "an exact buffer gets the copy made when the data was set");

  buffer = kUntouchedBytes;
  size   = sizeof(buffer);
  checker.check(Resource->GetPrivateData(kGuidA, buffer.data(), &size)
                  == D3D_OK
                  && size
                  == kPartSize
                  && buffer
                  == kPart,
                "a large buffer is filled as far as there is data");

  checker.check(Resource->GetPrivateData(kGuidA, nullptr, nullptr) == D3DERR_NOTFOUND,
                "neither a buffer nor a size");
  checker.check(Resource->GetPrivateData(kGuidA, buffer.data(), nullptr) == D3DERR_INVALIDCALL,
                "a buffer without a size");
  checker.check(Resource->GetPrivateData(kGuidB, buffer.data(), nullptr) == D3DERR_INVALIDCALL,
                "a buffer without a size, unknown GUID");

  size = kNoSize;
  checker.check(
    Resource->GetPrivateData(kGuidB, buffer.data(), &size) == D3DERR_NOTFOUND && size == 0U,
    "unknown GUID");
  size = kNoSize;
  checker.check(Resource->GetPrivateData(kGuidB, nullptr, &size) == D3DERR_NOTFOUND && size == 0U,
                "size query for an unknown GUID");

  checker.check(Resource->SetPrivateData(kGuidB, kData.data(), 1U, 0U)
                  == D3D_OK
                  && Resource->SetPrivateData(kGuidA, kData.data(), 2U, 0U)
                  == D3D_OK
                  && Resource->GetPrivateData(kGuidA, nullptr, &size)
                  == D3D_OK
                  && size
                  == 2U
                  && Resource->GetPrivateData(kGuidB, nullptr, &size)
                  == D3D_OK
                  && size
                  == 1U,
                "data is replaced for its own GUID only");

  checker.check(Resource->SetPrivateData(kGuidA, kData.data(), 0U, 0U)
                  == D3D_OK
                  && Resource->GetPrivateData(kGuidA, nullptr, &size)
                  == D3D_OK
                  && size
                  == 0U,
                "no bytes are data as well");

  checker.check(Resource->FreePrivateData(kGuidA)
                  == D3D_OK
                  && Resource->GetPrivateData(kGuidA, nullptr, &size)
                  == D3DERR_NOTFOUND
                  && Resource->GetPrivateData(kGuidB, nullptr, &size)
                  == D3D_OK,
                "freed data is gone, other data is not");
  checker.check(Resource->FreePrivateData(kGuidA) == D3D_OK, "freeing nothing succeeds");
  checker.check(Resource->SetPrivateData(kGuidB, nullptr, 1U, 0U)
                  == D3D_OK
                  && Resource->GetPrivateData(kGuidB, nullptr, &size)
                  == D3DERR_NOTFOUND,
                "setting no data frees it");
}

void checkInterfaceData(test::Checker& checker, const DeviceSetup& setup) {
  bool                  bFirstDestroyed  = false;
  bool                  bSecondDestroyed = false;
  Com<TestObject>       first            = makeCom<TestObject>(bFirstDestroyed);
  const Com<TestObject> Second           = makeCom<TestObject>(bSecondDestroyed);
  IUnknown*             pFirst           = first.ptr();
  IUnknown*             pSecond          = Second.ptr();
  Com<TestResource>     resource         = createResource(setup);

  checker.check(resource->SetPrivateData(kGuidA, pFirst, kInterfaceSize - 1U, D3DSPD_IUNKNOWN)
                  == D3DERR_INVALIDCALL
                  && resource->SetPrivateData(kGuidA, pFirst, kInterfaceSize + 1U, D3DSPD_IUNKNOWN)
                  == D3DERR_INVALIDCALL
                  && resource->SetPrivateData(kGuidA, pFirst, 0U, D3DSPD_IUNKNOWN)
                  == D3DERR_INVALIDCALL
                  && first->count()
                  == 1U,
                "an interface has the size of a pointer");

  DWORD size = 1U;
  checker.check(resource->GetPrivateData(kGuidA, nullptr, &size) == D3DERR_NOTFOUND,
                "a rejected interface is not stored");

  checker.check(resource->SetPrivateData(kGuidA, pFirst, kInterfaceSize, D3DSPD_IUNKNOWN)
                  == D3D_OK
                  && first->count()
                  == 2U,
                "the resource takes a reference");
  checker.check(resource->SetPrivateData(kGuidA, pFirst, kInterfaceSize, D3DSPD_IUNKNOWN)
                  == D3D_OK
                  && first->count()
                  == 2U,
                "setting the same interface again");
  checker.check(resource->SetPrivateData(kGuidA, pSecond, 0U, D3DSPD_IUNKNOWN)
                  == D3DERR_INVALIDCALL
                  && first->count()
                  == 2U,
                "a rejected interface does not replace the old one");

  IUnknown* pResult = nullptr;
  size              = 0U;
  checker.check(resource->GetPrivateData(kGuidA, nullptr, &size)
                  == D3D_OK
                  && size
                  == kInterfaceSize
                  && first->count()
                  == 2U,
                "a size query takes no reference");

  size = kInterfaceSize - 1U;
  checker.check(resource->GetPrivateData(kGuidA, static_cast<void*>(&pResult), &size)
                  == D3DERR_MOREDATA
                  && size
                  == kInterfaceSize
                  && pResult
                  == nullptr
                  && first->count()
                  == 2U,
                "a small buffer gets neither the pointer nor a reference");
  checker.check(resource->GetPrivateData(kGuidA, static_cast<void*>(&pResult), &size)
                  == D3D_OK
                  && size
                  == kInterfaceSize
                  && pResult
                  == pFirst
                  && first->count()
                  == 3U,
                "the same pointer with one more reference");
  checker.check(first->Release() == 2U, "the caller owns that reference");

  checker.check(resource->SetPrivateData(kGuidA, pSecond, kInterfaceSize, D3DSPD_IUNKNOWN)
                  == D3D_OK
                  && first->count()
                  == 1U
                  && Second->count()
                  == 2U,
                "a replaced interface is released");
  checker.check(resource->SetPrivateData(kGuidB, pFirst, kInterfaceSize, D3DSPD_IUNKNOWN)
                  == D3D_OK
                  && resource->FreePrivateData(kGuidA)
                  == D3D_OK
                  && Second->count()
                  == 1U
                  && first->count()
                  == 2U,
                "a freed interface is released, another one is not");

  constexpr uint32t kNumber = 3U;
  checker.check(resource->SetPrivateData(kGuidA, pSecond, kInterfaceSize, D3DSPD_IUNKNOWN)
                  == D3D_OK
                  && resource->SetPrivateData(kGuidA, &kNumber, sizeof(kNumber), 0U)
                  == D3D_OK
                  && Second->count()
                  == 1U,
                "bytes replace an interface");

  // A null interface is stored, unlike null bytes
  size    = kInterfaceSize;
  pResult = pSecond;
  checker.check(resource->SetPrivateData(kGuidA, nullptr, kInterfaceSize, D3DSPD_IUNKNOWN)
                  == D3D_OK
                  && resource->GetPrivateData(kGuidA, static_cast<void*>(&pResult), &size)
                  == D3D_OK
                  && size
                  == kInterfaceSize
                  && pResult
                  == nullptr,
                "null interface");

  // Without the flag the pointer is one to plain bytes. Other flags have no meaning.
  checker.check(
    resource->SetPrivateData(kGuidA, static_cast<const void*>(&pSecond), kInterfaceSize, 2U)
      == D3D_OK
      && Second->count()
      == 1U,
    "a pointer stored as bytes is not referenced");

  first = nullptr;
  checker.check(!bFirstDestroyed, "the resource keeps the object alive");
  checker.check(resource->SetPrivateData(kGuidA, pSecond, kInterfaceSize, D3DSPD_IUNKNOWN)
                  == D3D_OK
                  && Second->count()
                  == 2U,
                "attached to the resource when it goes away");
  resource = nullptr;
  checker.check(bFirstDestroyed && !bSecondDestroyed && Second->count() == 1U,
                "destroying the resource releases its interfaces");
}

void checkPriority(test::Checker& checker, const DeviceSetup& setup) {
  /// @brief A pool and whether its resources have a priority
  struct Row {
      D3DPOOL pool             = D3DPOOL_DEFAULT;
      bool    priority         = false;
      bool    extendedPriority = false;
  };

  constexpr DWORD kFirst  = 7U;
  constexpr DWORD kSecond = 0xFFFF'FFFFU;

  constexpr auto  kRows   = dakt::to_array<Row>({
   {  .pool = D3DPOOL_DEFAULT, .priority = false,  .extendedPriority = true},
   {  .pool = D3DPOOL_MANAGED,  .priority = true, .extendedPriority = false},
   {.pool = D3DPOOL_SYSTEMMEM, .priority = false, .extendedPriority = false},
   {  .pool = D3DPOOL_SCRATCH, .priority = false, .extendedPriority = false},
   {.pool = kD3DPoolManagedEx, .priority = false, .extendedPriority = false},
  });

  for (const Row& row : kRows) {
    for (const bool bExtended : {false, true}) {
      const Com<TestResource> Resource     = createResource(setup, row.pool, bExtended);
      const bool              bHasPriority = bExtended ? row.extendedPriority : row.priority;
      const DWORD             dwFirst      = bHasPriority ? kFirst : 0U;
      const DWORD             dwSecond     = bHasPriority ? kSecond : 0U;

      checker.check(Resource->GetPriority() == 0U, "initial priority");
      checker.check(Resource->SetPriority(kFirst) == 0U && Resource->GetPriority() == dwFirst,
                    "first priority");
      checker.check(
        Resource->SetPriority(kSecond) == dwFirst && Resource->GetPriority() == dwSecond,
        "second priority, returns the first");
      checker.check(Resource->SetPriority(0U) == dwSecond && Resource->GetPriority() == 0U,
                    "back to none");
    }
  }
}

void checkDevice(test::Checker& checker, const DeviceSetup& setup) {
  checker.check(setup.countReferences() == 1U, "nothing holds the device");

  {
    const Com<TestResource> Resource = createResource(setup);
    checker.check(Resource->parent() == setup.device() && setup.countReferences() == 2U,
                  "a resource holds its device");
  }

  checker.check(setup.countReferences() == 1U, "and lets go of it");
}

// The rest of D3D9CommonTexture needs its source, which waits for the device
void checkTextureRules(test::Checker& checker) {
  using Texture = D3D9CommonTexture;

  checker.check(Texture::validateExUsages(0U, false)
                  && Texture::validateExUsages(D3DUSAGE_RESTRICTED_CONTENT, false),
                "usages that need no shared handle");
  checker.check(!Texture::validateExUsages(D3DUSAGE_RESTRICT_SHARED_RESOURCE, false)
                  && !Texture::validateExUsages(D3DUSAGE_RESTRICT_SHARED_RESOURCE_DRIVER, false),
                "usages that need a shared handle, without one");
  checker.check(Texture::validateExUsages(D3DUSAGE_RESTRICT_SHARED_RESOURCE, true)
                  && Texture::validateExUsages(D3DUSAGE_RESTRICT_SHARED_RESOURCE_DRIVER, true),
                "usages that need a shared handle, with one");
  checker.check(!Texture::validateExUsages(D3DUSAGE_RENDERTARGET, true)
                  && !Texture::validateExUsages(D3DUSAGE_DEPTHSTENCIL, true),
                "usages that are not new in D3D9Ex");

  D3D9CommonTextureDesc desc;
  desc.format = D3D9Format::kA8R8G8B8;

  for (const D3DPOOL Pool : {D3DPOOL_DEFAULT, D3DPOOL_MANAGED, kD3DPoolManagedEx}) {
    desc.pool = Pool;
    checker.check(Texture::usesImage(desc), "pools with images");
  }

  for (const D3DPOOL Pool : {D3DPOOL_SYSTEMMEM, D3DPOOL_SCRATCH}) {
    desc.pool = Pool;
    checker.check(!Texture::usesImage(desc), "pools without images");
  }

  desc.pool   = D3DPOOL_DEFAULT;
  desc.format = D3D9Format::kNullFormat;
  checker.check(!Texture::usesImage(desc), "the format NULL has no image");

  D3D9ColorView view;
  checker.check(&view.pick(false) == &view.color && &view.pick(true) == &view.srgb,
                "color and sRGB view");
}

// Subresources cannot be created without the source of the common texture either
static_assert(dakt::derived_from<D3D9Subresource<IDirect3DSurface9>, IDirect3DResource9>);
static_assert(dakt::derived_from<D3D9Subresource<IDirect3DVolume9>, IDirect3DVolume9>);

auto run() -> int {
  test::Checker checker;

  fake::install();
  fake::reset();

  const DeviceSetup Setup(fake::createDevice({}));

  checkBytes(checker, Setup);
  checkInterfaceData(checker, Setup);
  checkPriority(checker, Setup);
  checkDevice(checker, Setup);
  checkTextureRules(checker);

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
