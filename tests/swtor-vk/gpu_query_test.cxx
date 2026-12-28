/// @file gpu_query_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks GPU queries: the types, the pools, and results and commands on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_cmd.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// @brief Whether objects of a type stay where they are created
template <typename T>
constexpr bool kIsPinned = !dakt::is_copy_constructible_v<T>
                           && !dakt::is_move_constructible_v<T>
                           && !dakt::is_copy_assignable_v<T>
                           && !dakt::is_move_assignable_v<T>;

static_assert(kIsPinned<SwvkGpuQuery>
              && kIsPinned<SwvkQuery>
              && kIsPinned<SwvkGpuQueryAllocator>
              && kIsPinned<SwvkGpuQueryPool>
              && kIsPinned<SwvkGpuQueryManager>);

static_assert(dakt::is_constructible_v<SwvkGpuQueryAllocator, SwvkDevice*, VkQueryType, uint32t>);
static_assert(dakt::is_constructible_v<SwvkGpuQueryPool, SwvkDevice*>);
static_assert(!dakt::is_convertible_v<SwvkDevice*, SwvkGpuQueryPool>);
static_assert(dakt::is_constructible_v<SwvkGpuQueryManager, SwvkGpuQueryPool&>);
static_assert(!dakt::is_convertible_v<SwvkGpuQueryPool&, SwvkGpuQueryManager>);

static_assert(dakt::is_same_v<decltype(dakt::declval<const SwvkQuery&>().type()), VkQueryType>);
static_assert(
  dakt::is_same_v<decltype(dakt::declval<const SwvkQuery&>().flags()), VkQueryControlFlags>);

// vkGetQueryPoolResults writes one 64-bit value per query into this
static_assert(sizeof(SwvkQueryData)
              == sizeof(uint64t)
              && dakt::is_standard_layout_v<SwvkQueryData>
              && dakt::is_trivially_copyable_v<SwvkQueryData>);

void checkStatus(test::Checker& checker) {
  checker.check(dakt::to_underlying(SwvkGpuQueryStatus::kInvalid)
                  == 0U
                  && dakt::to_underlying(SwvkGpuQueryStatus::kPending)
                  == 1U
                  && dakt::to_underlying(SwvkGpuQueryStatus::kAvailable)
                  == 2U
                  && dakt::to_underlying(SwvkGpuQueryStatus::kFailed)
                  == 3U,
                "query status values are upstream's");

  const SwvkQueryData Data;
  checker.check(Data.value == 0U, "query data starts out zero");
}

void checkGpuQuery(test::Checker& checker) {
  constexpr usize kCount = 16U;

  // An allocator creates the queries of a pool this way. They cannot be moved.
  const dakt::vector<SwvkGpuQuery> Queries(kCount);
  bool                             isNull = Queries.size() == kCount;

  for (const SwvkGpuQuery& query : Queries) {
    const auto [pool, index] = query.getQuery();
    isNull                   = isNull && pool == VK_NULL_HANDLE && index == 0U;
  }

  checker.check(isNull, "a new query has no pool");
}

namespace fake = test::fake::cmd;

using Lines    = dakt::vector<dakt::string>;

void checkAllocator(test::Checker& checker) {
  constexpr uint32t    kPoolSize = 4U;

  const Rc<SwvkDevice> Device    = fake::createDevice({});
  const auto&          pools     = fake::state().queryPools;
  const usize          Before    = pools.size();

  {
    SwvkGpuQueryAllocator allocator(Device.ptr(), VK_QUERY_TYPE_TIMESTAMP, kPoolSize);
    checker.check(pools.size() == Before, "a pool is created on demand");

    dakt::vector<Rc<SwvkGpuQuery>> queries;

    for (uint32t i = 0U; i < 2U * kPoolSize; i++) {
      queries.push_back(allocator.allocQuery());
      const auto [Pool, Index] = queries.back()->getQuery();
      checker.check(Index
                      == i
                      % kPoolSize
                      && pools.size()
                      == Before
                      + 1U
                      + (i / kPoolSize)
                      && &fake::fromHandle<fake::QueryPool>(Pool)
                      == pools.back().get(),
                    "queries are handed out in order, and then from a new pool");
    }

    checker.check(
      pools.back()->type == VK_QUERY_TYPE_TIMESTAMP && pools.back()->queries.size() == kPoolSize,
      "properties of a pool");

    // A query returns with its last reference
    const Rc<SwvkGpuQuery> Other  = queries[1U];
    const auto             Handle = queries[2U]->getQuery();
    const auto             Shared = Other->getQuery();
    queries[1U]                   = nullptr;
    queries[2U]                   = nullptr;
    queries[1U]                   = allocator.allocQuery();
    checker.check(queries[1U]->getQuery() == Handle && queries[1U]->getQuery() != Shared,
                  "a query is used again when nothing refers to it");

    fake::state().failures.createQueryPool = 1;
    checker.check(allocator.allocQuery() == nullptr, "a pool that cannot be created");
    queries[2U] = allocator.allocQuery();
    checker.check(queries[2U] != nullptr && pools.size() == Before + 3U, "the next one can be");
  }

  checker.check(
    dakt::ranges::all_of(pools, [](const auto& pool) -> bool { return pool->destroyCalls == 1; }),
    "every pool is destroyed");
}

