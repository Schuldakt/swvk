// Upstream side: the unmodified d3d9_device.cpp and the files of textures and buffers, on a device
// made of zeroed memory with the members that they need. The backend is a stand-in that writes a log.
// Compiled with -fno-access-control.
#include "d3d9/d3d9_device.h"
#include "d3d9/d3d9_texture.h"
#include "d3d9/d3d9_buffer.h"
#include "d3d9/d3d9_initializer.h"
#include "d3d9/d3d9_format_helpers.h"
#include "shared.h"
using namespace dxvk;
extern const void* const upDeviceTable[] __asm__("??_7D3D9DeviceEx@dxvk@@6B@");

struct Up final : Side {
  using Texture = D3D9CommonTexture;
#include "body.inl"
  DxvkDevice* v = nullptr;
  static Texture* common(IUnknown* x, int kind) { switch (kind) { case Tex2D: return static_cast<D3D9Texture2D*>(static_cast<IDirect3DTexture9*>(x))->GetCommonTexture(); case TexCube: return static_cast<D3D9TextureCube*>(static_cast<IDirect3DCubeTexture9*>(x))->GetCommonTexture(); case TexVolume: return static_cast<D3D9Texture3D*>(static_cast<IDirect3DVolumeTexture9*>(x))->GetCommonTexture(); } return static_cast<D3D9Surface*>(static_cast<IDirect3DSurface9*>(x))->GetCommonTexture(); }
  void begin(const Opts& p) override {
    opts = p; seq = 0; ids.clear(); d = static_cast<D3D9DeviceEx*>(zeroed(sizeof(D3D9DeviceEx))); *reinterpret_cast<const void* const**>(d) = upDeviceTable; d->m_refCount = 1000; d->m_refPrivate = 1;
    v = static_cast<DxvkDevice*>(zeroed(sizeof(DxvkDevice))); v->m_refCount = 1000; for (auto& t : targets) t = { -1, 0 }; for (auto& b : bound) b = nullptr;
    auto* a = static_cast<D3D9Adapter*>(zeroed(sizeof(D3D9Adapter))); auto* t = static_cast<D3D9VkFormatTable*>(zeroed(sizeof(D3D9VkFormatTable)));
    t->m_isExtended = p.extended; t->m_d24s8Support = p.d24s8; t->m_d16s8Support = p.d16s8; t->m_dfSupport = p.df; t->m_x4r4g4b4Support = p.x4r4g4b4; t->m_d16lockableSupport = p.d16lockable; t->m_d32flockableSupport = p.d32flockable; t->m_d24fs8Support = p.d24fs8;
    *reinterpret_cast<D3D9VkFormatTable**>(&a->m_d3d9Formats) = t; auto& l = a->m_caps.m_properties.core.properties.limits; l.framebufferColorSampleCounts = p.color; l.framebufferDepthSampleCounts = p.depth;
    auto& q = d->m_d3d9Options; q.disableA8RT = p.disableA8; q.supportCubeDepthFormats = p.cubeDepth; q.memoryTrackTest = p.trackMemory;
    d->m_adapter = a; d->m_behaviorFlags = D3DCREATE_HARDWARE_VERTEXPROCESSING; if (p.extended) d->m_d3dCompatibility.set(D3DCompatibility::D3D9Ex);
    d->m_availableMemory = 100ll << 20;
    new (&d->m_dxvkDevice) Rc<DxvkDevice>(v); new (&d->m_multithread) D3D9Multithread(p.multithreaded);
    new (&d->m_stagingBuffer) DxvkStagingBuffer(v, D3D9DeviceEx::StagingBufferSize);
    new (&d->m_stagingBufferFence) Rc<sync::Fence>(new sync::Fence()); new (&d->m_submissionFence) Rc<sync::Fence>(new sync::Fence());
    new (&d->m_csChunkPool) DxvkCsChunkPool(); new (&d->m_csChunk) DxvkCsChunkRef(d->AllocCsChunk());
    new (&d->m_flushTracker) GpuFlushTracker(p.explicitFlush ? GpuFlushType::ExplicitFlush : GpuFlushType::ImplicitWeakHint);
    d->m_initializer = new D3D9Initializer(d); d->m_converter = static_cast<D3D9FormatHelper*>(zeroed(sizeof(D3D9FormatHelper)));
  }
  void end() override {
    sync(); complete(); for (size_t i = 0; i < o.size(); i++) destroy(int(i)); o.clear(); sync();
    add("end losable %d device %u %u", losable(), d->m_refCount.load(), d->m_refPrivate.load());
    delete d->m_initializer; d->m_csChunk = DxvkCsChunkRef(); d->m_csChunkPool.~DxvkCsChunkPool(); d->m_stagingBufferFence = nullptr; d->m_submissionFence = nullptr;
    for (void* m : memory) free(m); memory.clear();
  }
  int losable() { return int(d->m_losableResourceCounter.load()); }
  void* data(int i, int s) { return o[i].texture->GetData(s); }
  int sub(int i, int f, int l) { return o[i].texture->CalcSubresource(f, l); }
  uint64_t levelSize(int i, int s) { return o[i].texture->GetSubresourceSize(s); }
  void counts(int i) { auto& x = o[i]; auto log = [&](auto* t) { add("references %u %u device %u %u", t->m_refCount.load(), t->m_refPrivate.load(), d->m_refCount.load(), d->m_refPrivate.load()); };
    switch (x.desc.kind) { case Tex2D: log(static_cast<D3D9Texture2D*>(base(i))); break; case TexCube: log(static_cast<D3D9TextureCube*>(base(i))); break; case TexVolume: log(static_cast<D3D9Texture3D*>(base(i))); break; default: log(static_cast<D3D9Surface*>(static_cast<IDirect3DSurface9*>(x.object))); } }
  void bind(int s, int i) override { auto* n = i < 0 ? nullptr : base(i); TextureChangePrivate(d->m_state.textures[s], n); bound[s] = n; auto& t = d->m_textureSlotTracking; uint32_t b = 1u << s; t.bound &= ~b; t.needsUpload &= ~b; t.needsMipGen &= ~b; t.textureDirty |= b;
    if (n) { t.bound |= b; if (o[i].texture->NeedsAnyUpload()) t.needsUpload |= b; if (o[i].texture->NeedsMipGen()) t.needsMipGen |= b; } }
  void target(int s, int i, int f, int l) override { auto* n = i < 0 ? nullptr : surface(i, f, l); auto* c = static_cast<D3D9Surface*>(n); if (s < 4) d->m_state.renderTargets[s] = c; else d->m_state.depthStencil = c; targets[s] = { n ? i : -1, 0 }; if (n) n->Release(); }
  void draw(uint32_t m) override { d->UploadManagedTextures(m & d->m_textureSlotTracking.needsUpload); d->GenerateTextureMips(m & d->m_textureSlotTracking.needsMipGen); }
  void setScene(bool s) override { d->m_inScene = s; }
  void lost(int s) { d->m_deviceLostState = D3D9DeviceLostState(s); }
  void views(int i, int f, int l) override { auto* s = surface(i, f, l); if (!s) return; auto* c = static_cast<D3D9Surface*>(s); auto& t = *o[i].texture; if (t.GetImage() != nullptr) { if (t.IsDepthStencil()) for (bool w : {false, true}) add("depth view %d", id(c->GetDepthStencilView(w).ptr())); else if (t.IsRenderTarget()) for (bool w : {false, true}) add("target view %d", id(c->GetRenderTargetView(w).ptr())); } s->Release(); }
  void use(int i, bool w) override { auto& b = o[i].texture->GetBuffer(); if (b != nullptr) { b->acquire(w ? DxvkAccess::Write : DxvkAccess::Read); o[i].uses[w]++; } }
  void release(int i, int w) { auto& b = o[i].texture->GetBuffer(); if (b != nullptr) b->release(w ? DxvkAccess::Write : DxvkAccess::Read); o[i].uses[w]--; }
  void synchronize() { d->SynchronizeCsThread(DxvkCsThread::SynchronizeAll); }
  void complete() override { for (auto& s : signals) (s.first ? d->m_stagingBufferFence : d->m_submissionFence)->signal(s.second); signals.clear(); }
  void state(int i) override { auto& t = *o[i].texture; add("state mode %d size %u buffer %d image %d locked %d gen %d filter %d levels %lu shadow %d fetch %d d32 %d planes %u", t.GetMapMode(), t.GetTotalSize(), id(t.GetBuffer().ptr()), id(t.GetImage().ptr()), t.IsAnySubresourceLocked(), t.NeedsMipGen(), t.GetMipFilter(), t.ExposedMipLevels(), t.IsShadow(), t.SupportsFetch4(), t.IsUpgradedToD32f(), t.GetPlaneCount());
    std::string s; for (UINT k = 0; k < t.CountSubresources(); k++) { s += char('0' + t.GetLocked(k) + 2 * t.NeedsReadback(k) + 4 * t.NeedsUpload(k)); s += std::to_string(t.GetMappingBufferSequenceNumber(k)) + "."; } add("levels %s", s.substr(0, 480).c_str());
    for (UINT k = 0; k < t.Desc()->ArraySize; k++) { auto& b = t.GetDirtyBox(k); add("box %u %u %u %u %u %u", b.Left, b.Top, b.Right, b.Bottom, b.Front, b.Back); } counts(i);
    auto& x = d->m_textureSlotTracking; add("slots %x %x %x %x", x.bound, x.needsUpload, x.needsMipGen, x.textureDirty); }
} up;
Side& upstream() { return up; }

