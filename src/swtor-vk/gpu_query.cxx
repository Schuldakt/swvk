/// @file gpu_query.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Occlusion and timestamp queries, and the pools that recycle them
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <mutex>
#include <utility>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/names.hxx> // IWYU pragma: keep (stream operator for the error messages)
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Number of queries in each Vulkan query pool
constexpr uint32t kOcclusionPoolSize = 16'384U;
constexpr uint32t kTimestampPoolSize = 1'024U;

} // namespace

void SwvkGpuQuery::free() {
  m_allocator->freeQuery(this);
}

SwvkQuery::SwvkQuery(Rc<SwvkDevice> device, VkQueryType type, VkQueryControlFlags flags)
    : m_device(dakt::move(device))
    , m_type(type)
    , m_flags(flags) {
}

SwvkQuery::~SwvkQuery() = default;

auto SwvkQuery::getData(SwvkQueryData& queryData) -> SwvkGpuQueryStatus {
  queryData = SwvkQueryData();

  // Callers must ensure that no begin call is pending when calling this. Given that, once the query
  // is ended, we know that no other thread will access query state.
  const dakt::scoped_lock Lock(m_mutex);

  if (!m_ended) {
    return SwvkGpuQueryStatus::kInvalid;
  }

  // Accumulate query data from all available queries
  SwvkGpuQueryStatus status = accumulateQueryDataLocked();

  // Treat non-precise occlusion queries as available if we already know the result will be non-zero
  if (status
      == SwvkGpuQueryStatus::kPending
      && m_type
      == VK_QUERY_TYPE_OCCLUSION
      && (m_flags & VK_QUERY_CONTROL_PRECISE_BIT)
      == 0U
      && m_query_data.value
      != 0U) {
    status = SwvkGpuQueryStatus::kAvailable;
  }

  // Write back accumulated query data if the result is useful
  if (status == SwvkGpuQueryStatus::kAvailable) {
    queryData = m_query_data;
  }

  return status;
}

void SwvkQuery::begin() {
  const dakt::scoped_lock Lock(m_mutex);

  m_queries.clear();
  m_query_data = SwvkQueryData();
  m_ended      = false;
}

void SwvkQuery::end() {
  const dakt::scoped_lock Lock(m_mutex);
  m_ended = true;
}

void SwvkQuery::addGpuQuery(Rc<SwvkGpuQuery> query) {
  // Already accumulate available queries here in case we already allocated a large number of
  // queries
  const dakt::scoped_lock Lock(m_mutex);

  if (m_queries.size() >= kEmbeddedQueries) {
    accumulateQueryDataLocked();
  }

  m_queries.push_back(dakt::move(query));
}

auto SwvkQuery::accumulateGpuQueryLocked(const Rc<SwvkGpuQuery>& query) -> SwvkGpuQueryStatus {
  const auto& vkd          = m_device->vkd();

  // Try to copy query data to temporary structure
  const auto [Pool, Index] = query->getQuery();
  SwvkQueryData  data;

  const VkResult Status = vkd->vkGetQueryPoolResults(
    vkd->device(), Pool, Index, 1U, sizeof(data), &data, sizeof(data), VK_QUERY_RESULT_64_BIT);

  if (Status == VK_NOT_READY) {
    return SwvkGpuQueryStatus::kPending;
  }

  if (Status != VK_SUCCESS) {
    return SwvkGpuQueryStatus::kFailed;
  }

  // Add numbers to the destination structure
  switch (m_type) {
    case VK_QUERY_TYPE_OCCLUSION: m_query_data.value += data.value; break;
    case VK_QUERY_TYPE_TIMESTAMP: m_query_data.value = data.value; break;
    default:
      Logger::error(str::format("Unhandled query type: ", m_type));
      return SwvkGpuQueryStatus::kInvalid;
  }

  return SwvkGpuQueryStatus::kAvailable;
}

auto SwvkQuery::accumulateQueryDataLocked() -> SwvkGpuQueryStatus {
  SwvkGpuQueryStatus status = SwvkGpuQueryStatus::kAvailable;

  // Process available queries and return them to the allocator if possible. This may help reduce
  // the number of Vulkan queries in flight.
  usize available           = 0U;

  while (available < m_queries.size()) {
    status = accumulateGpuQueryLocked(m_queries[available]);

    if (status != SwvkGpuQueryStatus::kAvailable) {
      break;
    }

    available += 1U;
  }

  if (available != 0U) {
    for (usize i = available; i < m_queries.size(); i++) {
      m_queries[i - available] = dakt::move(m_queries[i]);
    }

    m_queries.resize(m_queries.size() - available);
  }

  return status;
}

SwvkGpuQueryAllocator::SwvkGpuQueryAllocator(SwvkDevice* device,
                                             VkQueryType queryType,
                                             uint32t     queryPoolSize)
    : m_device(device)
    , m_query_type(queryType)
    , m_query_pool_size(queryPoolSize) {
}

SwvkGpuQueryAllocator::~SwvkGpuQueryAllocator() {
  const auto& vkd = m_device->vkd();

  for (const Pool& pool : m_pools) {
    vkd->vkDestroyQueryPool(vkd->device(), pool.pool, nullptr);
  }
}

auto SwvkGpuQueryAllocator::allocQuery() -> Rc<SwvkGpuQuery> {
  const dakt::scoped_lock Lock(m_mutex);

  if (m_free == nullptr) {
    createQueryPool();
  }

  // Upstream does not expect that there still is none, and crashes
  if (m_free == nullptr) {
    return nullptr;
  }

  return Rc<SwvkGpuQuery>(dakt::exchange(m_free, m_free->m_next));
}

