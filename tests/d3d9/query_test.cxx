/// @file query_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Takes Direct3D 9 queries through their lives on the fake driver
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
#include <d3d9/device.hxx>
#include <d3d9/device_setup.hxx>
#include <d3d9/include.hxx>
#include <d3d9/query.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <support/fake_vulkan_sync.hxx>
#include <swtor-vk/cs.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/instance.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace fake = test::fake::cmd;

using test::DeviceSetup;

/// In every output before a call, to notice what is written
constexpr uint64t kGuard = 0xABAB'ABAB'ABAB'ABABULL;

/// @brief Creates a device of the backend with frontend options
auto createDevice(const char* config) -> Rc<SwvkDevice> {
  // Describes the physical device, which the second instance finds as well
  const Rc<SwvkDevice> First = fake::createDevice({});
  ::SetEnvironmentVariableA("SWVK_CONFIG", config);

  const auto Instance =
    makeRc<SwvkInstance>(SwvkInstanceFlag::kClientApiIsD3D9, &fake::getInstanceProcAddr);
  return Instance->enumAdapters(0U)->createDevice();
}

/// @brief What @c GetData returned
struct Reading {
    HRESULT result = E_FAIL;
    uint64t value  = kGuard;

    /// @returns Whether there is a result with this value in the lowest four bytes, and nothing
    ///          behind it
    [[nodiscard]] auto isDword(DWORD expected) const noexcept -> bool {
      const auto Words = dakt::bit_cast<dakt::array<uint32t, 2>>(value);
      return result == D3D_OK && Words[0] == expected && Words[1] == static_cast<uint32t>(kGuard);
    }
};

auto read(const Com<IDirect3DQuery9>& query, DWORD flags) -> Reading {
  Reading reading;
  reading.result = query->GetData(&reading.value, query->GetDataSize(), flags);
  return reading;
}

auto create(const DeviceSetup& setup, D3DQUERYTYPE type) -> Com<IDirect3DQuery9> {
  Com<IDirect3DQuery9> query;
  return setup->CreateQuery(type, &query) == D3D_OK ? query : nullptr;
}

/// @brief Runs everything that was submitted
void waitForSubmissions(const DeviceSetup& setup) {
  setup->synchronizeCsThread(SwvkCsThread::kSynchronizeAll);
  setup->getSwvkDevice()->waitForIdle();
}

/// @returns Number of submissions so far
auto countSubmissions(const DeviceSetup& setup) -> usize {
  waitForSubmissions(setup);
  return fake::state().submissions.size();
}

/// @brief Gives all queries a result
/// @param step Difference between the results of two queries that follow each other
void finishQueries(uint64t value, int64t step) {
  for (const auto& pool : fake::state().queryPools) {
    uint64t current = value;

    for (fake::QueryResult& result : pool->queries) {
      result   = {.status = VK_SUCCESS, .value = current};
      current += static_cast<uint64t>(step);
    }
  }
}

void setEvents(VkResult status) {
  for (const auto& event : test::fake::sync::state().events) {
    event->status = status;
  }
}

void checkSupport(test::Checker& checker, const DeviceSetup& setup, bool nvidia) {
  constexpr uint32t kFirst = D3DQUERYTYPE_VCACHE;
  constexpr uint32t kLast  = D3DQUERYTYPE_MEMORYPRESSURE;

  for (uint32t i = kFirst; i <= kLast; i++) {
    const auto Type  = dakt::bit_cast<D3DQUERYTYPE>(i);
    DWORD      size  = 0U;
    bool       known = true;

    switch (Type) {
      case D3DQUERYTYPE_VCACHE:
        size  = sizeof(D3DDEVINFO_VCACHE);
        known = nvidia;
        break;
      case D3DQUERYTYPE_EVENT:
      case D3DQUERYTYPE_TIMESTAMPDISJOINT: size = sizeof(BOOL); break;
      case D3DQUERYTYPE_OCCLUSION        : size = sizeof(DWORD); break;
      case D3DQUERYTYPE_TIMESTAMP        :
      case D3DQUERYTYPE_TIMESTAMPFREQ    : size = sizeof(UINT64); break;
      default                            : known = false; break;
    }

    const HRESULT Expected = known ? D3D_OK : D3DERR_NOTAVAILABLE;
    checker.check(setup->CreateQuery(Type, nullptr) == Expected, "ask whether a type is there");

    const Com<IDirect3DQuery9> Query = create(setup, Type);
    checker.check((Query != nullptr) == known, "create");

    if (Query != nullptr) {
      checker.check(Query->GetType() == Type && Query->GetDataSize() == size, "type and size");
    }
  }
}

