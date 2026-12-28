// Throwaway: defines the declared members against stub device/command list, to prove the headers fit.
#include <core/config>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>
#include <rc/rc.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/gpu_event.hxx>
#include <swtor-vk/gpu_query.hxx>
#include <util/error.hxx>
#include <log/log.hxx>
#include <util/small_vector.hxx>
#include <vulkan/util.hxx>
#include <bit>
#include <string_view>
DAKTLIB_BEGIN_NAMESPACE_SWVK
Logger Logger::instance(dakt::string_view{});
#define REQUIRE(x) do { if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

class SwvkDevice : public RcObject {
 public:
  explicit SwvkDevice(Rc<vk::DeviceFn> v) : m_vkd(std::move(v)) {}
  auto vkd() const -> Rc<vk::DeviceFn> { return m_vkd; }
 private: Rc<vk::DeviceFn> m_vkd;
};
int g_begin = 0, g_end = 0, g_reset = 0, g_stamp = 0;
class SwvkCommandList : public RcObject {
 public:
  void track(Rc<SwvkGpuQuery> q) { held.push_back(std::move(q)); }
  std::vector<Rc<SwvkGpuQuery>> held;
};

// ---- fence
SwvkFence::SwvkFence(SwvkDevice* d, const SwvkFenceCreateInfo& i) : m_vkd(d->vkd()) {
  auto t = vk::makeStruct<VkSemaphoreTypeCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
  t.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE; t.initialValue = i.initialValue;
  auto s = vk::makeStruct<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO); s.pNext = &t;
  if (m_vkd->vkCreateSemaphore(m_vkd->device(), &s, nullptr, &m_semaphore) != VK_SUCCESS) throw SwvkError("x");
}
SwvkFence::~SwvkFence() { m_vkd->vkDestroySemaphore(m_vkd->device(), m_semaphore, nullptr); }
auto SwvkFence::getValue() const -> uint64t { uint64t v = 0; m_vkd->vkGetSemaphoreCounterValue(m_vkd->device(), m_semaphore, &v); return v; }

// ---- event
SwvkGpuEvent::SwvkGpuEvent(SwvkGpuEventPool* p) : m_pool(p) {
  auto i = vk::makeStruct<VkEventCreateInfo>(VK_STRUCTURE_TYPE_EVENT_CREATE_INFO);
  if (p->m_vkd->vkCreateEvent(p->m_vkd->device(), &i, nullptr, &m_event) != VK_SUCCESS) throw SwvkError("x");
}
SwvkGpuEvent::~SwvkGpuEvent() { m_pool->m_vkd->vkDestroyEvent(m_pool->m_vkd->device(), m_event, nullptr); }
void SwvkGpuEvent::free() { m_pool->freeEvent(std::unique_ptr<SwvkGpuEvent>(this)); }
SwvkEvent::SwvkEvent(Rc<SwvkDevice> d) : m_device(std::move(d)) {}
SwvkEvent::~SwvkEvent() = default;
auto SwvkEvent::test() -> SwvkGpuEventStatus {
  const std::scoped_lock l(m_mutex);
  if (m_status == VK_EVENT_SET) return SwvkGpuEventStatus::kSignaled;
  if (!m_gpu_event) return SwvkGpuEventStatus::kInvalid;
  auto v = m_device->vkd();
  m_status = v->vkGetEventStatus(v->device(), m_gpu_event->handle());
  switch (m_status) {
    case VK_EVENT_SET: m_gpu_event = nullptr; return SwvkGpuEventStatus::kSignaled;
    case VK_EVENT_RESET: return SwvkGpuEventStatus::kPending;
    default: return SwvkGpuEventStatus::kInvalid;
  }
}
void SwvkEvent::assignGpuEvent(Rc<SwvkGpuEvent> e) { const std::scoped_lock l(m_mutex); m_gpu_event = std::move(e); m_status = VK_NOT_READY; }
SwvkGpuEventPool::SwvkGpuEventPool(const SwvkDevice* d) : m_vkd(d->vkd()) {}
SwvkGpuEventPool::~SwvkGpuEventPool() = default;
auto SwvkGpuEventPool::allocEvent() -> Rc<SwvkGpuEvent> {
  const std::scoped_lock l(m_mutex);
  Rc<SwvkGpuEvent> e;
  if (m_free_events.empty()) { e = makeRc<SwvkGpuEvent>(this); }
  else { e = Rc<SwvkGpuEvent>(m_free_events.back().release()); m_free_events.pop_back(); }
  m_vkd->vkResetEvent(m_vkd->device(), e->handle());
  return e;
}
void SwvkGpuEventPool::freeEvent(std::unique_ptr<SwvkGpuEvent> e) { const std::scoped_lock l(m_mutex); m_free_events.push_back(std::move(e)); }
class SwvkContext { public: static void signal(SwvkEvent& e, SwvkGpuEventPool& p) { e.assignGpuEvent(p.allocEvent()); } };

