// The port's side. See up.cpp, which it mirrors.
#include <core/config>
#include <com/include.hxx>
#include <d3d9/device.hxx>
#include <d3d9/query.hxx>
#include <d3d9/stateblock.hxx>
#include <d3d9/texture.hxx>
#include <log/log.hxx>
#include <swtor-vk/context.hxx>
#include "shared.h"
DAKTLIB_BEGIN_NAMESPACE_SWVK

extern "C" const void* const portTable[] asm("??_7D3D9DeviceEx@swvk@_1@dakt@@6B@");

static TexDesc nextTexture;

struct Port final : Side {
  D3D9DeviceEx* d = nullptr; D3D9DeviceEx* other = nullptr; SwvkDevice* v = nullptr; SwvkContext* ctx = nullptr; uint64t seq = 0;
  D3D9Adapter* a = nullptr;
  std::vector<DWORD> reset[2];

  void begin(const Opts& p) override {
    seq = 0;
    for (auto** x : { &d, &other }) { *x = static_cast<D3D9DeviceEx*>(zeroed(sizeof(D3D9DeviceEx))); *reinterpret_cast<const void**>(*x) = portTable; (*x)->m_ref_count = 1000; (*x)->m_ref_private = 1000; }
    v = static_cast<SwvkDevice*>(zeroed(sizeof(SwvkDevice))); v->m_ref_count = 1000;
    ctx = static_cast<SwvkContext*>(zeroed(sizeof(SwvkContext)));
    a = static_cast<D3D9Adapter*>(zeroed(sizeof(D3D9Adapter))); a->m_identity.vendorId = p.vendor; a->m_formats.m_d24s8_support = a->m_formats.m_d16s8_support = true;
    auto& l = const_cast<SwvkDeviceInfo&>(v->m_properties); l.core.properties.limits.minUniformBufferOffsetAlignment = p.alignment; l.core.properties.limits.minStorageBufferOffsetAlignment = 16;
    l.extRobustness2.robustUniformBufferAccessSizeAlignment = 256; l.extRobustness2.robustStorageBufferAccessSizeAlignment = 4;
    l.core.properties.limits.timestampPeriod = 0.7f; l.core.properties.limits.pointSizeRange[1] = 2047.0f; l.core.properties.vendorID = p.vendor;
    l.core.properties.deviceType = p.dma ? VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU : VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    auto& f = const_cast<SwvkDeviceFeatures&>(v->m_features).extDepthBiasControl; f.depthBiasControl = p.biasControl; f.depthBiasExact = p.biasExact; f.floatRepresentation = p.biasFloat; f.leastRepresentableValueForceUnormRepresentation = p.biasUnorm;
    v->m_shader_options.flags.set(SwvkShaderCompileFlag::kSupports16BitArithmetic);
    auto& q = d->m_options; q.d3d9FloatEmulation = p.flushNan ? D3D9FloatEmulation::kEnabled : D3D9FloatEmulation::kStrict; q.shaderModel = p.shaderModel;
    q.deviceLocalConstantBuffers = Tristate::kAuto; q.forceSamplerTypeSpecConstants = p.samplerSpec; q.useFp16 = p.fp16; q.forceSampleRateShading = p.sampleShading;
    q.allowDirectBufferMapping = q.allowDiscard = true;
    d->m_behavior_flags = D3DCREATE_HARDWARE_VERTEXPROCESSING; d->m_adapter = a;
    new (&d->m_device) Rc<SwvkDevice>(v);
    new (&d->m_staging_buffer) SwvkStagingBuffer(d->m_device, D3D9DeviceEx::kStagingBufferSize);
    new (&d->m_staging_buffer_fence) Rc<sync::Fence>(makeRc<sync::Fence>()); new (&d->m_submission_fence) Rc<sync::Fence>(makeRc<sync::Fence>());
    new (&d->m_cs_chunk_pool) SwvkCsChunkPool(); new (&d->m_cs_chunk) SwvkCsChunkRef(d->allocCsChunk());
    new (&d->m_flush_tracker) GpuFlushTracker(p.explicitFlush ? GpuFlushType::kExplicitFlush : GpuFlushType::kImplicitWeakHint);
    new (&d->m_initializer) D3D9Initializer(*d);
    new (&d->m_shader_modules) D3D9ShaderModuleSet();
    new (&d->m_ff_modules.m_vs) Rc<SwvkShader>(shader()); new (&d->m_ff_modules.m_ps) Rc<SwvkShader>(shader());
    new (&d->m_fvf_table) dakt::unordered_map<DWORD, Com<D3D9VertexDecl, false>>(); new (&d->m_state) Direct3DState9();
    new (&d->m_push_data) D3D9PushData(); new (&d->m_spec_data) D3D9SpecData();
    for (auto& c : d->m_consts) c.dirty = true;
    for (uint32t i = 0; i < kD3D9ConstantBufferCount; i++) new (&d->m_constant_buffers[i]) D3D9ConstantBuffer(*d, D3D9ConstantBufferIndex(i));

    d->initState();
    add("shader options %x %d", d->m_backend_shader_options.flags.raw(), d->m_shader_options.forceSamplerTypeSpecConstants);
    sync(); log.clear();
    if (p.reset) { Snapshot s; defaults(false, s); auto& r = reset[0]; memcpy(&*d->m_state.renderStates, r.data(), 1024); memcpy(&*d->m_state.samplerStates, r.data() + 256, 21 * 14 * 4); memcpy(&*d->m_state.textureStages, r.data() + 256 + 294, 1024); }
#ifdef DIFF_DRAW
    beginDraws(p);
#endif
  }
  void end() override {
    sync(); complete();
    d->m_recorder = nullptr; d->m_state.~Direct3DState9(); new (&d->m_state) Direct3DState9(); d->m_fvf_table.clear(); sync();
    add("references %d %d losable %d", int(d->m_ref_count.load()), int(d->m_ref_private.load()), int(d->getLosableCounter()));
  }
  void release() { d->m_cs_chunk = SwvkCsChunkRef(); d->m_initializer.~D3D9Initializer(); d->m_cs_chunk_pool.~SwvkCsChunkPool(); d->m_staging_buffer_fence = nullptr; d->m_submission_fence = nullptr; d->m_shader_modules.~D3D9ShaderModuleSet(); d->m_state.~Direct3DState9(); d->m_fvf_table.~unordered_map(); }
  IDirect3DDevice9Ex* api() override { return d; }

