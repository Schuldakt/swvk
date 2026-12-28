/// @file buffer_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the COM behavior of vertex and index buffers, and of the device they belong to
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <string_view>

#include <com/include.hxx>
#include <com/object.hxx>
#include <com/pointer.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/object_lookup.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

using test::DeviceSetup;

constexpr UINT kSize = 96U;

constexpr GUID kGuid = {
 .Data1 = 0x6F3B'52C1U,
 .Data2 = 0x1D07U,
 .Data3 = 0x4E9AU,
 .Data4 = {0x8BU, 0x21U, 0x5CU, 0x40U, 0x9EU, 0x77U, 0x13U, 0xA0U},
};

constexpr D3D9BufferDesc kVertexDesc = {
 .type   = D3DRTYPE_VERTEXBUFFER,
 .size   = kSize,
 .usage  = D3DUSAGE_WRITEONLY,
 .format = D3D9Format::kVertexData,
 .pool   = D3DPOOL_DEFAULT,
 .fvf    = D3DFVF_XYZ | D3DFVF_DIFFUSE,
};

constexpr D3D9BufferDesc kIndexDesc = {
 .type   = D3DRTYPE_INDEXBUFFER,
 .size   = kSize,
 .usage  = D3DUSAGE_DYNAMIC,
 .format = D3D9Format::kIndex16,
 .pool   = D3DPOOL_SYSTEMMEM,
};

/// @returns The public reference count of a COM object
auto countOf(IUnknown* object) -> ULONG {
  const ULONG ulCount = object->AddRef();
  // Takes over the new reference
  Com<IUnknown> reference;
  *&reference = object;
  return ulCount - 1U;
}

/// @brief Queries an interface and gives it back
/// @returns Whether the query succeeded, with the same object and one more reference
auto supports(IUnknown* object, REFIID riid) -> bool {
  const ULONG   ulBefore = countOf(object);
  void*         pResult  = object;
  const HRESULT Result   = object->QueryInterface(riid, &pResult);

  if (FAILED(Result)) {
    // Anything but a clean failure counts as support, which no caller expects
    return Result != E_NOINTERFACE || pResult != nullptr || countOf(object) != ulBefore;
  }

  const bool bSame = pResult == object && countOf(object) == ulBefore + 1U;
  object->Release();
  return bSame;
}

/// @brief Checks what is the same for both kinds of buffers
/// @param own The interface of the buffer
/// @param other The interface of the other kind
template <typename Buffer>
void checkObject(test::Checker&        checker,
                 const DeviceSetup&    setup,
                 const D3D9BufferDesc& desc,
                 REFIID                own,
                 REFIID                other) {
  const ULONG ulDevice = countOf(setup.device());
  Com<Buffer> buffer   = setup.createBuffer<Buffer>(desc);

  checker.check(countOf(setup.device()) == ulDevice + 1U, "a buffer holds its device");
  checker.check(countOf(buffer.ptr()) == 1U && buffer->privateRefCount() == 1U,
                "all public references are one private reference");

  checker.check(supports(buffer.ptr(), __uuidof(IUnknown))
                  && supports(buffer.ptr(), __uuidof(IDirect3DResource9))
                  && supports(buffer.ptr(), own),
                "interfaces of the buffer");
  checker.check(!supports(buffer.ptr(), other)
                  && !supports(buffer.ptr(), __uuidof(IDirect3DBaseTexture9))
                  && !supports(buffer.ptr(), __uuidof(IDirect3DDevice9)),
                "interfaces of something else");
  checker.check(buffer->QueryInterface(own, nullptr) == E_POINTER, "query without an output");

  checker.check(buffer->GetType() == desc.type, "type");
  checker.check(buffer->GetDesc(nullptr) == D3DERR_INVALIDCALL, "description without an output");

  IDirect3DDevice9* pDevice = nullptr;
  checker.check(buffer->GetDevice(&pDevice) == D3D_OK && pDevice == setup.device(), "the device");
  checker.check(pDevice->Release() == ulDevice + 1U, "with a reference");
  checker.check(buffer->GetDevice(nullptr) == D3DERR_INVALIDCALL, "device without an output");

  // Locks, whose effects are up to the common buffer
  constexpr UINT kOffset = 4U;
  void*          pData   = nullptr;
  checker.check(buffer->Lock(0U, 0U, nullptr, 0U) == D3DERR_INVALIDCALL, "lock without an output");
  checker.check(buffer->Lock(0U, 0U, &pData, 0U) == D3D_OK && pData != nullptr, "lock");
  checker.check(buffer->Lock(kOffset, kOffset, &pData, 0U) == D3D_OK, "lock again");
  checker.check(buffer->getCommonBuffer().getLockCount() == 2U, "both locks count");
  checker.check(buffer->Unlock() == D3D_OK && buffer->Unlock() == D3D_OK, "unlock");
  checker.check(buffer->Unlock() == D3D_OK, "unlock without a lock");
  buffer->PreLoad();

  // Private data comes from the base
  constexpr DWORD kValue = 0x1234'5678U;
  DWORD           value  = 0U;
  DWORD           size   = sizeof(value);
  checker.check(buffer->SetPrivateData(kGuid, &kValue, sizeof(kValue), 0U)
                  == D3D_OK
                  && buffer->GetPrivateData(kGuid, &value, &size)
                  == D3D_OK
                  && value
                  == kValue
                  && buffer->FreePrivateData(kGuid)
                  == D3D_OK
                  && buffer->GetPrivateData(kGuid, &value, &size)
                  == D3DERR_NOTFOUND,
                "private data");

  checker.check(getCommonBuffer(buffer)
                  == &buffer->getCommonBuffer()
                  && getCommonBuffer(buffer.ptr())
                  == &buffer->getCommonBuffer()
                  && getCommonBuffer(Com<Buffer>())
                  == nullptr,
                "common part of an object, or of none");

  // The device keeps bound buffers with private references
  Com<Buffer, false> bound = buffer.prvRef();
  checker.check(countOf(buffer.ptr()) == 1U && buffer->privateRefCount() == 2U,
                "a private reference is not visible");
  buffer = nullptr;
  checker.check(countOf(setup.device()) == ulDevice && bound->privateRefCount() == 1U,
                "it does not hold the device");
  checker.check(bound->Release() == 0U && bound->privateRefCount() == 1U,
                "the application cannot release it");

  buffer = bound.pubRef();
  checker.check(countOf(setup.device()) == ulDevice + 1U, "in use by the application again");

  const uint32t Losable = setup->getLosableCounter();
  bound                 = nullptr;
  buffer                = nullptr;
  checker.check(countOf(setup.device())
                  == ulDevice
                  && setup->getLosableCounter()
                  + (desc.pool == D3DPOOL_DEFAULT ? 1U : 0U)
                  == Losable,
                "destroyed with the last reference");
}