static Rc<DxvkResourceAllocation> allocation(VkDeviceSize size, bool map) {
  auto* a = static_cast<DxvkResourceAllocation*>(up.zeroed(sizeof(DxvkResourceAllocation)));
  a->m_useCount = 1000; a->m_mapPtr = map ? up.zeroed(size) : nullptr; a->m_size = size; return a; }
static void layers(const char* n, const VkImageSubresourceLayers& l, VkOffset3D o, VkExtent3D e) { up.add("  %s %x %u %u %u at %d %d %d size %u %u %u", n, l.aspectMask, l.mipLevel, l.baseArrayLayer, l.layerCount, o.x, o.y, o.z, e.width, e.height, e.depth); }

namespace dxvk {
Logger Logger::s_instance("");
VkPipelineStageFlags DxvkDevice::getShaderPipelineStages() const { return 0x88; }
std::optional<DxvkFormatLimits> DxvkAdapter::getFormatLimits(const DxvkFormatQuery& q) const { auto l = limits(up.opts, q.format, q.type, q.tiling, q.usage, q.flags); up.add("query %d %d %d %x %x", q.format, q.type, q.tiling, q.usage, q.flags); if (!l.ok) return std::nullopt; DxvkFormatLimits r = {}; r.maxExtent = { l.w, l.h, l.d }; r.maxMipLevels = l.levels; r.maxArrayLayers = l.layers; r.sampleCounts = l.samples; return r; }
Rc<DxvkImage> DxvkDevice::createImage(const DxvkImageCreateInfo& i, VkMemoryPropertyFlags m) {
  auto* b = static_cast<DxvkImage*>(up.zeroed(sizeof(DxvkImage))); b->m_useCount = 1000; b->m_info = i; b->m_info.debugName = nullptr;
  VkDeviceSize n = VkDeviceSize(i.extent.width) * i.extent.height * i.extent.depth * i.numLayers * i.sampleCount; new (&b->m_storage) Rc<DxvkResourceAllocation>(allocation(n, false));
  up.add("image %d type %d format %d flags %x samples %d %ux%ux%u layers %u levels %u usage %x stages %x access %x tiling %d layout %d initial %d shared %d formats %u %d %d memory %x", up.id(b), i.type, i.format, i.flags, i.sampleCount, i.extent.width, i.extent.height, i.extent.depth, i.numLayers, i.mipLevels, i.usage, i.stages, i.access, i.tiling, i.layout, i.initialLayout, i.shared, i.viewFormatCount, i.viewFormatCount ? i.viewFormats[0] : 0, i.viewFormatCount ? i.viewFormats[1] : 0, m);
  return b; }
Rc<DxvkImageView> DxvkImage::createView(const DxvkImageViewKey& k) { auto* w = static_cast<DxvkImageView*>(up.zeroed(sizeof(DxvkImageView))); w->m_image = this; w->m_key = k;
  up.add("view %d of %d type %d usage %x format %d layout %d aspects %x mismatch %d mips %u %u layers %u %u swizzle %x", up.id(w), up.id(this), k.viewType, k.usage, k.format, k.layout, k.aspects, k.allowTypeMismatch, k.mipIndex, k.mipCount, k.layerIndex, k.layerCount, k.packedSwizzle); return w; }
Rc<DxvkBuffer> DxvkDevice::createBuffer(const DxvkBufferCreateInfo& i, VkMemoryPropertyFlags m) {
  auto* b = static_cast<DxvkBuffer*>(up.zeroed(sizeof(DxvkBuffer)));
  up.add("buffer %d size %llu usage %x stages %x access %x flags %x memory %x", up.id(b), (unsigned long long)i.size, i.usage, i.stages, i.access, i.flags, m);
  b->m_useCount = 1000; b->m_info = i; b->m_info.debugName = nullptr; b->m_properties = m; new (&b->m_storage) Rc<DxvkResourceAllocation>(allocation(i.size, true)); b->m_bufferInfo.mapPtr = b->m_storage->m_mapPtr;
  Side::paint(b->m_bufferInfo.mapPtr, i.size, 5); return b; }
void DxvkDevice::waitForFence(sync::Fence&, uint64_t n) { up.add("wait fence %llu", (unsigned long long)n); up.sync(); up.complete(); }
void DxvkDevice::waitForResource(const DxvkPagedResource& r, DxvkAccess a) { up.add("wait resource %d", int(a)); for (size_t i = 0; i < up.o.size(); i++) if (up.o[i].texture && up.o[i].texture->GetBuffer().ptr() == &r) for (int w : {0, 1}) while (up.o[i].uses[w]) up.release(int(i), w); }
void DxvkContext::initImage(const Rc<DxvkImage>& i, VkImageLayout l) { up.add("init image %d %d", up.id(i.ptr()), l); }
void DxvkContext::initBuffer(const Rc<DxvkBuffer>& b) { up.add("init buffer %d", up.id(b.ptr())); }
void DxvkContext::copyBufferToImage(const Rc<DxvkImage>& i, VkImageSubresourceLayers l, VkOffset3D o, VkExtent3D e, const Rc<DxvkBuffer>& b, VkDeviceSize f, VkDeviceSize r, VkDeviceSize s, VkFormat p) {
  auto* q = lookupFormatInfo(i->info().format); auto c = util::computeBlockCount(e, q->blockSize); uint64_t n = uint64_t(c.width) * c.height * c.depth * q->elementSize;
  up.add("upload to %d align %llu %llu packed %d data %llx", up.id(i.ptr()), (unsigned long long)r, (unsigned long long)s, p, (unsigned long long)Side::hash(b->mapPtr(f), n)); layers("to", l, o, e); }
void DxvkContext::copyImageToBuffer(const Rc<DxvkBuffer>& b, VkDeviceSize f, VkDeviceSize r, VkDeviceSize s, VkFormat p, const Rc<DxvkImage>& i, VkImageSubresourceLayers l, VkOffset3D o, VkExtent3D e) {
  auto* q = lookupFormatInfo(i->info().format); auto c = util::computeBlockCount(e, q->blockSize); uint64_t w = align(uint64_t(c.width) * (p ? lookupFormatInfo(p)->elementSize : q->elementSize), 4), n = std::min<uint64_t>(w * c.height * c.depth, b->info().size - f);
  up.add("download from %d to %d +%llu align %llu %llu packed %d", up.id(i.ptr()), up.id(b.ptr()), (unsigned long long)f, (unsigned long long)r, (unsigned long long)s, p); layers("from", l, o, e); Side::paint(b->mapPtr(f), n, l.mipLevel * 31 + l.baseArrayLayer); }
void DxvkContext::copyImage(const Rc<DxvkImage>& a, VkImageSubresourceLayers al, VkOffset3D ao, const Rc<DxvkImage>& b, VkImageSubresourceLayers bl, VkOffset3D bo, VkExtent3D e) { up.add("copy %d to %d", up.id(b.ptr()), up.id(a.ptr())); layers("to", al, ao, e); layers("from", bl, bo, e); }
// The port averages linear light in the 8-bit formats on purpose, where upstream averages stored values. This
// is the rule for that, written down once more: what upstream records is logged as what the port has to record.
// Some converted formats, such as X8L8V8U8, use the same Vulkan formats but cannot have sRGB views.
static VkFormat linearLight(const DxvkImage* i, VkFormat f) { if (!(i->m_info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) return f; if (f == VK_FORMAT_B8G8R8A8_UNORM) return VK_FORMAT_B8G8R8A8_SRGB; if (f == VK_FORMAT_R8G8B8A8_UNORM) return VK_FORMAT_R8G8B8A8_SRGB; return f; }
void DxvkContext::resolveImage(const Rc<DxvkImage>& a, const Rc<DxvkImage>& b, const VkImageResolve& r, VkFormat f, VkResolveModeFlagBits m, VkResolveModeFlagBits s) { if (m == VK_RESOLVE_MODE_AVERAGE_BIT && linearLight(b.ptr(), f) != f) { f = linearLight(b.ptr(), f); intendedResolves++; }
  // StretchRect takes one sample of depth and stencil in the port, as Microsoft's, where upstream averages depth
  uint32_t n = 0; if (m == VK_RESOLVE_MODE_AVERAGE_BIT && (r.srcSubresource.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT)) { m = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT; auto c = b->info().sampleCount; n = c == VK_SAMPLE_COUNT_4_BIT ? 3 : c == VK_SAMPLE_COUNT_8_BIT ? 6 : 0; intendedDepth++; }
  up.add("resolve %d to %d format %d modes %d %d sample %u", up.id(b.ptr()), up.id(a.ptr()), f, m, s, n); layers("to", r.dstSubresource, r.dstOffset, r.extent); layers("from", r.srcSubresource, r.srcOffset, r.extent); }
void DxvkContext::blitImageView(const Rc<DxvkImageView>& a, const VkOffset3D* ao, const Rc<DxvkImageView>& b, const VkOffset3D* bo, VkFilter f) {
  VkFormat to = a->m_key.format, from = b->m_key.format; auto size = [](const VkOffset3D* o) { return std::pair(std::abs(o[1].x - o[0].x), std::abs(o[1].y - o[0].y)); };
  if (b->m_image->m_info.sampleCount != VK_SAMPLE_COUNT_1_BIT && a->m_image->m_info.sampleCount == VK_SAMPLE_COUNT_1_BIT && size(ao) == size(bo) && linearLight(a->m_image, to) != to && linearLight(b->m_image, from) != from) { to = linearLight(a->m_image, to); from = linearLight(b->m_image, from); intendedBlits++; }
  up.add("blit %d to %d filter %d format %d to %d", up.id(b.ptr()), up.id(a.ptr()), f, from, to); for (auto* p : { ao, bo }) up.add("  %d %d %d to %d %d %d", p[0].x, p[0].y, p[0].z, p[1].x, p[1].y, p[1].z); }
void DxvkContext::generateMipmaps(const Rc<DxvkImageView>& a, VkFilter f) { up.add("mips %d filter %d", up.id(a.ptr()), f); }
bool DxvkContext::ensureImageCompatibility(const Rc<DxvkImage>& i, const DxvkImageUsageInfo& u) { up.add("ensure %d flags %x usage %x stages %x access %x layout %d formats %u", up.id(i.ptr()), u.flags, u.usage, u.stages, u.access, u.layout, u.viewFormatCount); return true; }
void DxvkContext::clearRenderTarget(const DxvkAttachment& a, VkImageAspectFlags c, VkClearValue v, VkImageAspectFlags x) { up.add("clear %d %x %x %x %x %x %x", up.id(a.view.ptr()), c, v.color.uint32[0], v.color.uint32[1], v.color.uint32[2], v.color.uint32[3], x); }
void DxvkContext::clearImageView(const Rc<DxvkImageView>& a, VkOffset3D o, VkExtent3D e, VkImageAspectFlags c, VkClearValue v) { up.add("clear part %d %d %d %d %u %u %u %x %x %x %x %x", up.id(a.ptr()), o.x, o.y, o.z, e.width, e.height, e.depth, c, v.color.uint32[0], v.color.uint32[1], v.color.uint32[2], v.color.uint32[3]); }
Rc<DxvkCommandList> DxvkContext::beginExternalRendering() { return nullptr; }
void D3D9FormatHelper::ConvertFormat(const Rc<DxvkCommandList>&, D3D9_CONVERSION_FORMAT_INFO c, const Rc<DxvkImage>& i, VkImageSubresourceLayers l, const DxvkBufferSlice& s) { up.add("convert %d %d to %d data %llu %llx", c.FormatType, c.Format, up.id(i.ptr()), (unsigned long long)s.length(), (unsigned long long)Side::hash(s.mapPtr(0), s.length())); layers("to", l, {}, {}); }
void DxvkContext::signal(const Rc<sync::Signal>& s, uint64_t n) { up.signals.push_back({s.ptr() == up.d->m_stagingBufferFence.ptr(), n}); }
void DxvkContext::flushCommandList(const VkDebugUtilsLabelEXT*, uint64_t id) { up.add("submit %llu", (unsigned long long)id); }
uint64_t DxvkCsThread::dispatchChunk(DxvkCsChunkRef&& c) { up.add("chunk"); c->executeAll(nullptr); c = DxvkCsChunkRef(); return ++up.seq; }
void DxvkCsThread::injectChunk(DxvkCsQueue, DxvkCsChunkRef&& c, bool) { up.add("injected chunk"); c->executeAll(nullptr); c = DxvkCsChunkRef(); }
void DxvkCsThread::synchronize(uint64_t s) { up.add("synchronize %llx", (unsigned long long)s); }
}
