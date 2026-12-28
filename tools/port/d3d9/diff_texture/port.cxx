// The port's side. See up.cpp, which it mirrors.
#include <core/config>
#include <com/include.hxx>
#include <d3d9/buffer.hxx>
#include <d3d9/device.hxx>
#include <d3d9/format_helpers.hxx>
#include <d3d9/initializer.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <swtor-vk/context.hxx>
#include "shared.h"
extern const void* const portDeviceTable[] __asm__("??_7D3D9DeviceEx@swvk@_1@dakt@@6B@");
DAKTLIB_BEGIN_NAMESPACE_SWVK

struct Port final : Side {
  using Texture = D3D9CommonTexture;
#include "body.inl"
  SwvkDevice* v = nullptr;
  static Texture* common(IUnknown* x, int kind) { switch (kind) { case Tex2D: return getCommonTexture(static_cast<IDirect3DTexture9*>(x)); case TexCube: return getCommonTexture(static_cast<IDirect3DCubeTexture9*>(x)); case TexVolume: return getCommonTexture(static_cast<IDirect3DVolumeTexture9*>(x)); } return getSurface(static_cast<IDirect3DSurface9*>(x))->getCommonTexture(); }
  void begin(const Opts& p) override {
    opts = p; seq = 0; ids.clear(); d = static_cast<D3D9DeviceEx*>(zeroed(sizeof(D3D9DeviceEx))); *reinterpret_cast<const void* const**>(d) = portDeviceTable; d->m_ref_count = 1000; d->m_ref_private = 1;
    v = static_cast<SwvkDevice*>(zeroed(sizeof(SwvkDevice))); v->m_ref_count = 1000; for (auto& t : targets) t = { -1, 0 }; for (auto& b : bound) b = nullptr;
    auto* a = static_cast<D3D9Adapter*>(zeroed(sizeof(D3D9Adapter))); auto& t = a->m_formats; a->m_is_extended = p.extended;
    t.m_is_extended = p.extended; t.m_d24s8_support = p.d24s8; t.m_d16s8_support = p.d16s8; t.m_df_support = p.df; t.m_x4r4g4b4_support = p.x4r4g4b4; t.m_d16_lockable_support = p.d16lockable; t.m_d32f_lockable_support = p.d32flockable; t.m_d24fs8_support = p.d24fs8;
    auto& l = a->m_capabilities.m_properties.core.properties.limits; l.framebufferColorSampleCounts = p.color; l.framebufferDepthSampleCounts = p.depth;
    auto& q = d->m_options; q.disableA8Rt = p.disableA8; q.supportCubeDepthFormats = p.cubeDepth; q.memoryTrackTest = p.trackMemory;
    d->m_adapter = a; d->m_behavior_flags = D3DCREATE_HARDWARE_VERTEXPROCESSING; d->m_available_memory = 100ll << 20;
    new (&d->m_device) Rc<SwvkDevice>(v); new (&d->m_multithread) sync::ScopedDeviceLock(p.multithreaded);
    new (&d->m_staging_buffer) SwvkStagingBuffer(d->m_device, D3D9DeviceEx::kStagingBufferSize);
    new (&d->m_staging_buffer_fence) Rc<sync::Fence>(makeRc<sync::Fence>()); new (&d->m_submission_fence) Rc<sync::Fence>(makeRc<sync::Fence>());
    new (&d->m_cs_chunk_pool) SwvkCsChunkPool(); new (&d->m_cs_chunk) SwvkCsChunkRef(d->allocCsChunk());
    new (&d->m_flush_tracker) GpuFlushTracker(p.explicitFlush ? GpuFlushType::kExplicitFlush : GpuFlushType::kImplicitWeakHint);
    new (&d->m_initializer) D3D9Initializer(*d);
  }
  void end() override {
    sync(); complete(); for (usize i = 0; i < o.size(); i++) destroy(int(i)); o.clear(); sync();
    add("end losable %d device %u %u", losable(), d->m_ref_count.load(), d->m_ref_private.load());
    d->m_initializer.~D3D9Initializer(); d->m_cs_chunk = SwvkCsChunkRef(); d->m_cs_chunk_pool.~SwvkCsChunkPool(); d->m_staging_buffer_fence = nullptr; d->m_submission_fence = nullptr;
    for (void* m : memory) free(m); memory.clear();
  }
  int losable() { return int(d->getLosableCounter()); }
  void* data(int i, int s) { return o[i].texture->getData(s); }
  int sub(int i, int f, int l) { return o[i].texture->calcSubresource(f, l); }
  uint64t levelSize(int i, int s) { return o[i].texture->getSubresourceSize(s); }
  void counts(int i) { auto& x = o[i]; auto log = [&](auto* t) { add("references %u %u device %u %u", t->m_ref_count.load(), t->m_ref_private.load(), d->m_ref_count.load(), d->m_ref_private.load()); };
    switch (x.desc.kind) { case Tex2D: log(static_cast<D3D9Texture2D*>(base(i))); break; case TexCube: log(static_cast<D3D9TextureCube*>(base(i))); break; case TexVolume: log(static_cast<D3D9Texture3D*>(base(i))); break; default: log(static_cast<D3D9Surface*>(static_cast<IDirect3DSurface9*>(x.object))); } }
  void bind(int s, int i) override { auto* n = i < 0 ? nullptr : base(i); d->m_state.textures[s].set(n); bound[s] = n; auto& t = d->m_texture_slot_tracking; uint32t b = 1u << s; t.bound &= ~b; t.needsUpload &= ~b; t.needsMipGen &= ~b; t.textureDirty |= b;
    if (n) { t.bound |= b; if (o[i].texture->needsAnyUpload()) t.needsUpload |= b; if (o[i].texture->needsMipGen()) t.needsMipGen |= b; } }
  void target(int s, int i, int f, int l) override { auto* n = i < 0 ? nullptr : surface(i, f, l); auto* c = static_cast<D3D9Surface*>(n); if (s < 4) d->m_state.renderTargets[s] = c; else d->m_state.depthStencil = c; targets[s] = { n ? i : -1, 0 }; if (n) n->Release(); }
  void draw(uint32t m) override { d->uploadManagedTextures(m & d->m_texture_slot_tracking.needsUpload); d->generateTextureMips(m & d->m_texture_slot_tracking.needsMipGen); }
  void setScene(bool s) override { d->m_in_scene = s; }
  void lost(int s) { d->m_device_lost_state = D3D9DeviceLostState(s); }
  void views(int i, int f, int l) override { auto* s = surface(i, f, l); if (!s) return; auto* c = static_cast<D3D9Surface*>(s); auto& t = *o[i].texture; if (t.getImage() != nullptr) { if (t.isDepthStencil()) for (bool w : {false, true}) add("depth view %d", id(c->getDepthStencilView(w).ptr())); else if (t.isRenderTarget()) for (bool w : {false, true}) add("target view %d", id(c->getRenderTargetView(w).ptr())); } s->Release(); }
  void use(int i, bool w) override { auto& b = o[i].texture->getBuffer(); if (b != nullptr) { b->acquire(w ? SwvkAccess::kWrite : SwvkAccess::kRead); o[i].uses[w]++; } }
  void release(int i, int w) { auto& b = o[i].texture->getBuffer(); if (b != nullptr) b->release(w ? SwvkAccess::kWrite : SwvkAccess::kRead); o[i].uses[w]--; }
  void synchronize() { d->synchronizeCsThread(SwvkCsThread::kSynchronizeAll); }
  void complete() override { for (auto& s : signals) (s.first ? d->m_staging_buffer_fence : d->m_submission_fence)->signal(s.second); signals.clear(); }
  void state(int i) override { auto& t = *o[i].texture; add("state mode %d size %u buffer %d image %d locked %d gen %d filter %d levels %lu shadow %d fetch %d d32 %d planes %u", int(t.getMapMode()), t.getTotalSize(), id(t.getBuffer().ptr()), id(t.getImage().ptr()), t.isAnySubresourceLocked(), t.needsMipGen(), t.getMipFilter(), t.exposedMipLevels(), t.isShadow(), t.supportsFetch4(), t.isUpgradedToD32f(), t.getPlaneCount());
    std::string s; for (UINT k = 0; k < t.countSubresources(); k++) { s += char('0' + t.isLocked(k) + 2 * t.needsReadback(k) + 4 * t.needsUpload(k)); s += std::to_string(t.getMappingBufferSequenceNumber(k)) + "."; } add("levels %s", s.substr(0, 480).c_str());
    for (UINT k = 0; k < t.desc().arraySize; k++) { auto& b = t.getDirtyBox(k); add("box %u %u %u %u %u %u", b.Left, b.Top, b.Right, b.Bottom, b.Front, b.Back); } counts(i);
    auto& x = d->m_texture_slot_tracking; add("slots %x %x %x %x", x.bound, x.needsUpload, x.needsMipGen, x.textureDirty); }
} sw;