/// @brief What the game does in every frame, and nothing else with queries
void checkFrequency(test::Checker& checker, const DeviceSetup& setup) {
  constexpr uint32t kFrames               = 100U;
  constexpr float   kNanosecondsPerSecond = 1'000'000'000.0F;

  const float fPeriod = setup->getSwvkDevice()->properties().core.properties.limits.timestampPeriod;
  const auto  Expected = static_cast<uint64t>(kNanosecondsPerSecond / fPeriod);
  const usize Before   = countSubmissions(setup);

  for (uint32t frame = 0U; frame < kFrames; frame++) {
    const Com<IDirect3DQuery9> Query = create(setup, D3DQUERYTYPE_TIMESTAMPFREQ);
    const Reading              First = read(Query, D3DGETDATA_FLUSH);
    checker.check(First.result == D3D_OK && First.value == Expected, "there at once");
    const Reading Second = read(Query, 0U);
    checker.check(Second.result == D3D_OK && Second.value == Expected, "and again");
  }

  checker.check(countSubmissions(setup) == Before, "it never submits anything");

  const Com<IDirect3DQuery9> Query = create(setup, D3DQUERYTYPE_TIMESTAMPFREQ);
  checker.check(Query->Issue(D3DISSUE_BEGIN) == D3D_OK && Query->Issue(D3DISSUE_END) == D3D_OK,
                "issuing it does nothing");
  checker.check(read(Query, 0U).value == Expected, "the same result");
}

void checkVertexCache(test::Checker& checker, const DeviceSetup& setup) {
  constexpr WORD             kCacheSize = 16U;

  const Com<IDirect3DQuery9> Query      = create(setup, D3DQUERYTYPE_VCACHE);
  D3DDEVINFO_VCACHE          info       = {};
  checker.check(Query->GetData(&info, sizeof(info), 0U)
                  == D3D_OK
                  && info.Pattern
                  == MAKEFOURCC('C', 'A', 'C', 'H')
                  && info.CacheSize
                  == kCacheSize,
                "vertex cache");
}

void checkEvent(test::Checker& checker, const DeviceSetup& setup) {
  const Com<IDirect3DQuery9> Query = create(setup, D3DQUERYTYPE_EVENT);

  // The end alone submits something as well, if there is enough of it
  setup->flush();
  checker.check(Query->Issue(D3DISSUE_END) == D3D_OK, "issue");
  const usize Before = countSubmissions(setup);
  checker.check(read(Query, 0U).result == S_FALSE, "not there yet");
  checker.check(countSubmissions(setup) == Before, "nothing is submitted without a flush");
  checker.check(read(Query, D3DGETDATA_FLUSH).result == S_FALSE, "not there yet");
  checker.check(countSubmissions(setup) == Before + 1U, "but with one");

  setEvents(VK_EVENT_SET);
  checker.check(Query->GetData(nullptr, 0U, 0U) == D3D_OK, "the application only asks");
  setEvents(VK_EVENT_RESET);

  // Once it was there, it stays
  const Reading Cached = read(Query, 0U);
  checker.check(Cached.result == D3D_OK && (Cached.value & 1U) == 1U, "still there");

  Query->Issue(D3DISSUE_END);
  waitForSubmissions(setup);
  checker.check(read(Query, 0U).result == S_FALSE, "issued again");
  setEvents(VK_EVENT_SET);
  checker.check(read(Query, 0U).isDword(TRUE), "signaled");
  setEvents(VK_EVENT_RESET);
}

/// @brief Without draws in between the backend needs no query of Vulkan. query_real_test draws.
void checkOcclusion(test::Checker& checker, const DeviceSetup& setup) {
  const Com<IDirect3DQuery9> Query = create(setup, D3DQUERYTYPE_OCCLUSION);

  checker.check(Query->Issue(D3DISSUE_BEGIN) == D3D_OK, "begin");
  checker.check(read(Query, D3DGETDATA_FLUSH).result == S_FALSE, "it has not ended");
  checker.check(Query->Issue(D3DISSUE_BEGIN) == D3D_OK, "begin again");
  waitForSubmissions(setup);
  checker.check(read(Query, D3DGETDATA_FLUSH).result == S_FALSE, "the first one does not count");
  checker.check(Query->Issue(D3DISSUE_END) == D3D_OK, "end");
  waitForSubmissions(setup);
  checker.check(read(Query, 0U).isDword(0U), "nothing was drawn");

  // Without an issue at all
  const Com<IDirect3DQuery9> Forgotten = create(setup, D3DQUERYTYPE_OCCLUSION);
  read(Forgotten, 0U);
  waitForSubmissions(setup);
  checker.check(read(Forgotten, 0U).isDword(0U), "it was issued by the first call");
}