  Rc<SwvkShader> shader() { auto* s = static_cast<SwvkShader*>(zeroed(sizeof(SwvkShader) + 512)); s->m_ref_count = 1000; s->m_needs_compile = true; name(s); return Rc<SwvkShader>(s); }

  static D3D9CommonTextureDesc conv(const TexDesc& t) { D3D9CommonTextureDesc r = {}; r.width = t.width; r.height = t.height; r.depth = t.depth; r.arraySize = t.kind == 2 ? 6 : 1; r.mipLevels = t.levels; r.usage = t.usage; r.format = D3D9Format(t.format); r.pool = D3DPOOL(t.pool); r.multiSample = D3DMULTISAMPLE_TYPE(t.samples); r.multisampleQuality = t.quality; return r; }
  IDirect3DBaseTexture9* texture(const TexDesc& t) override { nextTexture = t; auto x = conv(t); IDirect3DBaseTexture9* r; auto own = [](auto* o) { o->AddRef(); return o; };
    if (t.kind == 0) r = own(new D3D9Texture2D(d, x, false)); else if (t.kind == 1) r = own(new D3D9Texture3D(d, x, false)); else r = own(new D3D9TextureCube(d, x, false));
    name(r); if (t.kind != 1) for (uint32_t i = 0; i < x.arraySize * x.mipLevels; i++) name(static_cast<IDirect3DSurface9*>(t.kind ? &static_cast<D3D9TextureCube*>(r)->getSubresource(i) : &static_cast<D3D9Texture2D*>(r)->getSubresource(i))); return r; }
  IDirect3DSurface9* surface(const TexDesc& t, bool foreign) override { nextTexture = t; auto x = conv(t); auto own = [](auto* o) { o->AddRef(); return o; }; IDirect3DSurface9* r = own(new D3D9Surface(foreign ? other : d, x, false)); name(r); return r; }
  IDirect3DVertexBuffer9* vertexBuffer(const BDesc& b) override { auto own = [](auto* o) { o->AddRef(); return o; }; D3D9BufferDesc x = { D3DRTYPE_VERTEXBUFFER, b.size, b.usage, D3D9Format::kVertexData, D3DPOOL(b.pool), 0 }; if (!b.pool) d->incrementLosableCounter(); IDirect3DVertexBuffer9* r = own(new D3D9VertexBuffer(d, x, false)); name(r); return r; }
  IDirect3DIndexBuffer9* indexBuffer(const BDesc& b) override { auto own = [](auto* o) { o->AddRef(); return o; }; D3D9BufferDesc x = { D3DRTYPE_INDEXBUFFER, b.size, b.usage, D3D9Format(b.format), D3DPOOL(b.pool), 0 }; if (!b.pool) d->incrementLosableCounter(); IDirect3DIndexBuffer9* r = own(new D3D9IndexBuffer(d, x, false)); name(r); return r; }
  void sync() override { d->synchronizeCsThread(SwvkCsThread::kSynchronizeAll); }
  void complete() override { for (auto& s : signals) (s.first ? d->m_staging_buffer_fence : d->m_submission_fence)->signal(s.second); signals.clear(); }
  void setLost(int s) override { d->m_device_lost_state = D3D9DeviceLostState(s); }
  void clean(uint32_t f) override { d->m_dirty.clr(D3D9DeviceDirtyFlags(f)); d->m_texture_slot_tracking.samplerStateDirty = 0; d->m_texture_slot_tracking.textureDirty = 0; d->m_texture_slot_tracking.ffpsTextures = f >> 27; }
#ifdef DIFF_DRAW
#include "../diff_draw/port_members.inl"
#else
  void draw(bool points) override {
    using F = D3D9DeviceDirtyFlag;
    if (d->m_dirty.test(F::kFog)) d->updateFog();
    if (d->m_dirty.test(F::kClipPlanes)) d->updateClipPlanes();
    if (d->m_state.vertexDecl != nullptr || !points) d->updatePointMode(points);
    if (d->useProgrammableVs()) d->updateShaderConstants(D3D9ShaderType::kVertexShader);
    if (d->useProgrammablePs()) d->updateShaderConstants(D3D9ShaderType::kPixelShader);
  }
#endif
  void contents() override {
    sync();
#ifdef DIFF_DRAW
    atDraw("contents"); return;
#endif
    for (uint32_t i = 0; i < 7; i++) { auto& s = ctx->m_uniform_buffers[i]; if (!s.buffer()) continue;
      add("constants %u buffer %u +%llu %llu %llx", i, bufferId(s.buffer().ptr()), (unsigned long long)s.offset(), (unsigned long long)s.length(), (unsigned long long)hash(s.mapPtr(0), s.length())); }
  }
  void slice(std::vector<uint32_t>& o, const SwvkBufferSlice& s) { o.push_back(bufferId(s.buffer().ptr())); o.push_back(uint32_t(s.offset())); o.push_back(uint32_t(s.length())); }
  void snapshot(Snapshot& s) override {
    auto& m = d->m_state; std::vector<uint32_t> o;
    s.raw("render states", &*m.renderStates, 1024); s.raw("sampler states", &*m.samplerStates, 21 * 14 * 4); s.raw("texture stages", &*m.textureStages, 1024);
    for (auto& t : *m.textures) o.push_back(id(t.get())); s.copy("textures", std::move(o)); o = {};
    for (auto& b : *m.vertexBuffers) { o.push_back(id(b.vertexBuffer.ptr())); o.push_back(b.offset); o.push_back(b.length); o.push_back(b.stride); } s.copy("vertex buffers", std::move(o)); o = {};
    s.copy("objects", { id(m.indices.ptr()), id(m.vertexShader.ptr()), id(m.pixelShader.ptr()), declaration(m.vertexDecl.ptr()), m.vertexDecl != nullptr ? uint32_t(m.vertexDecl->getFvf()) : 0, id(m.depthStencil.ptr()) });
    for (auto& r : m.renderTargets) o.push_back(id(r.ptr())); s.copy("render targets", std::move(o)); o = {};
    s.raw("viewport", &m.viewport, sizeof m.viewport); s.raw("scissor", &m.scissorRect, sizeof m.scissorRect); s.raw("clip status", &m.clipStatus, sizeof m.clipStatus); s.raw("clip planes", &*m.clipPlanes, 96);
    s.raw("vs int constants", &m.vsConsts->iConsts, sizeof m.vsConsts->iConsts); s.raw("vs float constants", &m.vsConsts->fConsts, sizeof m.vsConsts->fConsts); s.raw("vs bool constants", &m.vsConsts->bConsts, sizeof m.vsConsts->bConsts);
    s.raw("ps int constants", &m.psConsts->iConsts, sizeof m.psConsts->iConsts); s.raw("ps float constants", &m.psConsts->fConsts, sizeof m.psConsts->fConsts); s.raw("ps bool constants", &m.psConsts->bConsts, sizeof m.psConsts->bConsts);
    s.raw("stream frequencies", &m.streamFreq, 64); s.raw("transforms", &*m.transforms, 266 * 64); s.raw("material", &*m.material, sizeof(D3DMATERIAL9));
    lights(m.lights, s); s.copy("palette", { m.texturePaletteNumber, uint32_t(m.texturePalettes.size()) }); s.raw("patches", &m.nPatchSegments, 4);
    s.copy("dirty flags", { uint32_t(d->m_dirty.raw()) }); s.raw("texture tracking", &d->m_texture_slot_tracking, 72); s.raw("target tracking", &d->m_rt_slot_tracking, 2); s.raw("stream tracking", &d->m_vb_slot_tracking, 8);
    s.copy("features", { d->m_alpha_test_enabled, d->m_atoc_enabled, d->m_nvdb_enabled, d->m_valid_sample_mask, uint32_t(d->m_depth_bias_representation.depthBiasRepresentation), uint32_t(d->m_depth_bias_representation.depthBiasExact != 0), std::bit_cast<uint32_t>(d->m_depth_bias_scale) });
    for (auto& c : d->m_consts) for (uint32_t x : { uint32_t(c.dirty), c.changedFloatCount, c.shaderConstantsInfo.floatCount, c.shaderConstantsInfo.intCount, c.shaderConstantsInfo.boolCount, c.shaderConstantsInfo.boolMask, uint32_t(c.shaderConstantsInfo.floatsAccessedDynamically) }) o.push_back(x); s.copy("constant sets", std::move(o)); o = {};
    s.raw("push data", &d->m_push_data, sizeof d->m_push_data); s.raw("spec data", &d->m_spec_data, sizeof d->m_spec_data);
    slice(o, ctx->m_state.vi.indexBuffer); o.push_back(ctx->m_state.vi.indexType); for (int i = 0; i < 16; i++) { slice(o, ctx->m_state.vi.vertexBuffers[i]); o.push_back(ctx->m_state.vi.vertexStrides[i]); }
    o.push_back(id(ctx->m_state.gp.shaders.vs.ptr())); o.push_back(id(ctx->m_state.gp.shaders.fs.ptr())); s.copy("backend bindings", std::move(o));
    s.copy("counters", { uint32_t(d->getLosableCounter()), d->m_ref_count.load(), d->m_ref_private.load(), d->shouldRecord() });
  }
  // The device creates those for FVF codes itself, so they have no number
  uint32_t declaration(D3D9VertexDecl* v) { return v && v->getFvf() ? 0x70000000u | uint32_t(v->getFvf()) : id(v); }
  static void lights(const std::vector<D3D9LightState>& l, Snapshot& s) { std::vector<uint32_t> o = { uint32_t(l.size()) }; for (auto& x : l) { o.push_back(x.isValid); o.push_back(x.isEnabled); o.resize(o.size() + 26); memcpy(&o[o.size() - 26], &x.light, 104); } s.copy("lights", std::move(o)); }
  template <size_t N> static void bits(std::vector<uint32_t>& o, bit::Bitset<N>& b, uint32_t words) { for (uint32_t i = 0; i < b.dwordCount(); i++) if (i < words) o.push_back(b.dword(i)); else if (b.dword(i)) o.push_back(0xBAD); }
  void block(IDirect3DStateBlock9* p, Snapshot& s) override {
    auto& b = *static_cast<D3D9StateBlock*>(p); auto& c = b.m_captures; auto& m = b.m_state; std::vector<uint32_t> o = { uint32_t(c.flags.raw()) };
    bits(o, c.renderStates, 99); bits(o, c.samplers, 99); for (auto& x : c.samplerStates) bits(o, x, 99); bits(o, c.vertexBuffers, 99); bits(o, c.textures, 99); bits(o, c.clipPlanes, 99); bits(o, c.streamFreq, 99); bits(o, c.transforms, 99); bits(o, c.textureStages, 99); for (auto& x : c.textureStageStates) bits(o, x, 99);
    bits(o, c.vsConsts.fConsts, 8); bits(o, c.vsConsts.iConsts, 1); bits(o, c.vsConsts.bConsts, 1); bits(o, c.psConsts.fConsts, 99); bits(o, c.psConsts.iConsts, 99); bits(o, c.psConsts.bConsts, 99); for (auto l : c.lightsEnabled) o.push_back(l); s.copy("captures", std::move(o)); o = {};
    if (m.renderStates) s.raw("block render states", &*m.renderStates, 1024); if (m.samplerStates) s.raw("block sampler states", &*m.samplerStates, 21 * 14 * 4); if (m.textureStages) s.raw("block texture stages", &*m.textureStages, 1024);
    if (m.textures) for (auto& t : *m.textures) o.push_back(id(t.get())); s.copy("block textures", std::move(o)); o = {};
    if (m.vertexBuffers) for (auto& x : *m.vertexBuffers) { o.push_back(id(x.vertexBuffer.ptr())); o.push_back(x.offset); o.push_back(x.length); o.push_back(x.stride); } s.copy("block vertex buffers", std::move(o)); o = {};
    s.copy("block objects", { id(m.indices.ptr()), id(m.vertexShader.ptr()), id(m.pixelShader.ptr()), declaration(m.vertexDecl.ptr()) });
    s.raw("block viewport", &m.viewport, sizeof m.viewport); s.raw("block scissor", &m.scissorRect, sizeof m.scissorRect); if (m.clipPlanes) s.raw("block clip planes", &*m.clipPlanes, 96); s.raw("block stream frequencies", &m.streamFreq, 64);
    if (m.vsConsts) { s.raw("block vs constants", &*m.vsConsts, sizeof(D3D9ShaderConstantsVsSoftware)); } if (m.psConsts) s.raw("block ps constants", &*m.psConsts, sizeof(D3D9ShaderConstantsPs));
    if (m.transforms) s.raw("block transforms", &*m.transforms, 266 * 64); if (m.material) s.raw("block material", &*m.material, sizeof(D3DMATERIAL9)); lights(m.lights, s);
  }
  void defaults(bool autoDepth, Snapshot& s) override {
    auto& r = reset[autoDepth]; auto st = std::make_unique<D3D9DeviceState>();
    setDefaultRenderStates(*st->renderStates, autoDepth, d->m_device->properties().core.properties.limits.pointSizeRange[1]); setDefaultSamplerStates(*st->samplerStates); setDefaultTextureStages(*st->textureStages);
    r.resize(806); memcpy(r.data(), &*st->renderStates, 1024); memcpy(r.data() + 256, &*st->samplerStates, 294 * 4); memcpy(r.data() + 550, &*st->textureStages, 1024);
    s.raw("default render states", r.data(), 1024); s.raw("default sampler states", r.data() + 256, 294 * 4); s.raw("default texture stages", r.data() + 550, 1024);
  }
  long textureState(IDirect3DBaseTexture9* p) override { auto* t = getCommonTexture(p); return t->needsMipGen() + 2 * t->needsAnyReadback(); }
  long references(IUnknown* p, int kind) override { switch (kind) {
    case 0: return long(static_cast<D3D9Texture2D*>(static_cast<IDirect3DTexture9*>(p))->privateRefCount()); case 1: return long(static_cast<D3D9Texture3D*>(static_cast<IDirect3DVolumeTexture9*>(p))->privateRefCount()); case 2: return long(static_cast<D3D9TextureCube*>(static_cast<IDirect3DCubeTexture9*>(p))->privateRefCount());
    case 3: return long(static_cast<D3D9Surface*>(static_cast<IDirect3DSurface9*>(p))->privateRefCount()); case 4: return long(static_cast<D3D9VertexBuffer*>(static_cast<IDirect3DVertexBuffer9*>(p))->privateRefCount()); case 5: return long(static_cast<D3D9IndexBuffer*>(static_cast<IDirect3DIndexBuffer9*>(p))->privateRefCount());
    case 6: return long(static_cast<D3D9VertexDecl*>(static_cast<IDirect3DVertexDeclaration9*>(p))->privateRefCount()); case 7: return long(static_cast<D3D9VertexShader*>(static_cast<IDirect3DVertexShader9*>(p))->privateRefCount()); case 8: return long(static_cast<D3D9PixelShader*>(static_cast<IDirect3DPixelShader9*>(p))->privateRefCount());
    case 9: return long(static_cast<D3D9StateBlock*>(static_cast<IDirect3DStateBlock9*>(p))->privateRefCount()); default: return long(static_cast<D3D9Query*>(static_cast<IDirect3DQuery9*>(p))->privateRefCount()); } }
} sw;
void releasePortSide() { sw.release(); }