static Rc<SwvkResourceAllocation> allocation(VkDeviceSize size, bool map) {
  auto* a = static_cast<SwvkResourceAllocation*>(sw.zeroed(sizeof(SwvkResourceAllocation)));
  a->m_use_count = 1000; a->m_map_ptr = map ? sw.zeroed(size) : nullptr; a->m_size = size; return Rc<SwvkResourceAllocation>(a); }
static void layers(const char* n, const VkImageSubresourceLayers& l, VkOffset3D o, VkExtent3D e) { sw.add("  %s %x %u %u %u at %d %d %d size %u %u %u", n, l.aspectMask, l.mipLevel, l.baseArrayLayer, l.layerCount, o.x, o.y, o.z, e.width, e.height, e.depth); }

Logger Logger::instance(dakt::string_view{});
auto SwvkDevice::getShaderPipelineStages() const noexcept -> VkPipelineStageFlags { return 0x88; }
static dakt::optional<SwvkFormatLimits> query(const SwvkFormatQuery& q) { auto l = limits(sw.opts, q.format, q.type, q.tiling, q.usage, q.flags); sw.add("query %d %d %d %x %x", q.format, q.type, q.tiling, q.usage, q.flags); if (!l.ok) return dakt::nullopt; SwvkFormatLimits r = {}; r.maxExtent = { l.w, l.h, l.d }; r.maxMipLevels = l.levels; r.maxArrayLayers = l.layers; r.sampleCounts = l.samples; return r; }
auto SwvkAdapter::getFormatLimits(const SwvkFormatQuery& q) const -> dakt::optional<SwvkFormatLimits> { return query(q); }
Rc<SwvkImage> SwvkDevice::createImage(const SwvkImageCreateInfo& i, VkMemoryPropertyFlags m) {
  auto* b = static_cast<SwvkImage*>(sw.zeroed(sizeof(SwvkImage))); b->m_use_count = 1000; b->m_info = i; b->m_info.debugName = nullptr;
  VkDeviceSize n = VkDeviceSize(i.extent.width) * i.extent.height * i.extent.depth * i.numLayers * i.sampleCount; new (&b->m_storage) Rc<SwvkResourceAllocation>(allocation(n, false)); auto& w = i.viewFormats;
  sw.add("image %d type %d format %d flags %x samples %d %ux%ux%u layers %u levels %u usage %x stages %x access %x tiling %d layout %d initial %d shared %d formats %u %d %d memory %x", sw.id(b), i.type, i.format, i.flags, i.sampleCount, i.extent.width, i.extent.height, i.extent.depth, i.numLayers, i.mipLevels, i.usage, i.stages, i.access, i.tiling, i.layout, i.initialLayout, i.shared, unsigned(w.size()), w.size() ? w[0] : 0, w.size() ? w[1] : 0, m);
  return Rc<SwvkImage>(b); }