/// @returns A structure of zeros, although some enumerations in it have no such value
template <typename T> auto zeroed() -> T {
  return dakt::bit_cast<T>(dakt::array<dakt::byte, sizeof(T)>{});
}

void checkDescriptions(test::Checker& checker, const DeviceSetup& setup) {
  const auto Vertex     = setup.createBuffer<D3D9VertexBuffer>(kVertexDesc);
  const auto Index      = setup.createBuffer<D3D9IndexBuffer>(kIndexDesc);
  auto       vertexDesc = zeroed<D3DVERTEXBUFFER_DESC>();
  auto       indexDesc  = zeroed<D3DINDEXBUFFER_DESC>();

  checker.check(Vertex->GetDesc(&vertexDesc)
                  == D3D_OK
                  && vertexDesc.Format
                  == D3DFMT_VERTEXDATA
                  && vertexDesc.Type
                  == D3DRTYPE_VERTEXBUFFER
                  && vertexDesc.Usage
                  == kVertexDesc.usage
                  && vertexDesc.Pool
                  == kVertexDesc.pool
                  && vertexDesc.Size
                  == kSize
                  && vertexDesc.FVF
                  == kVertexDesc.fvf,
                "description of a vertex buffer");
  checker.check(Index->GetDesc(&indexDesc)
                  == D3D_OK
                  && indexDesc.Format
                  == D3DFMT_INDEX16
                  && indexDesc.Type
                  == D3DRTYPE_INDEXBUFFER
                  && indexDesc.Usage
                  == kIndexDesc.usage
                  && indexDesc.Pool
                  == kIndexDesc.pool
                  && indexDesc.Size
                  == kSize,
                "description of an index buffer");
}

/// @brief Checks which buffers have a priority: managed ones, or on D3D9Ex those in the default
/// pool
void checkPriority(test::Checker& checker, const DeviceSetup& setup) {
  constexpr DWORD kPriority = 5U;

  for (const D3DPOOL Pool : {D3DPOOL_DEFAULT, D3DPOOL_MANAGED, D3DPOOL_SYSTEMMEM}) {
    const Com<D3D9VertexBuffer> Buffer = setup.createBuffer(kSize, 0U, Pool);
    const bool bHasPriority = Pool == (setup->isExtended() ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED);

    checker.check(Buffer->SetPriority(kPriority)
                    == 0U
                    && Buffer->GetPriority()
                    == (bHasPriority ? kPriority : 0U),
                  "priority");
  }
}