static Rc<SwvkResourceAllocation> allocation(VkDeviceSize size) {
  auto* a = static_cast<SwvkResourceAllocation*>(sw.zeroed(sizeof(SwvkResourceAllocation)));
  a->m_use_count = 1000; a->m_map_ptr = sw.zeroed(size); a->m_size = ++sw.allocations; return Rc<SwvkResourceAllocation>(a); }

Logger Logger::instance(dakt::string_view{});
#ifdef DIFF_DRAW
#include "../diff_draw/port_context.inl"
#endif
D3D9CommonTexture::D3D9CommonTexture(D3D9DeviceEx* device, const D3D9CommonTextureDesc& desc, D3DRESOURCETYPE type, void*)
  : m_device(device), m_desc(desc), m_type(type) {
  m_mapping = convertFormatUnfixed(m_desc.format); m_shadow = nextTexture.shadow; m_upgraded_to_d32f = nextTexture.d32f; m_supports_fetch4 = nextTexture.fetch4; m_needs_mip_gen = nextTexture.mipGen; m_exposed_mip_levels = m_desc.usage & D3DUSAGE_AUTOGENMIPMAP ? 1 : m_desc.mipLevels; if (nextTexture.upload) m_needs_upload.set(0);
  { auto* i = static_cast<SwvkImage*>(sw.zeroed(sizeof(SwvkImage))); i->m_use_count = 1000; i->m_info.format = m_mapping.format(); i->m_info.extent = { m_desc.width, m_desc.height, m_desc.depth }; i->m_info.mipLevels = m_desc.mipLevels; sw.name(i); m_image = Rc<SwvkImage>(i);
#ifdef DIFF_DRAW
    Port::finishTexture(*this);
#endif
  } }