void checkPool(test::Checker& checker) {
  constexpr usize        kOcclusionQueries = 16'384U;
  constexpr usize        kTimestampQueries = 1'024U;

  const Rc<SwvkDevice>   Device            = fake::createDevice({});
  SwvkGpuQueryPool       pool(Device.ptr());

  const Rc<SwvkGpuQuery> Occlusion = pool.allocQuery(VK_QUERY_TYPE_OCCLUSION);
  const auto&            pools     = fake::state().queryPools;
  checker.check(pools.back()->type
                  == VK_QUERY_TYPE_OCCLUSION
                  && pools.back()->queries.size()
                  == kOcclusionQueries,
                "occlusion queries");

  const Rc<SwvkGpuQuery> Timestamp = pool.allocQuery(VK_QUERY_TYPE_TIMESTAMP);
  checker.check(pools.back()->type
                  == VK_QUERY_TYPE_TIMESTAMP
                  && pools.back()->queries.size()
                  == kTimestampQueries,
                "timestamp queries");

  checker.check(pool.allocQuery(VK_QUERY_TYPE_PIPELINE_STATISTICS) == nullptr,
                "other queries are not supported");
}

/// @brief A device, a command list and everything that queries need
class Setup {

  public:
    Setup()
        : m_device(fake::createDevice({}))
        , m_pool(m_device.ptr())
        , m_manager(m_pool)
        , m_list(makeRc<SwvkCommandList>(m_device.ptr())) {
      m_list->init();
    }

    [[nodiscard]] auto manager() noexcept -> SwvkGpuQueryManager& { return m_manager; }

    [[nodiscard]] auto pool() noexcept -> SwvkGpuQueryPool& { return m_pool; }

    [[nodiscard]] auto list() const noexcept -> const Rc<SwvkCommandList>& { return m_list; }

    [[nodiscard]] auto makeQuery(VkQueryType type, VkQueryControlFlags flags = 0U) const
      -> Rc<SwvkQuery> {
      return makeRc<SwvkQuery>(m_device, type, flags);
    }

    /// @returns The commands since the last call
    [[nodiscard]] static auto takeCommands() -> Lines {
      return dakt::exchange(fake::state().pools.front()->buffers.front()->commands, {});
    }

  private:
    Rc<SwvkDevice>      m_device;
    SwvkGpuQueryPool    m_pool;
    SwvkGpuQueryManager m_manager;
    Rc<SwvkCommandList> m_list;
};

/// @returns The result that query number @p index of the occlusion pool gets
auto occlusionResult(usize index) -> fake::QueryResult& {
  return fake::state().queryPools.front()->queries[index];
}

