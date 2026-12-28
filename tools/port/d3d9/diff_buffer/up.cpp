// Upstream side: the unmodified d3d9_device.cpp, d3d9_common_buffer.cpp and d3d9_buffer.cpp on a
// device made of zeroed memory with the members that buffers need. The backend's device, context and
// the CS thread are stand-ins that write a log. Compiled with -fno-access-control.
#include "d3d9/d3d9_device.h"
#include "d3d9/d3d9_buffer.h"
#include "d3d9/d3d9_initializer.h"
#include "shared.h"
using namespace dxvk;

struct Up final : Side {
  D3D9DeviceEx* d = nullptr; DxvkDevice* v = nullptr;
  std::vector<D3D9CommonBuffer*> c; std::vector<IUnknown*> o; std::vector<std::vector<int>> uses;
  uint64_t seq = 0;
  void begin(const Opts& p) override {
    d = static_cast<D3D9DeviceEx*>(zeroed(sizeof(D3D9DeviceEx))); v = static_cast<DxvkDevice*>(zeroed(sizeof(DxvkDevice)));
    v->m_refCount = 1000; seq = 0; allocations = 0;
    auto& q = d->m_d3d9Options;
    q.allowDirectBufferMapping = p.direct; q.allowDiscard = p.discard; q.forceDrawTimeBufferUpload = p.drawUpload;
    q.cachedWriteOnlyBuffers = p.cached; q.ignoreDefaultBufferLockRange = p.ignoreRange;
    d->m_behaviorFlags = D3DCREATE_HARDWARE_VERTEXPROCESSING;
    new (&d->m_dxvkDevice) Rc<DxvkDevice>(v);
    new (&d->m_stagingBuffer) DxvkStagingBuffer(v, D3D9DeviceEx::StagingBufferSize);
    new (&d->m_stagingBufferFence) Rc<sync::Fence>(new sync::Fence()); new (&d->m_submissionFence) Rc<sync::Fence>(new sync::Fence());
    new (&d->m_csChunkPool) DxvkCsChunkPool(); new (&d->m_csChunk) DxvkCsChunkRef(d->AllocCsChunk());
    new (&d->m_flushTracker) GpuFlushTracker(p.explicitFlush ? GpuFlushType::ExplicitFlush : GpuFlushType::ImplicitWeakHint);
    d->m_initializer = static_cast<D3D9Initializer*>(zeroed(sizeof(D3D9Initializer)));
    new (&d->m_initializer->m_csChunk) DxvkCsChunkRef(d->AllocCsChunk());
  }
  void end() override {
    sync(); complete(); for (size_t i = 0; i < c.size(); i++) destroy(int(i)); c.clear(); o.clear(); uses.clear();
    d->m_csChunk = DxvkCsChunkRef(); d->m_initializer->m_csChunk = DxvkCsChunkRef(); d->m_csChunkPool.~DxvkCsChunkPool();
    add("losable %d", int(d->m_losableResourceCounter.load())); d->m_stagingBufferFence = nullptr; d->m_submissionFence = nullptr;
    for (void* m : memory) free(m); memory.clear();
  }
  static D3D9_BUFFER_DESC conv(const BDesc& b) { return { b.index ? D3DRTYPE_INDEXBUFFER : D3DRTYPE_VERTEXBUFFER, b.size, b.usage, D3D9Format(b.format), D3DPOOL(b.pool), b.fvf }; }
  int create(const BDesc& b) override {
    auto x = conv(b);
    if (b.pool == D3DPOOL_DEFAULT) d->IncrementLosableCounter();
    if (b.index) { auto* n = new D3D9IndexBuffer(d, &x, b.ext); o.push_back(n); c.push_back(n->GetCommonBuffer()); D3DINDEXBUFFER_DESC e; n->GetDesc(&e); add("index %d %d %u %d %u", e.Format, e.Type, e.Usage, e.Pool, e.Size); }
    else { auto* n = new D3D9VertexBuffer(d, &x, b.ext); o.push_back(n); c.push_back(n->GetCommonBuffer()); D3DVERTEXBUFFER_DESC e; n->GetDesc(&e); add("vertex %d %d %u %d %u %u %d", e.Format, e.Type, e.Usage, e.Pool, e.Size, e.FVF, n->GetType()); }
    uses.emplace_back(2); return int(c.size()) - 1;
  }
  void destroy(int i) override {
    if (!o[i]) return; for (int s = 0; s < 16; s++) if (c[i] == GetCommonBuffer(d->m_state.vertexBuffers[s].vertexBuffer)) bind(s, -1);
    if (c[i]->Desc()->Type == D3DRTYPE_INDEXBUFFER) delete static_cast<D3D9IndexBuffer*>(static_cast<IDirect3DIndexBuffer9*>(o[i])); else delete static_cast<D3D9VertexBuffer*>(static_cast<IDirect3DVertexBuffer9*>(o[i]));
    o[i] = nullptr;
  }
  void bind(int s, int i) override { d->m_state.vertexBuffers[s].vertexBuffer.m_ptr = i < 0 ? nullptr : static_cast<D3D9VertexBuffer*>(static_cast<IDirect3DVertexBuffer9*>(o[i]));
    auto& t = d->m_vbSlotTracking; t.bound = uint16_t(i < 0 ? t.bound & ~(1 << s) : t.bound | (1 << s)); t.needsUpload &= ~(1 << s); }
  void lock(int i, UINT f, UINT s, DWORD g, bool no, uint32_t seed) override {
    void* p = nullptr; HRESULT r = c[i]->Lock(f, s, no ? nullptr : &p, g);
    long long at = p ? static_cast<char*>(p) - static_cast<char*>(c[i]->GetMappedSlice()->mapPtr()) : -1; add("lock %lx %lld", r, at);
    if (SUCCEEDED(r)) fill(p, f, s, c[i]->Desc()->Size, seed); }
  void unlock(int i) override { add("unlock %lx", c[i]->Unlock()); }
  void preLoad(int i) override { c[i]->PreLoad(); }
  void sync() override { d->SynchronizeCsThread(DxvkCsThread::SynchronizeAll); }
  void complete() override { for (auto& s : signals) (s.first ? d->m_stagingBufferFence : d->m_submissionFence)->signal(s.second); signals.clear(); }
  void setLost(int s) override { d->m_deviceLostState = D3D9DeviceLostState(s); }
  void setReadback(int i) override { c[i]->SetNeedsReadback(true); }
  void use(int i, bool w, bool on) override { auto& b = c[i]->GetBuffer<D3D9_COMMON_BUFFER_TYPE_MAPPING>(); auto a = w ? DxvkAccess::Write : DxvkAccess::Read;
    if (on) { b->acquire(a); uses[i][w]++; } else if (uses[i][w]) { b->release(a); uses[i][w]--; } }
  void state(int i) override { auto& b = *c[i]; add("state %u-%u flags %lx locks %u upload %d readback %d seq %llx mode %d perdraw %d slots %x memory %d", b.DirtyRange().min, b.DirtyRange().max, b.GetMapFlags(), b.GetLockCount(),
    b.NeedsUpload(), b.NeedsReadback(), (unsigned long long)b.GetMappingBufferSequenceNumber(), b.GetMapMode(), b.DoPerDrawUpload(), d->m_vbSlotTracking.needsUpload, int(b.GetMappedSlice()->m_size)); }
  long validate(const BDesc& b) override { auto x = conv(b); return D3D9CommonBuffer::ValidateBufferProperties(&x, b.ext); }
} up;
Side& upstream() { return up; }