D3D9CommonTexture::~D3D9CommonTexture() { sw.add("destroy texture %u x %u levels %u", m_desc.width, m_desc.height, m_desc.mipLevels); }
auto D3D9CommonTexture::getSubresourceFromIndex(VkImageAspectFlags aspect, UINT subresource) const noexcept -> VkImageSubresource { return { aspect, subresource % m_desc.mipLevels, subresource / m_desc.mipLevels }; }
Rc<SwvkBuffer> SwvkDevice::createBuffer(const SwvkBufferCreateInfo& i, VkMemoryPropertyFlags m) {
  sw.add("buffer %llu usage %x stages %x access %x flags %x memory %x", (unsigned long long)i.size, i.usage, i.stages, i.access, i.flags, m);
  auto* b = static_cast<SwvkBuffer*>(sw.zeroed(sizeof(SwvkBuffer))); sw.buffers.emplace(b, uint32_t(sw.buffers.size() + 1));
  b->m_use_count = 1000; b->m_info = i; b->m_info.debugName = nullptr; b->m_properties = m; new (&b->m_storage) Rc<SwvkResourceAllocation>(allocation(i.size)); b->m_buffer_info.mapPtr = b->m_storage->m_map_ptr; return Rc<SwvkBuffer>(b); }
Rc<SwvkResourceAllocation> SwvkBuffer::allocateStorage(SwvkLocalAllocationCache*) {
  sw.add("allocate %llu usage %x memory %x", (unsigned long long)m_info.size, m_info.usage, m_properties); return allocation(m_info.size); }
