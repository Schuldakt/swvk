/// @file com_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the COM helpers against the DXVK reference counting and private data rules
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <sstream>
#include <string_view>
#include <utility>

#include <com/guid.hxx>
#include <com/include.hxx>
#include <com/object.hxx>
#include <com/pointer.hxx>
#include <com/private_data.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// @brief COM object that reports its destruction
template <template <typename> class Object> class Counted final : public Object<IUnknown> {
  public:
    explicit Counted(int& destroyed) noexcept
        : m_destroyed(&destroyed) {}

    Counted(const Counted&)                    = delete;
    Counted(Counted&&)                         = delete;
    auto operator=(const Counted&) -> Counted& = delete;
    auto operator=(Counted&&) -> Counted&      = delete;
    ~Counted() override { ++*m_destroyed; }

    auto STDMETHODCALLTYPE QueryInterface(REFIID /*riid*/, void** ppvObject) -> HRESULT override {
      initReturnPtr(ppvObject);
      return E_NOINTERFACE;
    }

    [[nodiscard]] auto publicRefCount() const noexcept -> uint32t { return this->refCount(); }

  private:
    int* m_destroyed;
};

using Plain   = Counted<ComObject>;
using Clamped = Counted<ComObjectClamp>;

void checkComObject(test::Checker& checker) {
  int destroyed = 0;

  // The private pointer keeps the object alive while the public count is exercised from zero
  Com<Plain, false> holder(new Plain(destroyed));
  Plain*            pObject = holder.ptr();

  checker.check(pObject->publicRefCount() == 0U && pObject->privateRefCount() == 1U,
                "private pointer holds a private reference");
  checker.check(pObject->AddRef() == 1U && pObject->privateRefCount() == 2U,
                "first public reference takes a private one");
  checker.check(pObject->AddRef() == 2U && pObject->privateRefCount() == 2U,
                "further public references do not");
  checker.check(pObject->Release() == 1U && pObject->Release() == 0U, "Release counts down");
  checker.check(destroyed == 0 && pObject->hasLiveReferences() && pObject->publicRefCount() == 0U,
                "a private reference keeps the object alive");

  holder = nullptr;
  checker.check(destroyed == 1, "last private reference destroys");

  void* pOut = &destroyed;
  initReturnPtr(&pOut);
  checker.check(pOut == nullptr, "initReturnPtr clears");
  initReturnPtr<void>(nullptr);
}

void checkClamp(test::Checker& checker) {
  int                 destroyed = 0;

  Com<Clamped, false> holder(new Clamped(destroyed));
  Clamped*            pObject = holder.ptr();

  checker.check(pObject->Release() == 0U && pObject->publicRefCount() == 0U,
                "Release at zero stays at zero");
  checker.check(pObject->AddRef() == 1U && pObject->Release() == 0U, "normal release");
  checker.check(destroyed == 0, "private reference still holds");

  holder = nullptr;
  checker.check(destroyed == 1, "destroyed once");
}

void checkComPointer(test::Checker& checker) {
  int destroyed = 0;

  {
    const Com<Plain> Null = nullptr;
    checker.check(Null == nullptr && !Null, "null pointer");

    Com<Plain> a = makeCom<Plain>(destroyed);
    checker.check(a->publicRefCount() == 1U && a != nullptr, "constructor takes a reference");

    Com<Plain> b = a;
    checker.check(a->publicRefCount() == 2U && a == b, "copy takes a reference");

    Com<Plain>& bRef = b;
    b                = bRef;
    b                = a.ptr();
    checker.check(a->publicRefCount() == 2U, "self-assignment keeps the count");

    Com<Plain> c = dakt::move(b);
    checker.check(a->publicRefCount() == 2U && c == a, "move transfers the reference");

    const Com<Plain, false> Private = a.prvRef();
    checker.check(a->publicRefCount() == 2U && a->privateRefCount() == 2U && Private == a,
                  "private pointer takes a private reference");

    Plain* pRaw = a.ref();
    checker.check(a->publicRefCount() == 3U && pRaw == a.ptr(), "ref adds a public reference");

    {
      // Hands the reference to a pointer the way a COM function with a T** parameter does
      Com<Plain> adopted;
      *&adopted = pRaw;
    }

    checker.check(a->publicRefCount() == 2U, "a pointer filled through its address releases");

    c = nullptr;
    a = nullptr;
    checker.check(destroyed == 0 && Private->publicRefCount() == 0U,
                  "private pointer outlives the public ones");

    const Com<Plain> Public = Private.pubRef();
    checker.check(Public->publicRefCount() == 1U, "pubRef takes a public reference");
  }
  checker.check(destroyed == 1, "destroyed when every pointer is gone");

  {
    // The address-of operator hands out the slot a COM function fills in
    Com<Plain> out;
    Plain**    ppSlot = &out;
    *ppSlot           = makeCom<Plain>(destroyed).ref();
    checker.check(out->publicRefCount() == 1U, "out-parameter slot");
  }
  checker.check(destroyed == 2, "object from the slot is released");
}