static Rc<DxvkResourceAllocation> allocation(VkDeviceSize size) {
  auto* a = static_cast<DxvkResourceAllocation*>(up.zeroed(sizeof(DxvkResourceAllocation)));
  a->m_useCount = 1000; a->m_mapPtr = up.zeroed(size); a->m_size = ++up.allocations; return a; }

namespace dxvk {
Logger Logger::s_instance("");
Rc<DxvkBuffer> DxvkDevice::createBuffer(const DxvkBufferCreateInfo& i, VkMemoryPropertyFlags m) {
  up.add("buffer %llu usage %x stages %x access %x flags %x memory %x", (unsigned long long)i.size, i.usage, i.stages, i.access, i.flags, m);
  // The constructor would need an allocator, so only the members that are read are set
  auto* b = static_cast<DxvkBuffer*>(up.zeroed(sizeof(DxvkBuffer)));
  b->m_useCount = 1000; b->m_info = i; b->m_info.debugName = nullptr; b->m_properties = m; new (&b->m_storage) Rc<DxvkResourceAllocation>(allocation(i.size)); b->m_bufferInfo.mapPtr = b->m_storage->m_mapPtr;
  return b; }
Rc<DxvkResourceAllocation> DxvkMemoryAllocator::createBufferResource(const VkBufferCreateInfo& i, const DxvkAllocationInfo& a, DxvkLocalAllocationCache*) {
  up.add("allocate %llu usage %x memory %x", (unsigned long long)i.size, i.usage, a.properties); return allocation(i.size); }
void DxvkDevice::waitForFence(sync::Fence&, uint64_t n) { up.add("wait fence %llu", (unsigned long long)n); up.sync(); up.complete(); }
void DxvkDevice::waitForResource(const DxvkPagedResource& r, DxvkAccess a) { up.add("wait resource %d", int(a));
  for (size_t i = 0; i < up.c.size(); i++) if (up.o[i] && up.c[i]->GetBuffer<D3D9_COMMON_BUFFER_TYPE_MAPPING>().ptr() == &r) for (int w : {0, 1}) while (up.uses[i][w]) up.use(int(i), w, false); }
void DxvkContext::copyBuffer(const Rc<DxvkBuffer>&, VkDeviceSize o, const Rc<DxvkBuffer>& s, VkDeviceSize f, VkDeviceSize n) { up.copy(o, n, s->mapPtr(f)); }
void DxvkContext::invalidateBuffer(const Rc<DxvkBuffer>&, Rc<DxvkResourceAllocation>&& s) { up.add("invalidate %d", int(s->m_size)); }
void DxvkContext::signal(const Rc<sync::Signal>& s, uint64_t n) { up.signals.push_back({s.ptr() == up.d->m_stagingBufferFence.ptr(), n}); }
void DxvkContext::flushCommandList(const VkDebugUtilsLabelEXT*, uint64_t id) { up.add("submit %llu", (unsigned long long)id); }
uint64_t DxvkCsThread::dispatchChunk(DxvkCsChunkRef&& c) { c->executeAll(nullptr); c = DxvkCsChunkRef(); return ++up.seq; }
void DxvkCsThread::synchronize(uint64_t s) { up.add("synchronize %llx", (unsigned long long)s); }
void D3D9Initializer::NotifyContextFlush() { }
}