Rc<SwvkQuery> SwvkDevice::createGpuQuery(VkQueryType t, VkQueryControlFlags f) { sw.add("create query %d %x", t, f); auto* q = static_cast<SwvkQuery*>(sw.zeroed(sizeof(SwvkQuery))); q->m_ref_count = 1000; sw.name(q); return Rc<SwvkQuery>(q); }
Rc<SwvkEvent> SwvkDevice::createGpuEvent() { sw.add("create event"); auto* q = static_cast<SwvkEvent*>(sw.zeroed(sizeof(SwvkEvent))); q->m_ref_count = 1000; sw.name(q); return Rc<SwvkEvent>(q); }
SwvkGpuQueryStatus SwvkQuery::getData(SwvkQueryData& r) { sw.add("get query %u", sw.id(this)); r.value = sw.queryValues[sw.id(this) & 1]; return SwvkGpuQueryStatus(sw.queryStatus); }
SwvkGpuEventStatus SwvkEvent::test() { sw.add("test event %u", sw.id(this)); return SwvkGpuEventStatus(sw.queryStatus == 3 ? 0 : sw.queryStatus); }
void SwvkPipelineManager::requestCompileShader(const Rc<SwvkShader>& s) { sw.add("compile %u", sw.id(s.ptr())); s->m_needs_compile = false; }
D3D9CommonShader D3D9ShaderModuleSet::getShaderModule(SwvkDevice&, const SwvkShaderHash&, const D3D9ShaderAnalysis& a, const D3D9ShaderCreateInfo& i, dakt::span<const uint8t> code) {
  sw.add("module %u.%u length %llu %llx flat %x flags %x emulation %d forced %d", a.getShaderInfo().getVersion().major, a.getShaderInfo().getVersion().minor, (unsigned long long)code.size(), (unsigned long long)Side::hash(code.data(), code.size()), i.irCreateInfo.flatShadingInputs, i.irCreateInfo.options.flags.raw(), int(i.shaderOptions.floatEmulation), i.shaderOptions.forceSamplerTypeSpecConstants);
  D3D9CommonShader s; s.m_analysis = a; s.m_shader = sw.shader(); return s; }