void SwvkGpuQueryAllocator::freeQuery(SwvkGpuQuery* query) {
  const dakt::scoped_lock Lock(m_mutex);
  query->m_next = dakt::exchange(m_free, query);
}

void SwvkGpuQueryAllocator::createQueryPool() {
  const auto& vkd = m_device->vkd();

  // Everything that can fail to allocate comes first
  Pool pool{.pool = VK_NULL_HANDLE, .queries = dakt::vector<SwvkGpuQuery>(m_query_pool_size)};
  m_pools.reserve(m_pools.size() + 1U);

  auto info       = vk::makeStruct<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
  info.queryType  = m_query_type;
  info.queryCount = m_query_pool_size;

  const VkResult Status = vkd->vkCreateQueryPool(vkd->device(), &info, nullptr, &pool.pool);

  if (Status != VK_SUCCESS) {
    Logger::error(str::format(
      "Failed to create query pool (", m_query_type, "; ", m_query_pool_size, "): ", Status));
    return;
  }

  // Last to first, so that queries are handed out in ascending order
  for (uint32t i = m_query_pool_size; i > 0U; i--) {
    SwvkGpuQuery& query = pool.queries[i - 1U];
    query.m_allocator   = this;
    query.m_pool        = pool.pool;
    query.m_index       = i - 1U;
    query.m_next        = dakt::exchange(m_free, &query);
  }

  // Moving the vector leaves its elements where they are
  m_pools.push_back(dakt::move(pool));
}

SwvkGpuQueryPool::SwvkGpuQueryPool(SwvkDevice* device)
    : m_occlusion(device, VK_QUERY_TYPE_OCCLUSION, kOcclusionPoolSize)
    , m_timestamp(device, VK_QUERY_TYPE_TIMESTAMP, kTimestampPoolSize) {
}

SwvkGpuQueryPool::~SwvkGpuQueryPool() = default;

auto SwvkGpuQueryPool::allocQuery(VkQueryType type) -> Rc<SwvkGpuQuery> {
  switch (type) {
    case VK_QUERY_TYPE_OCCLUSION: return m_occlusion.allocQuery();
    case VK_QUERY_TYPE_TIMESTAMP: return m_timestamp.allocQuery();
    default                     : Logger::error(str::format("Unhandled query type: ", type)); return nullptr;
  }
}

SwvkGpuQueryManager::SwvkGpuQueryManager(SwvkGpuQueryPool& pool)
    : m_pool(&pool) {
}

SwvkGpuQueryManager::~SwvkGpuQueryManager() = default;

void SwvkGpuQueryManager::enableQuery(const Rc<SwvkCommandList>& cmd, const Rc<SwvkQuery>& query) {
  query->begin();

  m_queries.push_back(query);

  if (m_active) {
    restartQueries(cmd);
  }
}

void SwvkGpuQueryManager::disableQuery(const Rc<SwvkCommandList>& cmd, const Rc<SwvkQuery>& query) {
  for (Rc<SwvkQuery>& entry : m_queries) {
    if (entry == query) {
      entry = dakt::move(m_queries.back());
      m_queries.pop_back();
      break;
    }
  }

  if (m_active) {
    restartQueries(cmd);
  }

  query->end();
}

void SwvkGpuQueryManager::writeTimestamp(const Rc<SwvkCommandList>& cmd,
                                         const Rc<SwvkQuery>&       query) {
  Rc<SwvkGpuQuery> gpuQuery = m_pool->allocQuery(query->type());

  query->begin();

  // Without a Vulkan query, the result is a time stamp of zero
  if (gpuQuery != nullptr) {
    query->addGpuQuery(gpuQuery);
  }

  query->end();

  if (gpuQuery == nullptr) {
    return;
  }

  const auto [Pool, Index] = gpuQuery->getQuery();

  cmd->resetQuery(Pool, Index);
  cmd->cmdWriteTimestamp(
    SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, Pool, Index);

  cmd->track(dakt::move(gpuQuery));
}

void SwvkGpuQueryManager::beginQueries(const Rc<SwvkCommandList>& cmd) {
  m_active = true;
  restartQueries(cmd);
}

void SwvkGpuQueryManager::endQueries(const Rc<SwvkCommandList>& cmd) {
  m_active = false;
  restartQueries(cmd);
}

void SwvkGpuQueryManager::restartQueries(const Rc<SwvkCommandList>& cmd) {
  // End the active GPU query
  if (m_gpu_query != nullptr) {
    const auto [Pool, Index] = m_gpu_query->getQuery();
    cmd->cmdEndQuery(Pool, Index);

    m_gpu_query = nullptr;
  }

  if (!m_active || m_queries.empty()) {
    return;
  }

  // If queries are still active, allocate, reset and begin a new GPU query and assign it to all
  // virtual queries.
  m_gpu_query = m_pool->allocQuery(VK_QUERY_TYPE_OCCLUSION);

  if (m_gpu_query == nullptr) {
    return;
  }

  // If any active occlusion query has the precise flag set, we need to respect it, otherwise just
  // use a regular occlusion query.
  VkQueryControlFlags flags = 0U;

  for (const Rc<SwvkQuery>& query : m_queries) {
    flags |= query->flags();
    query->addGpuQuery(m_gpu_query);
  }

  // Actually reset and begin the query
  const auto [Pool, Index] = m_gpu_query->getQuery();
  cmd->resetQuery(Pool, Index);
  cmd->cmdBeginQuery(Pool, Index, flags);

  cmd->track(m_gpu_query);
}

DAKTLIB_END_NAMESPACE_SWVK