// ---- query
void SwvkGpuQuery::free() { m_allocator->freeQuery(this); }
SwvkQuery::SwvkQuery(Rc<SwvkDevice> d, VkQueryType t, VkQueryControlFlags f) : m_device(std::move(d)), m_type(t), m_flags(f) {}
SwvkQuery::~SwvkQuery() = default;
auto SwvkQuery::getData(SwvkQueryData& out) -> SwvkGpuQueryStatus {
  out = {};
  const std::scoped_lock l(m_mutex);
  if (!m_ended) return SwvkGpuQueryStatus::kInvalid;
  auto s = accumulateQueryDataLocked();
  if (s == SwvkGpuQueryStatus::kPending && m_type == VK_QUERY_TYPE_OCCLUSION && !(m_flags & VK_QUERY_CONTROL_PRECISE_BIT) && m_query_data.value) s = SwvkGpuQueryStatus::kAvailable;
  if (s == SwvkGpuQueryStatus::kAvailable) out = m_query_data;
  return s;
}
void SwvkQuery::begin() { const std::scoped_lock l(m_mutex); m_queries.clear(); m_query_data = {}; m_ended = false; }
void SwvkQuery::end() { const std::scoped_lock l(m_mutex); m_ended = true; }
void SwvkQuery::addGpuQuery(Rc<SwvkGpuQuery> q) {
  const std::scoped_lock l(m_mutex);
  if (m_queries.size() >= decltype(m_queries)::kEmbeddedCapacity) accumulateQueryDataLocked();
  m_queries.push_back(std::move(q));
}
auto SwvkQuery::accumulateGpuQueryLocked(const Rc<SwvkGpuQuery>& q) -> SwvkGpuQueryStatus {
  auto v = m_device->vkd(); SwvkQueryData tmp; auto [pool, index] = q->getQuery();
  VkResult r = v->vkGetQueryPoolResults(v->device(), pool, index, 1, sizeof(tmp), &tmp, sizeof(tmp), VK_QUERY_RESULT_64_BIT);
  if (r == VK_NOT_READY) return SwvkGpuQueryStatus::kPending;
  if (r != VK_SUCCESS) return SwvkGpuQueryStatus::kFailed;
  if (m_type == VK_QUERY_TYPE_OCCLUSION) m_query_data.value += tmp.value; else m_query_data.value = tmp.value;
  return SwvkGpuQueryStatus::kAvailable;
}
auto SwvkQuery::accumulateQueryDataLocked() -> SwvkGpuQueryStatus {
  auto s = SwvkGpuQueryStatus::kAvailable; usize n = 0;
  while (n < m_queries.size()) { s = accumulateGpuQueryLocked(m_queries[n]); if (s != SwvkGpuQueryStatus::kAvailable) break; n++; }
  if (n) { for (usize i = n; i < m_queries.size(); i++) m_queries[i - n] = m_queries[i]; m_queries.resize(m_queries.size() - n); }
  return s;
}
SwvkGpuQueryAllocator::SwvkGpuQueryAllocator(SwvkDevice* d, VkQueryType t, uint32t n) : m_device(d), m_query_type(t), m_query_pool_size(n) {}
SwvkGpuQueryAllocator::~SwvkGpuQueryAllocator() { auto v = m_device->vkd(); for (auto& p : m_pools) v->vkDestroyQueryPool(v->device(), p.pool, nullptr); }
auto SwvkGpuQueryAllocator::allocQuery() -> Rc<SwvkGpuQuery> {
  const std::scoped_lock l(m_mutex);
  if (!m_free) createQueryPool();
  if (!m_free) return nullptr;
  return Rc<SwvkGpuQuery>(std::exchange(m_free, m_free->m_next));
}
void SwvkGpuQueryAllocator::freeQuery(SwvkGpuQuery* q) { const std::scoped_lock l(m_mutex); q->m_next = std::exchange(m_free, q); }
void SwvkGpuQueryAllocator::createQueryPool() {
  auto v = m_device->vkd();
  auto i = vk::makeStruct<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO); i.queryType = m_query_type; i.queryCount = m_query_pool_size;
  VkQueryPool h = VK_NULL_HANDLE;
  if (v->vkCreateQueryPool(v->device(), &i, nullptr, &h) != VK_SUCCESS) return;
  auto& p = m_pools.emplace_back(Pool{.pool = h, .queries = std::vector<SwvkGpuQuery>(m_query_pool_size)});
  for (uint32t k = 0; k < m_query_pool_size; k++) { auto& q = p.queries[k]; q.m_allocator = this; q.m_pool = h; q.m_index = k; if (k + 1 < m_query_pool_size) q.m_next = &p.queries[k + 1]; }
  m_free = &p.queries.front();
}
// Small pools here, so that growing m_pools while queries are out is exercised
SwvkGpuQueryPool::SwvkGpuQueryPool(SwvkDevice* d) : m_occlusion(d, VK_QUERY_TYPE_OCCLUSION, 4), m_timestamp(d, VK_QUERY_TYPE_TIMESTAMP, 4) {}
SwvkGpuQueryPool::~SwvkGpuQueryPool() = default;
auto SwvkGpuQueryPool::allocQuery(VkQueryType t) -> Rc<SwvkGpuQuery> {
  if (t == VK_QUERY_TYPE_OCCLUSION) return m_occlusion.allocQuery();
  if (t == VK_QUERY_TYPE_TIMESTAMP) return m_timestamp.allocQuery();
  return nullptr;
}
SwvkGpuQueryManager::SwvkGpuQueryManager(SwvkGpuQueryPool& p) : m_pool(&p) {}
SwvkGpuQueryManager::~SwvkGpuQueryManager() = default;
void SwvkGpuQueryManager::enableQuery(const Rc<SwvkCommandList>& c, const Rc<SwvkQuery>& q) { q->begin(); m_queries.push_back(q); if (m_active) restartQueries(c); }
void SwvkGpuQueryManager::disableQuery(const Rc<SwvkCommandList>& c, const Rc<SwvkQuery>& q) {
  for (auto& e : m_queries) if (e == q) { e = std::move(m_queries.back()); m_queries.pop_back(); break; }
  if (m_active) restartQueries(c);
  q->end();
}
void SwvkGpuQueryManager::writeTimestamp(const Rc<SwvkCommandList>& c, const Rc<SwvkQuery>& q) { auto g = m_pool->allocQuery(q->type()); q->begin(); q->addGpuQuery(g); q->end(); g_stamp++; c->track(std::move(g)); }
void SwvkGpuQueryManager::beginQueries(const Rc<SwvkCommandList>& c) { m_active = true; restartQueries(c); }
void SwvkGpuQueryManager::endQueries(const Rc<SwvkCommandList>& c) { m_active = false; restartQueries(c); }
void SwvkGpuQueryManager::restartQueries(const Rc<SwvkCommandList>& c) {
  if (m_gpu_query) { g_end++; m_gpu_query = nullptr; }
  if (m_active && !m_queries.empty()) {
    m_gpu_query = m_pool->allocQuery(VK_QUERY_TYPE_OCCLUSION);
    VkQueryControlFlags f = 0; for (const auto& q : m_queries) { f |= q->flags(); q->addGpuQuery(m_gpu_query); }
    g_reset++; g_begin++; c->track(m_gpu_query);
  }
}