void SwvkDevice::waitForFence(sync::Fence&, uint64t n) { sw.add("wait fence %llu", (unsigned long long)n); sw.sync(); sw.complete(); }
void SwvkContext::setDepthBiasRepresentation(const SwvkDepthBiasRepresentation&) { }
void SwvkContext::copyBuffer(const Rc<SwvkBuffer>&, VkDeviceSize, const Rc<SwvkBuffer>&, VkDeviceSize, VkDeviceSize) { sw.add("copy buffer"); }
void SwvkContext::uploadBuffer(const Rc<SwvkBuffer>& b, VkDeviceSize o, const Rc<SwvkBuffer>& s, VkDeviceSize f, VkDeviceSize n) { sw.add("upload %u +%llu from %u +%llu %llu", sw.bufferId(b.ptr()), (unsigned long long)o, sw.bufferId(s.ptr()), (unsigned long long)f, (unsigned long long)n); memcpy(b->mapPtr(o), s->mapPtr(f), n); }
void SwvkContext::invalidateBuffer(const Rc<SwvkBuffer>& b, Rc<SwvkResourceAllocation>&& s) { sw.add("invalidate %u %d", sw.bufferId(b.ptr()), int(s->m_size)); b->m_storage = std::move(s); b->m_buffer_info.mapPtr = b->m_storage->m_map_ptr; }
void SwvkContext::setBlendConstants(const SwvkBlendConstants& c) { sw.add("blend constants %a %a %a %a", c.r, c.g, c.b, c.a); }
void SwvkContext::setStencilReference(uint32t r) { sw.add("stencil reference %u", r); }
void SwvkContext::beginQuery(const Rc<SwvkQuery>& q) { sw.add("begin query %u", sw.id(q.ptr())); }
void SwvkContext::endQuery(const Rc<SwvkQuery>& q) { sw.add("end query %u", sw.id(q.ptr())); }
void SwvkContext::writeTimestamp(const Rc<SwvkQuery>& q) { sw.add("timestamp %u", sw.id(q.ptr())); }
void SwvkContext::signalGpuEvent(const Rc<SwvkEvent>& q) { sw.add("signal event %u", sw.id(q.ptr())); }
static void layers(const char* n, const Rc<SwvkImage>& i, const VkImageSubresourceLayers& l) { sw.add("  %s %u aspect %x mip %u layer %u %u", n, sw.id(i.ptr()), l.aspectMask, l.mipLevel, l.baseArrayLayer, l.layerCount); }
void SwvkContext::copyImage(const Rc<SwvkImage>& d, const VkImageSubresourceLayers& dl, VkOffset3D, const Rc<SwvkImage>& s, const VkImageSubresourceLayers& sl, VkOffset3D, VkExtent3D e) { sw.add("copy image %u %u %u", e.width, e.height, e.depth); layers("to", d, dl); layers("from", s, sl); }
void SwvkContext::resolveImage(const Rc<SwvkImage>& d, const Rc<SwvkImage>& s, const VkImageResolve& r, VkFormat f, VkResolveModeFlagBits m, VkResolveModeFlagBits n, uint32t k, uint32t) { sw.add("resolve image %u %u %u format %d mode %d %d", r.extent.width, r.extent.height, r.extent.depth, f, m, n); if (k) sw.add("sample %u", k); layers("to", d, r.dstSubresource); layers("from", s, r.srcSubresource); }
void SwvkContext::signal(const Rc<sync::Signal>& s, uint64t n) { sw.signals.push_back({s.ptr() == sw.d->m_staging_buffer_fence.ptr(), n}); }
void SwvkContext::flushCommandList(const VkDebugUtilsLabelEXT*, uint64t id) { sw.add("submit %llu", (unsigned long long)id); sw.submits++; }
uint64t SwvkCsThread::dispatchChunk(SwvkCsChunkRef&& c) { c->executeAll(sw.ctx); c = SwvkCsChunkRef(); return ++sw.seq; }
void SwvkCsThread::synchronize(uint64t s) { sw.add("synchronize %llx", (unsigned long long)s); }
void D3D9Initializer::notifyContextFlush() { }
DAKTLIB_END_NAMESPACE_SWVK
Side& port() { return dakt::swvk::sw; }
void releasePort() { dakt::swvk::releasePortSide(); }