Rc<SwvkImageView> SwvkImage::createView(const SwvkImageViewKey& k) { auto* w = static_cast<SwvkImageView*>(sw.zeroed(sizeof(SwvkImageView))); w->m_image = this; w->m_key = k;
  sw.add("view %d of %d type %d usage %x format %d layout %d aspects %x mismatch %d mips %u %u layers %u %u swizzle %x", sw.id(w), sw.id(this), k.viewType, k.usage, k.format, k.layout, k.aspects, k.allowTypeMismatch, k.mipIndex, k.mipCount, k.layerIndex, k.layerCount, k.packedSwizzle); return Rc<SwvkImageView>(w); }
Rc<SwvkBuffer> SwvkDevice::createBuffer(const SwvkBufferCreateInfo& i, VkMemoryPropertyFlags m) {
  auto* b = static_cast<SwvkBuffer*>(sw.zeroed(sizeof(SwvkBuffer)));
  sw.add("buffer %d size %llu usage %x stages %x access %x flags %x memory %x", sw.id(b), (unsigned long long)i.size, i.usage, i.stages, i.access, i.flags, m);
  b->m_use_count = 1000; b->m_info = i; b->m_info.debugName = nullptr; b->m_properties = m; new (&b->m_storage) Rc<SwvkResourceAllocation>(allocation(i.size, true)); b->m_buffer_info.mapPtr = b->m_storage->m_map_ptr;
  Side::paint(b->m_buffer_info.mapPtr, i.size, 5); return Rc<SwvkBuffer>(b); }