// ---- fake driver
int g_live_events = 0, g_live_pools = 0, g_live_sems = 0; uint64t g_next = 1; bool g_ready = true; VkResult g_ev = VK_EVENT_RESET;
template <class H> H handle() { return std::bit_cast<H>(g_next++); }
VKAPI_ATTR auto VKAPI_CALL gdpa(VkDevice, const char*) -> PFN_vkVoidFunction { return nullptr; }
VKAPI_ATTR auto VKAPI_CALL gipa(VkInstance, const char* n) -> PFN_vkVoidFunction { return std::string_view(n) == "vkGetDeviceProcAddr" ? reinterpret_cast<PFN_vkVoidFunction>(&gdpa) : nullptr; }

void run() {
  auto vkd = makeRc<vk::DeviceFn>(makeRc<vk::InstanceLoader>(makeRc<vk::LibraryLoader>(&gipa), false, VkInstance{}), false, VkDevice{});
  vkd->vkCreateEvent = [](VkDevice, const VkEventCreateInfo*, const VkAllocationCallbacks*, VkEvent* e) VKAPI_ATTR -> VkResult { *e = handle<VkEvent>(); g_live_events++; return VK_SUCCESS; };
  vkd->vkDestroyEvent = [](VkDevice, VkEvent, const VkAllocationCallbacks*) -> void { g_live_events--; };
  vkd->vkResetEvent = [](VkDevice, VkEvent) -> VkResult { return VK_SUCCESS; };
  vkd->vkGetEventStatus = [](VkDevice, VkEvent) -> VkResult { return g_ev; };
  vkd->vkCreateSemaphore = [](VkDevice, const VkSemaphoreCreateInfo*, const VkAllocationCallbacks*, VkSemaphore* s) -> VkResult { *s = handle<VkSemaphore>(); g_live_sems++; return VK_SUCCESS; };
  vkd->vkDestroySemaphore = [](VkDevice, VkSemaphore, const VkAllocationCallbacks*) -> void { g_live_sems--; };
  vkd->vkGetSemaphoreCounterValue = [](VkDevice, VkSemaphore, uint64_t* v) -> VkResult { *v = 7; return VK_SUCCESS; };
  vkd->vkCreateQueryPool = [](VkDevice, const VkQueryPoolCreateInfo*, const VkAllocationCallbacks*, VkQueryPool* p) -> VkResult { *p = handle<VkQueryPool>(); g_live_pools++; return VK_SUCCESS; };
  vkd->vkDestroyQueryPool = [](VkDevice, VkQueryPool, const VkAllocationCallbacks*) -> void { g_live_pools--; };
  vkd->vkGetQueryPoolResults = [](VkDevice, VkQueryPool, uint32_t, uint32_t, size_t, void* d, VkDeviceSize, VkQueryResultFlags) -> VkResult { if (!g_ready) return VK_NOT_READY; *static_cast<uint64_t*>(d) = 5; return VK_SUCCESS; };
  auto dev = makeRc<SwvkDevice>(vkd);
  {
    SmallVector<SwvkFenceValuePair, 4> pairs;
    auto f = makeRc<SwvkFence>(dev.ptr(), SwvkFenceCreateInfo());
    for (int i = 0; i < 6; i++) pairs.emplace_back(f, 3U);
    REQUIRE(pairs.back().fence->getValue() == 7 && pairs.back().value == 3 && g_live_sems == 1);
  }
  REQUIRE(g_live_sems == 0);
  {
    SwvkGpuEventPool pool(dev.ptr());
    auto e = makeRc<SwvkEvent>(dev);
    REQUIRE(e->test() == SwvkGpuEventStatus::kInvalid);
    SwvkContext::signal(*e, pool);
    REQUIRE(e->test() == SwvkGpuEventStatus::kPending);
    g_ev = VK_EVENT_SET; REQUIRE(e->test() == SwvkGpuEventStatus::kSignaled);
    SwvkContext::signal(*e, pool); REQUIRE(g_live_events == 1); // recycled
    auto other = pool.allocEvent(); REQUIRE(g_live_events == 2);
    e = nullptr; other = nullptr;
  }
  REQUIRE(g_live_events == 0);
  {
    SwvkGpuQueryPool pool(dev.ptr());
    {
      SwvkGpuQueryManager m(pool); auto cmd = makeRc<SwvkCommandList>();
      auto a = makeRc<SwvkQuery>(dev, VK_QUERY_TYPE_OCCLUSION, VK_QUERY_CONTROL_PRECISE_BIT);
      auto b = makeRc<SwvkQuery>(dev, VK_QUERY_TYPE_OCCLUSION, 0U);
      SwvkQueryData d;
      m.enableQuery(cmd, a); REQUIRE(g_begin == 0);
      for (int i = 0; i < 12; i++) { m.beginQueries(cmd); m.endQueries(cmd); }   // 12 Vulkan queries, 3 pools
      REQUIRE(g_begin == 12 && g_end == 12 && g_live_pools == 3);
      REQUIRE(a->getData(d) == SwvkGpuQueryStatus::kInvalid);
      m.beginQueries(cmd); m.enableQuery(cmd, b); REQUIRE(g_begin == 14 && g_end == 13);
      m.disableQuery(cmd, a); m.disableQuery(cmd, b);
      g_ready = false; REQUIRE(a->getData(d) == SwvkGpuQueryStatus::kPending && d.value == 0);
      g_ready = true; REQUIRE(a->getData(d) == SwvkGpuQueryStatus::kAvailable && d.value == 14 * 5);
      REQUIRE(b->getData(d) == SwvkGpuQueryStatus::kAvailable && d.value == 2 * 5);
      auto t = makeRc<SwvkQuery>(dev, VK_QUERY_TYPE_TIMESTAMP, 0U);
      m.writeTimestamp(cmd, t); REQUIRE(t->getData(d) == SwvkGpuQueryStatus::kAvailable && d.value == 5 && g_live_pools == 5);
    }
    // All queries are back: allocating as many again needs no new pool
    std::vector<Rc<SwvkGpuQuery>> all; for (int i = 0; i < 16; i++) all.push_back(pool.allocQuery(VK_QUERY_TYPE_OCCLUSION));
    REQUIRE(g_live_pools == 5);
  }
  REQUIRE(g_live_pools == 0);
  std::puts("TRIAL_OK");
}
DAKTLIB_END_NAMESPACE_SWVK
auto main() -> int { dakt::swvk::run(); }