void checkTimestamps(test::Checker& checker, const DeviceSetup& setup) {
  constexpr uint64t          kTime = 0x12'3456'789AULL;

  const Com<IDirect3DQuery9> Time  = create(setup, D3DQUERYTYPE_TIMESTAMP);
  Time->Issue(D3DISSUE_END);
  setup->flush();
  waitForSubmissions(setup);

  for (const auto& pool : fake::state().queryPools) {
    dakt::ranges::fill(pool->queries, fake::QueryResult());
  }

  checker.check(read(Time, 0U).result == S_FALSE, "the GPU is not done");
  checker.check(Time->GetData(nullptr, sizeof(UINT64), 0U) == D3DERR_INVALIDCALL, "no output");

  finishQueries(kTime, 0);
  checker.check(Time->GetData(nullptr, 0U, 0U) == D3D_OK, "the application only asks");
  const Reading Result = read(Time, 0U);
  checker.check(Result.result == D3D_OK && Result.value == kTime, "all 64 bits");

  // The stored result does not need the backend
  finishQueries(0U, 0);
  checker.check(read(Time, 0U).value == kTime, "cached");

  constexpr uint64t kLowest = 0xFFU;
  constexpr usize   kLarge  = 8U;
  uint64t           partial = kGuard;
  checker.check(Time->GetData(&partial, 1U, 0U)
                  == D3D_OK
                  && partial
                  == ((kGuard & ~kLowest) | (kTime & kLowest)),
                "a part of the result");
  dakt::array<uint64t, kLarge> large = {};
  large.fill(kGuard);
  checker.check(Time->GetData(large.data(), sizeof(large), 0U) == D3D_OK && large.back() == kGuard,
                "never more than there is");

  // Only one of the two orders is disjoint
  uint32t disjoint = 0U;

  for (const int64t Step : {int64t{1}, int64t{-1}, int64t{0}}) {
    const Com<IDirect3DQuery9> Query = create(setup, D3DQUERYTYPE_TIMESTAMPDISJOINT);
    Query->Issue(D3DISSUE_BEGIN);
    Query->Issue(D3DISSUE_END);
    setup->flush();
    waitForSubmissions(setup);
    finishQueries(kTime, Step);

    const Reading Current = read(Query, 0U);
    checker.check(Current.isDword(FALSE) || (Step != 0 && Current.isDword(TRUE)), "a boolean");
    disjoint += Current.isDword(TRUE) ? 1U : 0U;
  }

  checker.check(disjoint == 1U, "time went backwards");
}

/// @brief Waits for the same query again and again
void checkStalling(test::Checker& checker, const DeviceSetup& setup) {
  constexpr uint32t    kRounds = 16U;

  Com<IDirect3DQuery9> query   = create(setup, D3DQUERYTYPE_EVENT);
  auto*                pQuery  = dynamic_cast<D3D9Query*>(query.ptr());
  if (pQuery == nullptr) {
    checker.check(false, "a query of the device");
    return;
  }

  checker.check(pQuery->isEvent(), "an event");

  for (uint32t round = 0U; round < kRounds; round++) {
    checker.check(!pQuery->isStalling(), "not often enough yet");
    query->Issue(D3DISSUE_END);
    waitForSubmissions(setup);
    read(query, D3DGETDATA_FLUSH);
  }

  checker.check(pQuery->isStalling(), "waited for it in every round");

  const usize Before = countSubmissions(setup);
  query->Issue(D3DISSUE_END);
  checker.check(countSubmissions(setup) == Before + 1U, "the end is submitted right away");
}

void checkObject(test::Checker& checker, const DeviceSetup& setup) {
  const Com<IDirect3DQuery9> Query   = create(setup, D3DQUERYTYPE_EVENT);
  void*                      pResult = nullptr;

  checker.check(
    Query->QueryInterface(__uuidof(IDirect3DQuery9), &pResult) == S_OK && pResult == Query.ptr(),
    "query");

  Com<IDirect3DQuery9> reference;
  *&reference = static_cast<IDirect3DQuery9*>(pResult);

  checker.check(Query->QueryInterface(__uuidof(IDirect3DStateBlock9), &pResult)
                  == E_NOINTERFACE
                  && pResult
                  == nullptr
                  && Query->QueryInterface(__uuidof(IUnknown), nullptr)
                  == E_POINTER,
                "other interfaces");
}

auto run() -> int {
  test::Checker checker;

  fake::install();
  fake::reset();

  for (const bool bNvidia : {false, true}) {
    const DeviceSetup Setup(
      createDevice(bNvidia ? "d3d9.customVendorId = 10de" : "d3d9.customVendorId = 1002"));

    checkSupport(checker, Setup, bNvidia);
    checkFrequency(checker, Setup);
    checkEvent(checker, Setup);
    checkOcclusion(checker, Setup);
    checkTimestamps(checker, Setup);
    checkStalling(checker, Setup);
    checkObject(checker, Setup);

    if (bNvidia) {
      checkVertexCache(checker, Setup);
    }
  }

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
