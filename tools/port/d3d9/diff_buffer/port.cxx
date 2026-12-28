// The port's side. See up.cpp, which it mirrors.
#include <core/config>
#include <com/include.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/common_buffer.hxx>
#include <d3d9/device.hxx>
#include <log/log.hxx>
#include <swtor-vk/context.hxx>
#include "shared.h"
DAKTLIB_BEGIN_NAMESPACE_SWVK

struct Port final : Side {
  D3D9DeviceEx* d = nullptr; SwvkDevice* v = nullptr;
  dakt::vector<D3D9CommonBuffer*> c; dakt::vector<IUnknown*> o; dakt::vector<dakt::vector<int>> uses;
  uint64t seq = 0;
  void begin(const Opts& p) override {
    d = static_cast<D3D9DeviceEx*>(zeroed(sizeof(D3D9DeviceEx))); v = static_cast<SwvkDevice*>(zeroed(sizeof(SwvkDevice)));
    v->m_ref_count = 1000; seq = 0; allocations = 0;
    auto& q = d->m_options;
    q.allowDirectBufferMapping = p.direct; q.allowDiscard = p.discard; q.forceDrawTimeBufferUpload = p.drawUpload;
    q.cachedWriteOnlyBuffers = p.cached; q.ignoreDefaultBufferLockRange = p.ignoreRange;
    new (&d->m_device) Rc<SwvkDevice>(v);
    new (&d->m_staging_buffer) SwvkStagingBuffer(d->m_device, D3D9DeviceEx::kStagingBufferSize);
    new (&d->m_staging_buffer_fence) Rc<sync::Fence>(makeRc<sync::Fence>()); new (&d->m_submission_fence) Rc<sync::Fence>(makeRc<sync::Fence>());
    new (&d->m_cs_chunk_pool) SwvkCsChunkPool(); new (&d->m_cs_chunk) SwvkCsChunkRef(d->allocCsChunk());
    new (&d->m_initializer) D3D9Initializer(*d);
    new (&d->m_flush_tracker) GpuFlushTracker(p.explicitFlush ? GpuFlushType::kExplicitFlush : GpuFlushType::kImplicitWeakHint);
  }
  void end() override {
    sync(); complete(); for (usize i = 0; i < c.size(); i++) destroy(int(i)); c.clear(); o.clear(); uses.clear();
    d->m_cs_chunk = SwvkCsChunkRef(); d->m_initializer.~D3D9Initializer(); d->m_cs_chunk_pool.~SwvkCsChunkPool();
    add("losable %d", int(d->getLosableCounter())); d->m_staging_buffer_fence = nullptr; d->m_submission_fence = nullptr;
    for (void* m : memory) free(m); memory.clear();
  }
  static D3D9BufferDesc conv(const BDesc& b) { return { b.index ? D3DRTYPE_INDEXBUFFER : D3DRTYPE_VERTEXBUFFER, b.size, b.usage, D3D9Format(b.format), D3DPOOL(b.pool), b.fvf }; }
  int create(const BDesc& b) override {
    auto x = conv(b);
    if (b.pool == D3DPOOL_DEFAULT) d->incrementLosableCounter();
    if (b.index) { auto* n = new D3D9IndexBuffer(d, x, b.ext); o.push_back(n); c.push_back(&n->getCommonBuffer()); D3DINDEXBUFFER_DESC e; n->GetDesc(&e); add("index %d %d %u %d %u", e.Format, e.Type, e.Usage, e.Pool, e.Size); }
    else { auto* n = new D3D9VertexBuffer(d, x, b.ext); o.push_back(n); c.push_back(&n->getCommonBuffer()); D3DVERTEXBUFFER_DESC e; n->GetDesc(&e); add("vertex %d %d %u %d %u %u %d", e.Format, e.Type, e.Usage, e.Pool, e.Size, e.FVF, n->GetType()); }
    uses.emplace_back(2); return int(c.size()) - 1;
  }
  void destroy(int i) override {
    if (!o[i]) return; for (int s = 0; s < 16; s++) if (c[i] == getCommonBuffer(d->m_state.vertexBuffers[s].vertexBuffer)) bind(s, -1);
    if (c[i]->desc().type == D3DRTYPE_INDEXBUFFER) delete static_cast<D3D9IndexBuffer*>(static_cast<IDirect3DIndexBuffer9*>(o[i])); else delete static_cast<D3D9VertexBuffer*>(static_cast<IDirect3DVertexBuffer9*>(o[i]));
    o[i] = nullptr;
  }
  void bind(int s, int i) override { d->m_state.vertexBuffers[s].vertexBuffer.m_ptr = i < 0 ? nullptr : static_cast<D3D9VertexBuffer*>(static_cast<IDirect3DVertexBuffer9*>(o[i]));
    auto& t = d->m_vb_slot_tracking; t.bound = uint16t(i < 0 ? t.bound & ~(1 << s) : t.bound | (1 << s)); t.needsUpload &= ~(1 << s); }
  void lock(int i, UINT f, UINT s, DWORD g, bool no, uint32t seed) override {
    void* p = nullptr; HRESULT r = c[i]->lock(f, s, no ? nullptr : &p, g);
    long long at = p ? static_cast<char*>(p) - static_cast<char*>(c[i]->getMappedSlice()->mapPtr()) : -1; add("lock %lx %lld", r, at);
    if (SUCCEEDED(r)) fill(p, f, s, c[i]->desc().size, seed); }
  void unlock(int i) override { add("unlock %lx", c[i]->unlock()); }
  void preLoad(int i) override { c[i]->preLoad(); }
  void sync() override { d->synchronizeCsThread(SwvkCsThread::kSynchronizeAll); }
  void complete() override { for (auto& s : signals) (s.first ? d->m_staging_buffer_fence : d->m_submission_fence)->signal(s.second); signals.clear(); }
  void setLost(int s) override { d->m_device_lost_state = D3D9DeviceLostState(s); }
  void setReadback(int i) override { c[i]->setNeedsReadback(true); }
  void use(int i, bool w, bool on) override { auto& b = c[i]->getBuffer(D3D9CommonBufferType::kMapping); auto a = w ? SwvkAccess::kWrite : SwvkAccess::kRead;
    if (on) { b->acquire(a); uses[i][w]++; } else if (uses[i][w]) { b->release(a); uses[i][w]--; } }
  void state(int i) override { auto& b = *c[i]; add("state %u-%u flags %lx locks %u upload %d readback %d seq %llx mode %d perdraw %d slots %x memory %d", b.dirtyRange().min, b.dirtyRange().max, b.getMapFlags(), b.getLockCount(),
    b.needsUpload(), b.needsReadback(), (unsigned long long)b.getMappingBufferSequenceNumber(), int(b.getMapMode()), b.doPerDrawUpload(), d->m_vb_slot_tracking.needsUpload, int(b.getMappedSlice()->m_size)); }
  long validate(const BDesc& b) override { return D3D9CommonBuffer::validateBufferProperties(conv(b), b.ext); }
} sw;