/// The commands for occlusion queries that overlap, inside and outside of render passes
void checkManager(test::Checker& checker) {
  Setup       setup;
  auto&       manager = setup.manager();
  const auto& list    = setup.list();

  const auto  Precise = setup.makeQuery(VK_QUERY_TYPE_OCCLUSION, VK_QUERY_CONTROL_PRECISE_BIT);
  const auto  Coarse  = setup.makeQuery(VK_QUERY_TYPE_OCCLUSION);
  checker.check(
    Precise->type() == VK_QUERY_TYPE_OCCLUSION && Precise->flags() == VK_QUERY_CONTROL_PRECISE_BIT,
    "properties of a query");

  const auto Begin = [](uint32t index, uint32t flags) -> dakt::string {
    auto* const pPool = fake::detail::toHandle<VkQueryPool>(*fake::state().queryPools.front());
    return dakt::format("BeginQuery({}, {}, {})", fake::name(pPool), index, flags);
  };

  const auto End = [](uint32t index) -> dakt::string {
    auto* const pPool = fake::detail::toHandle<VkQueryPool>(*fake::state().queryPools.front());
    return dakt::format("EndQuery({}, {})", fake::name(pPool), index);
  };

  // Queries are not active outside of render passes
  manager.enableQuery(list, Coarse);
  checker.check(Setup::takeCommands().empty(), "nothing begins outside of a render pass");
  manager.beginQueries(list);
  checker.check(Setup::takeCommands() == Lines{Begin(0U, 0U)}, "queries begin with a render pass");
  manager.enableQuery(list, Precise);
  checker.check(Setup::takeCommands() == Lines{End(0U), Begin(1U, 1U)},
                "another query shares a new Vulkan query, which has to be precise");
  manager.endQueries(list);
  checker.check(Setup::takeCommands() == Lines{End(1U)}, "queries end with a render pass");
  manager.beginQueries(list);
  manager.disableQuery(list, Precise);
  checker.check(Setup::takeCommands() == Lines{Begin(2U, 1U), End(2U), Begin(3U, 0U)},
                "the remaining query goes on");
  manager.disableQuery(list, Coarse);
  manager.disableQuery(list, Coarse);
  checker.check(Setup::takeCommands() == Lines{End(3U)}, "the last query ends");
  manager.endQueries(list);
  checker.check(Setup::takeCommands().empty(), "nothing is active anymore");
  checker.check(fake::state().hostResets == dakt::vector<uint32t>{0U, 1U, 2U, 3U},
                "queries are reset before they begin");

  // The first query got 0 and 1 to 3, the second one 1 and 2
  SwvkQueryData data;

  for (uint32t i = 0U; i < 4U; i++) {
    occlusionResult(i) = {.status = VK_SUCCESS, .value = uint64t{1U} << i};
  }

  checker.check(Precise->getData(data) == SwvkGpuQueryStatus::kAvailable && data.value == 2U + 4U,
                "results of a query that was enabled later");
  checker.check(Coarse->getData(data)
                  == SwvkGpuQueryStatus::kAvailable
                  && data.value
                  == 1U
                  + 2U
                  + 4U
                  + (1U << 3U),
                "results of all render passes are added up");
  checker.check(Coarse->getData(data)
                  == SwvkGpuQueryStatus::kAvailable
                  && data.value
                  == 1U
                  + 2U
                  + 4U
                  + (1U << 3U),
                "results stay");

  Coarse->begin();
  checker.check(Coarse->getData(data) == SwvkGpuQueryStatus::kInvalid && data.value == 0U,
                "a query that has begun has no result");
}

void checkStates(test::Checker& checker) {
  Setup         setup;
  auto&         manager = setup.manager();
  const auto&   list    = setup.list();

  const auto    Precise = setup.makeQuery(VK_QUERY_TYPE_OCCLUSION, VK_QUERY_CONTROL_PRECISE_BIT);
  const auto    Coarse  = setup.makeQuery(VK_QUERY_TYPE_OCCLUSION);
  SwvkQueryData data;

  checker.check(Coarse->getData(data) == SwvkGpuQueryStatus::kInvalid, "a query that was not used");

  manager.enableQuery(list, Precise);
  manager.enableQuery(list, Coarse);
  manager.beginQueries(list);
  manager.endQueries(list);
  manager.beginQueries(list);
  manager.endQueries(list);
  checker.check(Coarse->getData(data) == SwvkGpuQueryStatus::kInvalid,
                "a query that has not ended");
  manager.disableQuery(list, Precise);
  manager.disableQuery(list, Coarse);

  checker.check(Coarse->getData(data) == SwvkGpuQueryStatus::kPending && data.value == 0U,
                "the GPU is not there yet");

  occlusionResult(0U) = {.status = VK_SUCCESS, .value = 3U};
  checker.check(Precise->getData(data) == SwvkGpuQueryStatus::kPending && data.value == 0U,
                "a precise query needs all results");
  checker.check(Coarse->getData(data) == SwvkGpuQueryStatus::kAvailable && data.value == 3U,
                "any visible sample is enough otherwise");

  occlusionResult(1U) = {.status = VK_ERROR_DEVICE_LOST, .value = 0U};
  checker.check(Precise->getData(data) == SwvkGpuQueryStatus::kFailed && data.value == 0U,
                "a query that failed");

  occlusionResult(1U) = {.status = VK_SUCCESS, .value = 4U};
  checker.check(Precise->getData(data) == SwvkGpuQueryStatus::kAvailable && data.value == 3U + 4U,
                "all results are there");

  // No visible samples do not count as a result until everything is done
  const auto Hidden = setup.makeQuery(VK_QUERY_TYPE_OCCLUSION);
  manager.enableQuery(list, Hidden);
  manager.beginQueries(list);
  manager.endQueries(list);
  manager.beginQueries(list);
  manager.endQueries(list);
  manager.disableQuery(list, Hidden);
  occlusionResult(2U) = {.status = VK_SUCCESS, .value = 0U};
  checker.check(Hidden->getData(data) == SwvkGpuQueryStatus::kPending, "nothing visible so far");

  // A query without any render pass is done right away
  const auto Empty = setup.makeQuery(VK_QUERY_TYPE_OCCLUSION);
  manager.enableQuery(list, Empty);
  manager.disableQuery(list, Empty);
  checker.check(Empty->getData(data) == SwvkGpuQueryStatus::kAvailable && data.value == 0U,
                "a query without any draws");
}