void SwvkDevice::waitForFence(sync::Fence&, uint64t n) { sw.add("wait fence %llu", (unsigned long long)n); sw.sync(); sw.complete(); }
void SwvkDevice::waitForResource(const SwvkPagedResource& r, SwvkAccess a) { sw.add("wait resource %d", int(a)); for (usize i = 0; i < sw.o.size(); i++) if (sw.o[i].texture && sw.o[i].texture->getBuffer().ptr() == &r) for (int w : {0, 1}) while (sw.o[i].uses[w]) sw.release(int(i), w); }
void SwvkContext::initImage(const Rc<SwvkImage>& i, VkImageLayout l) { sw.add("init image %d %d", sw.id(i.ptr()), l); }
void SwvkContext::initBuffer(const Rc<SwvkBuffer>& b) { sw.add("init buffer %d", sw.id(b.ptr())); }
void SwvkContext::copyBufferToImage(const Rc<SwvkImage>& i, const VkImageSubresourceLayers& l, VkOffset3D o, VkExtent3D e, const Rc<SwvkBuffer>& b, VkDeviceSize f, VkDeviceSize r, VkDeviceSize s, VkFormat p) {
  auto* q = lookupFormatInfo(i->info().format); auto c = util::computeBlockCount(e, q->blockSize); uint64t n = uint64t(c.width) * c.height * c.depth * q->elementSize;
  sw.add("upload to %d align %llu %llu packed %d data %llx", sw.id(i.ptr()), (unsigned long long)r, (unsigned long long)s, p, (unsigned long long)Side::hash(b->mapPtr(f), n)); layers("to", l, o, e); }
void SwvkContext::copyImageToBuffer(const Rc<SwvkBuffer>& b, VkDeviceSize f, VkDeviceSize r, VkDeviceSize s, VkFormat p, const Rc<SwvkImage>& i, const VkImageSubresourceLayers& l, VkOffset3D o, VkExtent3D e) {
  auto* q = lookupFormatInfo(i->info().format); auto c = util::computeBlockCount(e, q->blockSize); uint64t w = align(uint64t(c.width) * (p ? lookupFormatInfo(p)->elementSize : q->elementSize), 4), n = std::min<uint64t>(w * c.height * c.depth, b->info().size - f);
  sw.add("download from %d to %d +%llu align %llu %llu packed %d", sw.id(i.ptr()), sw.id(b.ptr()), (unsigned long long)f, (unsigned long long)r, (unsigned long long)s, p); layers("from", l, o, e); Side::paint(b->mapPtr(f), n, l.mipLevel * 31 + l.baseArrayLayer); }