void checkGuid(test::Checker& checker) {
  constexpr GUID kGuid = {
   .Data1 = 0x0123ABCDU,
   .Data2 = 0x4567U,
   .Data3 = 0x89EFU,
   .Data4 = {0x01U, 0x23U, 0x45U, 0x67U, 0x89U, 0xABU, 0xCDU, 0xEFU},
  };

  dakt::ostringstream stream;
  stream << kGuid << ' ' << __uuidof(IUnknown);
  checker.check(stream.str()
                  == "0123abcd-4567-89ef-0123-456789abcdef 00000000-0000-0000-c000-000000000046",
                "GUID formatting");

  // The test logger logs warnings, so a pair is reported exactly once
  checker.check(logQueryInterfaceError(kGuid, __uuidof(IUnknown)), "first query is logged");
  checker.check(!logQueryInterfaceError(kGuid, __uuidof(IUnknown)), "repeated query is not");
  checker.check(logQueryInterfaceError(__uuidof(IUnknown), kGuid), "the pair is ordered");
}

void checkPrivateData(test::Checker& checker) {
  constexpr GUID kDataGuid  = {.Data1 = 1U, .Data2 = 2U, .Data3 = 3U, .Data4 = {}};
  constexpr GUID kIfaceGuid = {.Data1 = 4U, .Data2 = 2U, .Data3 = 3U, .Data4 = {}};
  constexpr GUID kOtherGuid = {.Data1 = 5U, .Data2 = 2U, .Data3 = 3U, .Data4 = {}};

  constexpr auto kPayload   = dakt::to_array<uint8t>({0x10U, 0x20U, 0x30U, 0x40U, 0x50U});
  constexpr auto kSecond    = dakt::to_array<uint8t>({0x99U, 0x88U});
  constexpr UINT kSize      = static_cast<UINT>(kPayload.size());

  int            destroyed  = 0;
  ComPrivateData storage;
  UINT           size = 0U;

  checker.check(storage.getData(kDataGuid, nullptr, nullptr) == E_INVALIDARG, "size is required");
  checker.check(storage.getData(kDataGuid, &size, nullptr) == DXGI_ERROR_NOT_FOUND && size == 0U,
                "missing entry");

  checker.check(storage.setData(kDataGuid, kSize, kPayload.data()) == S_OK, "setData");
  checker.check(storage.getData(kDataGuid, &size, nullptr) == S_OK && size == kSize, "query size");

  dakt::array<uint8t, kPayload.size()> buffer{};
  size = kSize - 1U;
  checker.check(storage.getData(kDataGuid, &size, buffer.data())
                  == DXGI_ERROR_MORE_DATA
                  && size
                  == kSize
                  && buffer
                  == dakt::array<uint8t, kPayload.size()>{},
                "buffer too small");

  size = kSize;
  checker.check(storage.getData(kDataGuid, &size, buffer.data()) == S_OK && buffer == kPayload,
                "read back");

  checker.check(storage.setData(kDataGuid, static_cast<UINT>(kSecond.size()), kSecond.data())
                  == S_OK
                  && storage.getData(kDataGuid, &size, nullptr)
                  == S_OK
                  && size
                  == kSecond.size(),
                "setData replaces an entry");

  {
    const Com<Plain> Object = makeCom<Plain>(destroyed);
    checker.check(
      storage.setInterface(kIfaceGuid, Object.ptr()) == S_OK && Object->publicRefCount() == 2U,
      "setInterface takes a reference");

    IUnknown* pRead = nullptr;
    size            = sizeof(IUnknown*);
    checker.check(storage.getData(kIfaceGuid, &size, static_cast<void*>(&pRead))
                    == S_OK
                    && pRead
                    == Object.ptr()
                    && size
                    == sizeof(IUnknown*)
                    && Object->publicRefCount()
                    == 3U,
                  "reading an interface adds a reference");
    pRead->Release();
  }
  checker.check(destroyed == 0, "storage keeps the interface alive");

  checker.check(storage.setData(kOtherGuid, 0U, nullptr) == S_FALSE, "removing a missing entry");
  checker.check(storage.setData(kIfaceGuid, 0U, nullptr) == S_OK && destroyed == 1,
                "removing an entry releases the interface");
  checker.check(storage.setData(kDataGuid, 0U, nullptr)
                  == S_OK
                  && storage.getData(kDataGuid, &size, nullptr)
                  == DXGI_ERROR_NOT_FOUND,
                "removing a data entry");
}

auto run() -> int {
  test::Checker checker;

  checkComObject(checker);
  checkClamp(checker);
  checkComPointer(checker);
  checkGuid(checker);
  checkPrivateData(checker);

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