void checkDevice(test::Checker& checker, const DeviceSetup& setup) {
  D3D9DeviceEx* pDevice = setup.device();

  checker.check(supports(pDevice, __uuidof(IUnknown))
                  && supports(pDevice, __uuidof(IDirect3DDevice9)),
                "interfaces of every device");
  checker.check(supports(pDevice, __uuidof(IDirect3DDevice9Ex)) == setup->isExtended(),
                "interface of a D3D9Ex device");
  checker.check(!supports(pDevice, __uuidof(IDirect3DResource9))
                  && pDevice->QueryInterface(__uuidof(IUnknown), nullptr)
                  == E_POINTER,
                "queries that fail");

  D3DDEVICE_CREATION_PARAMETERS parameters = {.AdapterOrdinal = 1U,
                                              .DeviceType     = D3DDEVTYPE_REF,
                                              .hFocusWindow   = nullptr,
                                              .BehaviorFlags  = 0U};
  checker.check(pDevice->GetCreationParameters(&parameters)
                  == D3D_OK
                  && parameters.AdapterOrdinal
                  == 0U
                  && parameters.DeviceType
                  == D3DDEVTYPE_HAL
                  && parameters.BehaviorFlags
                  == D3DCREATE_HARDWARE_VERTEXPROCESSING,
                "creation parameters");
  checker.check(pDevice->GetCreationParameters(nullptr) == D3DERR_INVALIDCALL,
                "creation parameters without an output");
}

/// @brief A vertex buffer of somebody else, who knows none of our interface IDs
class ForeignBuffer final : public ComObject<IDirect3DVertexBuffer9> {

  public:
    auto STDMETHODCALLTYPE QueryInterface(REFIID /*riid*/, void** ppvObject) -> HRESULT override {
      initReturnPtr(ppvObject);
      return E_NOINTERFACE;
    }

    auto STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** /*ppDevice*/) -> HRESULT override {
      return E_NOTIMPL;
    }

    auto STDMETHODCALLTYPE SetPrivateData(REFGUID /*refguid*/,
                                          const void* /*pData*/,
                                          DWORD /*SizeOfData*/,
                                          DWORD /*Flags*/) -> HRESULT override {
      return E_NOTIMPL;
    }

    auto STDMETHODCALLTYPE GetPrivateData(REFGUID /*refguid*/,
                                          void* /*pData*/,
                                          DWORD* /*pSizeOfData*/) -> HRESULT override {
      return E_NOTIMPL;
    }

    auto STDMETHODCALLTYPE FreePrivateData(REFGUID /*refguid*/) -> HRESULT override {
      return E_NOTIMPL;
    }

    auto STDMETHODCALLTYPE SetPriority(DWORD /*PriorityNew*/) -> DWORD override { return 0U; }
    auto STDMETHODCALLTYPE GetPriority() -> DWORD override { return 0U; }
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

/// @brief Objects are found from their interfaces, without a reference
void checkLookup(test::Checker& checker, const DeviceSetup& setup) {
  const Com<D3D9VertexBuffer> Buffer = setup.createBuffer<D3D9VertexBuffer>(kVertexDesc);
  const Com<ForeignBuffer>    Other  = makeCom<ForeignBuffer>();
  Com<IDirect3DVertexBuffer9> bound;
  UINT                        offset = 0U;
  UINT                        stride = 0U;

  checker.check(findObject<D3D9VertexBuffer>(Buffer.ptr()) == Buffer.ptr(), "our object");
  checker.check(countOf(Buffer.ptr()) == 1U, "without a reference");
  checker.check(findObject<D3D9IndexBuffer>(Buffer.ptr()) == nullptr, "of another class");
  checker.check(findObject<D3D9VertexBuffer>(nullptr) == nullptr, "no object");
  checker.check(findObject<D3D9VertexBuffer>(Other.ptr()) == nullptr, "somebody else's object");

  checker.check(setup->SetStreamSource(0U, Buffer.ptr(), 0U, 4U) == D3D_OK, "bind ours");
  checker.check(setup->SetStreamSource(0U, Other.ptr(), 0U, 4U)
                  == D3D_OK
                  && setup->GetStreamSource(0U, &bound, &offset, &stride)
                  == D3D_OK
                  && bound
                  == nullptr,
                "somebody else's is like none");
}

auto run() -> int {
  test::Checker checker;

  fake::install();
  fake::reset();

  for (const bool bExtended : {false, true}) {
    const DeviceSetup Setup(fake::createDevice({}), bExtended);

    checkDevice(checker, Setup);
    checkObject<D3D9VertexBuffer>(checker,
                                  Setup,
                                  kVertexDesc,
                                  __uuidof(IDirect3DVertexBuffer9),
                                  __uuidof(IDirect3DIndexBuffer9));
    checkObject<D3D9IndexBuffer>(checker,
                                 Setup,
                                 kIndexDesc,
                                 __uuidof(IDirect3DIndexBuffer9),
                                 __uuidof(IDirect3DVertexBuffer9));
    checkDescriptions(checker, Setup);
    checkPriority(checker, Setup);
    checkLookup(checker, Setup);

    checker.check(Setup->getLosableCounter() == 0U, "all buffers are gone");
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