static Rc<SwvkResourceAllocation> allocation(VkDeviceSize size) {
  auto* a = static_cast<SwvkResourceAllocation*>(sw.zeroed(sizeof(SwvkResourceAllocation)));
  a->m_use_count = 1000; a->m_map_ptr = sw.zeroed(size); a->m_size = ++sw.allocations; return Rc<SwvkResourceAllocation>(a); }

Logger Logger::instance(dakt::string_view{});
Rc<SwvkBuffer> SwvkDevice::createBuffer(const SwvkBufferCreateInfo& i, VkMemoryPropertyFlags m) {
  sw.add("buffer %llu usage %x stages %x access %x flags %x memory %x", (unsigned long long)i.size, i.usage, i.stages, i.access, i.flags, m);
  auto* b = static_cast<SwvkBuffer*>(sw.zeroed(sizeof(SwvkBuffer)));
  b->m_use_count = 1000; b->m_info = i; b->m_info.debugName = nullptr; b->m_properties = m; new (&b->m_storage) Rc<SwvkResourceAllocation>(allocation(i.size)); b->m_buffer_info.mapPtr = b->m_storage->m_map_ptr;
  return Rc<SwvkBuffer>(b); }
Rc<SwvkResourceAllocation> SwvkBuffer::allocateStorage(SwvkLocalAllocationCache*) {
  sw.add("allocate %llu usage %x memory %x", (unsigned long long)m_info.size, m_info.usage, m_properties); return allocation(m_info.size); }
void SwvkDevice::waitForFence(sync::Fence&, uint64t n) { sw.add("wait fence %llu", (unsigned long long)n); sw.sync(); sw.complete(); }
void SwvkDevice::waitForResource(const SwvkPagedResource& r, SwvkAccess a) { sw.add("wait resource %d", int(a));
  for (usize i = 0; i < sw.c.size(); i++) if (sw.o[i] && sw.c[i]->getBuffer(D3D9CommonBufferType::kMapping).ptr() == &r) for (int w : {0, 1}) while (sw.uses[i][w]) sw.use(int(i), w, false); }
void SwvkContext::copyBuffer(const Rc<SwvkBuffer>&, VkDeviceSize o, const Rc<SwvkBuffer>& s, VkDeviceSize f, VkDeviceSize n) { sw.copy(o, n, s->mapPtr(f)); }
void SwvkContext::invalidateBuffer(const Rc<SwvkBuffer>&, Rc<SwvkResourceAllocation>&& s) { sw.add("invalidate %d", int(s->m_size)); }
void SwvkContext::signal(const Rc<sync::Signal>& s, uint64t n) { sw.signals.push_back({s.ptr() == sw.d->m_staging_buffer_fence.ptr(), n}); }
void SwvkContext::flushCommandList(const VkDebugUtilsLabelEXT*, uint64t id) { sw.add("submit %llu", (unsigned long long)id); }
uint64t SwvkCsThread::dispatchChunk(SwvkCsChunkRef&& c) { c->executeAll(nullptr); c = SwvkCsChunkRef(); return ++sw.seq; }
void SwvkCsThread::synchronize(uint64t s) { sw.add("synchronize %llx", (unsigned long long)s); }
DAKTLIB_END_NAMESPACE_SWVK
Side& port() { return dakt::swvk::sw; }