void SwvkContext::copyImage(const Rc<SwvkImage>& a, const VkImageSubresourceLayers& al, VkOffset3D ao, const Rc<SwvkImage>& b, const VkImageSubresourceLayers& bl, VkOffset3D bo, VkExtent3D e) { sw.add("copy %d to %d", sw.id(b.ptr()), sw.id(a.ptr())); layers("to", al, ao, e); layers("from", bl, bo, e); }
void SwvkContext::resolveImage(const Rc<SwvkImage>& a, const Rc<SwvkImage>& b, const VkImageResolve& r, VkFormat f, VkResolveModeFlagBits m, VkResolveModeFlagBits s, uint32t n, uint32t) { sw.add("resolve %d to %d format %d modes %d %d sample %u", sw.id(b.ptr()), sw.id(a.ptr()), f, m, s, n); layers("to", r.dstSubresource, r.dstOffset, r.extent); layers("from", r.srcSubresource, r.srcOffset, r.extent); }
void SwvkContext::blitImageView(const Rc<SwvkImageView>& a, dakt::span<const VkOffset3D, 2U> ao, const Rc<SwvkImageView>& b, dakt::span<const VkOffset3D, 2U> bo, VkFilter f) { sw.add("blit %d to %d filter %d format %d to %d", sw.id(b.ptr()), sw.id(a.ptr()), f, b->m_key.format, a->m_key.format); for (auto p : { ao, bo }) sw.add("  %d %d %d to %d %d %d", p[0].x, p[0].y, p[0].z, p[1].x, p[1].y, p[1].z); }
void SwvkContext::generateMipmaps(const Rc<SwvkImageView>& a, VkFilter f) { sw.add("mips %d filter %d", sw.id(a.ptr()), f); }
bool SwvkContext::ensureImageCompatibility(const Rc<SwvkImage>& i, const SwvkImageUsageInfo& u) { sw.add("ensure %d flags %x usage %x stages %x access %x layout %d formats %u", sw.id(i.ptr()), u.flags, u.usage, u.stages, u.access, u.layout, unsigned(u.viewFormats.size())); return true; }
void SwvkContext::clearRenderTarget(const SwvkAttachment& a, VkImageAspectFlags c, VkClearValue v, VkImageAspectFlags x) { sw.add("clear %d %x %x %x %x %x %x", sw.id(a.view.ptr()), c, v.color.uint32[0], v.color.uint32[1], v.color.uint32[2], v.color.uint32[3], x); }
void SwvkContext::clearImageView(const Rc<SwvkImageView>& a, VkOffset3D o, VkExtent3D e, VkImageAspectFlags c, VkClearValue v) { sw.add("clear part %d %d %d %d %u %u %u %x %x %x %x %x", sw.id(a.ptr()), o.x, o.y, o.z, e.width, e.height, e.depth, c, v.color.uint32[0], v.color.uint32[1], v.color.uint32[2], v.color.uint32[3]); }
Rc<SwvkCommandList> SwvkContext::beginExternalRendering() { return nullptr; }
bool D3D9FormatHelper::prepare(D3D9ConversionFormat) { return true; }
void D3D9FormatHelper::convertFormat(SwvkCommandList&, const D3D9ConversionFormatInfo& c, const Rc<SwvkImage>& i, const VkImageSubresourceLayers& l, const SwvkBufferSlice& s) const { sw.add("convert %d %d to %d data %llu %llx", int(c.formatType), c.format, sw.id(i.ptr()), (unsigned long long)s.length(), (unsigned long long)Side::hash(s.mapPtr(0), s.length())); layers("to", l, {}, {}); }
void SwvkContext::signal(const Rc<sync::Signal>& s, uint64t n) { sw.signals.push_back({s.ptr() == sw.d->m_staging_buffer_fence.ptr(), n}); }
void SwvkContext::flushCommandList(const VkDebugUtilsLabelEXT*, uint64t id) { sw.add("submit %llu", (unsigned long long)id); }
uint64t SwvkCsThread::dispatchChunk(SwvkCsChunkRef&& c) { sw.add("chunk"); c->executeAll(nullptr); c = SwvkCsChunkRef(); return ++sw.seq; }
void SwvkCsThread::injectChunk(SwvkCsChunkRef&& c) { sw.add("injected chunk"); c->executeAll(nullptr); c = SwvkCsChunkRef(); }
void SwvkCsThread::synchronize(uint64t s) { sw.add("synchronize %llx", (unsigned long long)s); }
DAKTLIB_END_NAMESPACE_SWVK
Side& port() { return dakt::swvk::sw; }