/// A long query does not keep every Vulkan query that it used
void checkRecycling(test::Checker& checker) {
  constexpr uint32t kPasses = 100U;

  Setup             setup;
  auto&             manager = setup.manager();
  const auto&       list    = setup.list();
  const auto        Long    = setup.makeQuery(VK_QUERY_TYPE_OCCLUSION);

  manager.enableQuery(list, Long);

  for (uint32t i = 0U; i < kPasses; i++) {
    manager.beginQueries(list);
    manager.endQueries(list);

    // The GPU keeps up, and the list with the render pass is done
    for (fake::QueryResult& query : fake::state().queryPools.front()->queries) {
      query = {.status = VK_SUCCESS, .value = 1U};
    }

    list->notifyObjects();
  }

  manager.disableQuery(list, Long);

  SwvkQueryData data;
  checker.check(Long->getData(data) == SwvkGpuQueryStatus::kAvailable && data.value == kPasses,
                "no result gets lost");

  const auto& resets         = fake::state().hostResets;
  // Eight are kept until their results are looked at
  constexpr uint32t kMaxUsed = 16U;
  checker.check(resets.size() == kPasses && dakt::ranges::max(resets) < kMaxUsed,
                "Vulkan queries are used again");
}

void checkTimestamps(test::Checker& checker) {
  constexpr uint64t kTime = 0x1234'5678'9ABCULL;

  Setup             setup;
  auto&             manager = setup.manager();
  const auto&       list    = setup.list();
  const auto        Query   = setup.makeQuery(VK_QUERY_TYPE_TIMESTAMP);
  SwvkQueryData     data;

  manager.writeTimestamp(list, Query);

  fake::QueryPool& pool   = *fake::state().queryPools.back();
  const auto       Handle = fake::name(fake::detail::toHandle<VkQueryPool>(pool));
  checker.check(Setup::takeCommands()
                  == Lines{dakt::format("WriteTimestamp2(65536, {}, 0)", Handle)}
                  && fake::state().hostResets
                  == dakt::vector<uint32t>{0U},
                "a timestamp is written after all commands");
  checker.check(Query->getData(data) == SwvkGpuQueryStatus::kPending, "the time is not known yet");

  pool.queries[0U] = {.status = VK_SUCCESS, .value = kTime};
  checker.check(Query->getData(data) == SwvkGpuQueryStatus::kAvailable && data.value == kTime,
                "the time");

  // A second time replaces the first one, and its Vulkan query is another one: the list still
  // has the first
  manager.writeTimestamp(list, Query);
  pool.queries[1U] = {.status = VK_SUCCESS, .value = 1U};
  checker.check(Query->getData(data) == SwvkGpuQueryStatus::kAvailable && data.value == 1U,
                "another time");
}

/// Without a query pool there are no commands and no crash, and queries finish
void checkPoolFailures(test::Checker& checker) {
  Setup         setup;
  auto&         manager   = setup.manager();
  const auto&   list      = setup.list();
  const auto    Occlusion = setup.makeQuery(VK_QUERY_TYPE_OCCLUSION);
  const auto    Timestamp = setup.makeQuery(VK_QUERY_TYPE_TIMESTAMP);
  SwvkQueryData data;

  fake::state().failures.createQueryPool = 2;
  manager.enableQuery(list, Occlusion);
  manager.beginQueries(list);
  manager.endQueries(list);
  manager.disableQuery(list, Occlusion);
  manager.writeTimestamp(list, Timestamp);

  checker.check(Setup::takeCommands().empty() && fake::state().queryPools.empty(),
                "no commands without a pool");
  checker.check(Occlusion->getData(data)
                  == SwvkGpuQueryStatus::kAvailable
                  && data.value
                  == 0U
                  && Timestamp->getData(data)
                  == SwvkGpuQueryStatus::kAvailable
                  && data.value
                  == 0U,
                "nobody waits forever");
}

auto run() -> int {
  test::Checker checker;

  checkStatus(checker);
  checkGpuQuery(checker);

  fake::install();

  for (const auto& check : {checkAllocator,
                            checkPool,
                            checkManager,
                            checkStates,
                            checkRecycling,
                            checkTimestamps,
                            checkPoolFailures}) {
    fake::reset();
    check(checker);
    checker.check(fake::isClean(), "nothing is left behind");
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
