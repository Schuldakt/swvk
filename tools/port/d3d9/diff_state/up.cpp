// Upstream side: the unmodified d3d9_device.cpp with the unmodified state, state blocks, constant buffers
// and queries, on a device made of zeroed memory with the members that they need. Textures, the backend's
// objects and its context are stand-ins. Compiled with -fno-access-control.
#include "shared.h"
#ifdef DIFF_DRAW
#include "../diff_draw/up_samplers.inl" // keeps what upstream makes each sampler from
#endif
#include "d3d9/d3d9_device.cpp"
#undef D3D9SamplerInfo
using namespace dxvk;

extern "C" const void* const deviceTable[] asm("??_7D3D9DeviceEx@dxvk@@6B@");

static TexDesc nextTexture; // What the constructor of the common texture takes its properties from

struct Up final : Side {
  D3D9DeviceEx* d = nullptr; D3D9DeviceEx* other = nullptr; DxvkDevice* v = nullptr; DxvkContext* ctx = nullptr; uint64_t seq = 0;
  D3D9Adapter* a = nullptr;
  std::vector<DWORD> reset[2]; // the values after a reset, with and without a depth buffer

  // The port binds a sampler again when a volume texture replaces another one or the other way around, because of its rules for samplers
  uint32_t volumes = 0;
  void afterCall() override { uint32_t now = 0; for (uint32_t i = 0; i < SamplerCount; i++) { auto* t = GetCommonTexture(d->m_state.textures[i]); if (t && t->GetType() == D3DRTYPE_VOLUMETEXTURE) now |= 1u << i; } if (uint32_t x = (now ^ volumes) & ~uint32_t(d->m_textureSlotTracking.samplerStateDirty)) { d->m_textureSlotTracking.samplerStateDirty |= x; for (; x; x &= x - 1) volumeSamplers++; } volumes = now; }

  void begin(const Opts& p) override {
    seq = 0; volumes = 0;
    d = static_cast<D3D9DeviceEx*>(zeroed(sizeof(D3D9DeviceEx))); *reinterpret_cast<const void**>(d) = deviceTable; d->m_refCount = 1000; d->m_refPrivate = 1000;
    other = static_cast<D3D9DeviceEx*>(zeroed(sizeof(D3D9DeviceEx))); *reinterpret_cast<const void**>(other) = deviceTable; other->m_refCount = 1000; other->m_refPrivate = 1000;
    v = static_cast<DxvkDevice*>(zeroed(sizeof(DxvkDevice))); v->m_refCount = 1000;
    ctx = static_cast<DxvkContext*>(zeroed(sizeof(DxvkContext)));
    a = static_cast<D3D9Adapter*>(zeroed(sizeof(D3D9Adapter))); a->m_vendorId = p.vendor; new (&a->m_d3d9Formats) std::unique_ptr<D3D9VkFormatTable>(static_cast<D3D9VkFormatTable*>(zeroed(sizeof(D3D9VkFormatTable))));
    a->m_d3d9Formats->m_d24s8Support = a->m_d3d9Formats->m_d16s8Support = true;
    auto& l = const_cast<DxvkDeviceInfo&>(v->m_properties); l.core.properties.limits.minUniformBufferOffsetAlignment = p.alignment; l.core.properties.limits.minStorageBufferOffsetAlignment = 16;
    l.extRobustness2.robustUniformBufferAccessSizeAlignment = 256; l.extRobustness2.robustStorageBufferAccessSizeAlignment = 4;
    l.core.properties.limits.timestampPeriod = 0.7f; l.core.properties.limits.pointSizeRange[1] = 2047.0f; l.core.properties.vendorID = p.vendor;
    l.core.properties.deviceType = p.dma ? VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU : VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    auto& f = const_cast<DxvkDeviceFeatures&>(v->m_features).extDepthBiasControl; f.depthBiasControl = p.biasControl; f.depthBiasExact = p.biasExact; f.floatRepresentation = p.biasFloat; f.leastRepresentableValueForceUnormRepresentation = p.biasUnorm;
    v->m_shaderOptions.flags.set(DxvkShaderCompileFlag::Supports16BitArithmetic);
    auto& q = d->m_d3d9Options; q.d3d9FloatEmulation = p.flushNan ? D3D9FloatEmulation::Enabled : D3D9FloatEmulation::Strict; q.shaderModel = p.shaderModel;
    q.deviceLocalConstantBuffers = Tristate::Auto; q.forceSamplerTypeSpecConstants = p.samplerSpec; q.useFP16 = p.fp16; q.forceSampleRateShading = p.sampleShading;
    q.allowDirectBufferMapping = q.allowDiscard = true;
    d->m_behaviorFlags = D3DCREATE_HARDWARE_VERTEXPROCESSING; d->m_adapter = a;
    new (&d->m_dxvkDevice) Rc<DxvkDevice>(v);
    new (&d->m_stagingBuffer) DxvkStagingBuffer(v, D3D9DeviceEx::StagingBufferSize);
    new (&d->m_stagingBufferFence) Rc<sync::Fence>(new sync::Fence()); new (&d->m_submissionFence) Rc<sync::Fence>(new sync::Fence());
    new (&d->m_csChunkPool) DxvkCsChunkPool(); new (&d->m_csChunk) DxvkCsChunkRef(d->AllocCsChunk());
    new (&d->m_flushTracker) GpuFlushTracker(p.explicitFlush ? GpuFlushType::ExplicitFlush : GpuFlushType::ImplicitWeakHint);
    d->m_initializer = static_cast<D3D9Initializer*>(zeroed(sizeof(D3D9Initializer))); new (&d->m_initializer->m_csChunk) DxvkCsChunkRef(d->AllocCsChunk());
    new (&d->m_shaderModules) Rc<D3D9ShaderModuleSet>(new D3D9ShaderModuleSet()); new (&d->m_shaderAllocator) MemoryFilePool();
    d->m_ffModules.m_vs = shader("fixed vs"); d->m_ffModules.m_fs = shader("fixed ps");
    new (&d->m_fvfTable) std::unordered_map<DWORD, Com<D3D9VertexDecl, false>>(); new (&d->m_state) Direct3DState9();
    new (&d->m_pushData) D3D9PushData(); new (&d->m_specData) D3D9SpecData();
    for (auto& c : d->m_consts) c.dirty = true;

    // What the constructor does with these members
    d->InitShaderOptions(); d->DetermineConstantLayouts(false);
    add("shader options %x %d", d->m_dxvkShaderOptions.flags.raw(), d->m_shaderOptions.forceSamplerTypeSpecConstants);
    d->m_depthBiasRepresentation = { VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORMAT_EXT, false };
    if (f.depthBiasControl) {
      if (f.depthBiasExact) d->m_depthBiasRepresentation.depthBiasExact = true;
      if (f.floatRepresentation) { d->m_depthBiasRepresentation.depthBiasRepresentation = VK_DEPTH_BIAS_REPRESENTATION_FLOAT_EXT; d->m_depthBiasScale = 1.0f; }
      else if (f.leastRepresentableValueForceUnormRepresentation) d->m_depthBiasRepresentation.depthBiasRepresentation = VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORCE_UNORM_EXT;
    }
    d->CreateConstantBuffers();
    using F = D3D9DeviceDirtyFlag;
    d->m_dirty.set(F::Framebuffer, F::ClipPlanes, F::DepthStencilState, F::BlendState, F::RasterizerState, F::DepthBias, F::AlphaTestState, F::InputLayout, F::ViewportScissor, F::MultiSampleState, F::Fog,
      F::FFVertexData, F::FFVertexBlend, F::FFPixelShader, F::FFViewport, F::SharedPixelShaderData, F::DepthBounds, F::PointScale, F::SpecializationEntries);
    d->BindFFUbershader<D3D9ShaderType::VertexShader>(); d->BindFFUbershader<D3D9ShaderType::PixelShader>();
    sync(); log.clear();
    if (p.reset) { Snapshot s; defaults(false, s); auto& r = reset[0]; memcpy(&d->m_state.renderStates.get(), r.data(), 1024); memcpy(&d->m_state.samplerStates.get(), r.data() + 256, 21 * 14 * 4); memcpy(&d->m_state.textureStages.get(), r.data() + 256 + 294, 1024); log.clear(); }
#ifdef DIFF_DRAW
    beginDraws(p);
#endif
  }
  void end() override {
    sync(); complete();
    d->m_recorder = nullptr; d->m_state.~Direct3DState9(); new (&d->m_state) Direct3DState9(); d->m_fvfTable.clear(); sync();
    add("references %d %d losable %d", int(d->m_refCount.load()), int(d->m_refPrivate.load()), int(d->m_losableResourceCounter.load()));
  }
  void release() { d->m_csChunk = DxvkCsChunkRef(); d->m_initializer->m_csChunk = DxvkCsChunkRef(); d->m_csChunkPool.~DxvkCsChunkPool(); d->m_stagingBufferFence = nullptr; d->m_submissionFence = nullptr; d->m_shaderModules = nullptr; d->m_state.~Direct3DState9(); d->m_fvfTable.~unordered_map(); }
  IDirect3DDevice9Ex* api() override { return d; }

  Rc<DxvkShader> shader(const char*) { auto* s = static_cast<DxvkShader*>(zeroed(sizeof(DxvkShader) + 512)); s->m_refCount = 1000; s->m_needsCompile = true; name(s); return s; }

  static D3D9_COMMON_TEXTURE_DESC conv(const TexDesc& t) { D3D9_COMMON_TEXTURE_DESC r = {}; r.Width = t.width; r.Height = t.height; r.Depth = t.depth; r.ArraySize = t.kind == 2 ? 6 : 1; r.MipLevels = t.levels; r.Usage = t.usage; r.Format = D3D9Format(t.format); r.Pool = D3DPOOL(t.pool); r.MultiSample = D3DMULTISAMPLE_TYPE(t.samples); r.MultisampleQuality = t.quality; return r; }
  IDirect3DBaseTexture9* texture(const TexDesc& t) override { nextTexture = t; auto x = conv(t); IDirect3DBaseTexture9* r;
    if (t.kind == 0) r = ref(new D3D9Texture2D(d, &x, false)); else if (t.kind == 1) r = ref(new D3D9Texture3D(d, &x, false)); else r = ref(new D3D9TextureCube(d, &x, false));
    name(r); if (t.kind != 1) for (uint32_t i = 0; i < x.ArraySize * x.MipLevels; i++) name(static_cast<IDirect3DSurface9*>(t.kind ? static_cast<D3D9TextureCube*>(r)->GetSubresource(i) : static_cast<D3D9Texture2D*>(r)->GetSubresource(i))); return r; }
  IDirect3DSurface9* surface(const TexDesc& t, bool foreign) override { nextTexture = t; auto x = conv(t); IDirect3DSurface9* r = ref(new D3D9Surface(foreign ? other : d, &x, false, nullptr, nullptr, nullptr)); name(r); return r; }
  IDirect3DVertexBuffer9* vertexBuffer(const BDesc& b) override { D3D9_BUFFER_DESC x = { D3DRTYPE_VERTEXBUFFER, b.size, b.usage, D3D9Format::VERTEXDATA, D3DPOOL(b.pool), 0 }; if (!b.pool) d->IncrementLosableCounter(); IDirect3DVertexBuffer9* r = ref(new D3D9VertexBuffer(d, &x, false)); name(r); return r; }
  IDirect3DIndexBuffer9* indexBuffer(const BDesc& b) override { D3D9_BUFFER_DESC x = { D3DRTYPE_INDEXBUFFER, b.size, b.usage, D3D9Format(b.format), D3DPOOL(b.pool), 0 }; if (!b.pool) d->IncrementLosableCounter(); IDirect3DIndexBuffer9* r = ref(new D3D9IndexBuffer(d, &x, false)); name(r); return r; }
  void sync() override { d->SynchronizeCsThread(DxvkCsThread::SynchronizeAll); }
  void complete() override { for (auto& s : signals) (s.first ? d->m_stagingBufferFence : d->m_submissionFence)->signal(s.second); signals.clear(); }
  void setLost(int s) override { d->m_deviceLostState = D3D9DeviceLostState(s); }
  void clean(uint32_t f) override { d->m_dirty.clr(D3D9DeviceDirtyFlags(f)); d->m_textureSlotTracking.samplerStateDirty = 0; d->m_textureSlotTracking.textureDirty = 0; d->m_textureSlotTracking.ffpsTextures = f >> 27; }
#ifdef DIFF_DRAW
#include "../diff_draw/up_members.inl"
#else
  void draw(bool points) override {
    using F = D3D9DeviceDirtyFlag;
    if (d->m_dirty.test(F::Fog)) d->UpdateFog();
    if (d->m_dirty.test(F::ClipPlanes)) d->UpdateClipPlanes();
    if (d->m_state.vertexDecl != nullptr || !points) d->UpdatePointMode(points);
    if (d->UseProgrammableVS()) d->UpdateShaderConstants<D3D9ShaderType::VertexShader>();
    if (d->UseProgrammablePS()) d->UpdateShaderConstants<D3D9ShaderType::PixelShader>();
  }
#endif
  void contents() override {
    sync();
#ifdef DIFF_DRAW
    atDraw("contents"); return;
#endif
    for (uint32_t i = 0; i < 7; i++) { auto& s = ctx->m_uniformBuffers[i]; if (!s.buffer()) continue;
      add("constants %u buffer %u +%llu %llu %llx", i, bufferId(s.buffer().ptr()), (unsigned long long)s.offset(), (unsigned long long)s.length(), (unsigned long long)hash(s.mapPtr(0), s.length())); }
  }
  void slice(std::vector<uint32_t>& o, const DxvkBufferSlice& s) { o.push_back(bufferId(s.buffer().ptr())); o.push_back(uint32_t(s.offset())); o.push_back(uint32_t(s.length())); }
  void snapshot(Snapshot& s) override {
    auto& m = d->m_state; std::vector<uint32_t> o;
    s.raw("render states", &m.renderStates.get(), 1024); s.raw("sampler states", &m.samplerStates.get(), 21 * 14 * 4); s.raw("texture stages", &m.textureStages.get(), 1024);
    for (auto* t : m.textures.get()) o.push_back(id(t)); s.copy("textures", std::move(o)); o = {};
    for (auto& b : m.vertexBuffers.get()) { o.push_back(id(b.vertexBuffer.ptr())); o.push_back(b.offset); o.push_back(b.length); o.push_back(b.stride); } s.copy("vertex buffers", std::move(o)); o = {};
    s.copy("objects", { id(m.indices.ptr()), id(m.vertexShader.ptr()), id(m.pixelShader.ptr()), declaration(m.vertexDecl.ptr()), m.vertexDecl != nullptr ? uint32_t(m.vertexDecl->GetFVF()) : 0, id(m.depthStencil.ptr()) });
    for (auto& r : m.renderTargets) o.push_back(id(r.ptr())); s.copy("render targets", std::move(o)); o = {};
    s.raw("viewport", &m.viewport, sizeof m.viewport); s.raw("scissor", &m.scissorRect, sizeof m.scissorRect); s.raw("clip status", &m.clipStatus, sizeof m.clipStatus); s.raw("clip planes", &m.clipPlanes.get(), 96);
    s.raw("vs int constants", m.vsConsts->iConsts, sizeof m.vsConsts->iConsts); s.raw("vs float constants", m.vsConsts->fConsts, sizeof m.vsConsts->fConsts); s.raw("vs bool constants", m.vsConsts->bConsts, sizeof m.vsConsts->bConsts);
    s.raw("ps int constants", m.psConsts->iConsts, sizeof m.psConsts->iConsts); s.raw("ps float constants", m.psConsts->fConsts, sizeof m.psConsts->fConsts); s.raw("ps bool constants", m.psConsts->bConsts, sizeof m.psConsts->bConsts);
    s.raw("stream frequencies", &m.streamFreq, 64); s.raw("transforms", &m.transforms.get(), 266 * 64); s.raw("material", &m.material.get(), sizeof(D3DMATERIAL9));
    lights(m.lights, s); s.copy("palette", { m.texturePaletteNumber, uint32_t(m.texturePalettes.size()) }); s.raw("patches", &m.nPatchSegments, 4);
    s.copy("dirty flags", { uint32_t(d->m_dirty.raw()) }); s.raw("texture tracking", &d->m_textureSlotTracking, 72); s.raw("target tracking", &d->m_rtSlotTracking, 2); s.raw("stream tracking", &d->m_vbSlotTracking, 8);
    s.copy("features", { d->m_alphaTestEnabled, d->m_atocEnabled, d->m_nvdbEnabled, d->m_validSampleMask, uint32_t(d->m_depthBiasRepresentation.depthBiasRepresentation), uint32_t(d->m_depthBiasRepresentation.depthBiasExact != 0), bit::cast<uint32_t>(d->m_depthBiasScale) });
    for (auto& c : d->m_consts) for (uint32_t x : { uint32_t(c.dirty), c.changedFloatCount, c.shaderConstantsInfo.floatCount, c.shaderConstantsInfo.intCount, c.shaderConstantsInfo.boolCount, c.shaderConstantsInfo.boolMask, uint32_t(c.shaderConstantsInfo.floatsAccessedDynamically) }) o.push_back(x); s.copy("constant sets", std::move(o)); o = {};
    s.raw("push data", &d->m_pushData, sizeof d->m_pushData); s.raw("spec data", &d->m_specData, sizeof d->m_specData);
    slice(o, ctx->m_state.vi.indexBuffer); o.push_back(ctx->m_state.vi.indexType); for (int i = 0; i < 16; i++) { slice(o, ctx->m_state.vi.vertexBuffers[i]); o.push_back(ctx->m_state.vi.vertexStrides[i]); }
    o.push_back(id(ctx->m_state.gp.shaders.vs.ptr())); o.push_back(id(ctx->m_state.gp.shaders.fs.ptr())); s.copy("backend bindings", std::move(o));
    s.copy("counters", { uint32_t(d->m_losableResourceCounter.load()), d->m_refCount.load(), d->m_refPrivate.load(), d->ShouldRecord() });
  }
  // The device creates those for FVF codes itself, so they have no number
  uint32_t declaration(D3D9VertexDecl* v) { return v && v->GetFVF() ? 0x70000000u | uint32_t(v->GetFVF()) : id(v); }
  static void lights(const std::vector<D3D9LightState>& l, Snapshot& s) { std::vector<uint32_t> o = { uint32_t(l.size()) }; for (auto& x : l) { o.push_back(x.isValid); o.push_back(x.isEnabled); o.resize(o.size() + 26); memcpy(&o[o.size() - 26], &x.light, 104); } s.copy("lights", std::move(o)); }
  template <size_t N> static void bits(std::vector<uint32_t>& o, bit::bitset<N>& b, uint32_t words) { for (uint32_t i = 0; i < b.dwordCount(); i++) if (i < words) o.push_back(b.dword(i)); else if (b.dword(i)) o.push_back(0xBAD); }
  void block(IDirect3DStateBlock9* p, Snapshot& s) override {
    auto& b = *static_cast<D3D9StateBlock*>(p); auto& c = b.m_captures; auto& m = b.m_state; std::vector<uint32_t> o = { uint32_t(c.flags.raw()) };
    bits(o, c.renderStates, 99); bits(o, c.samplers, 99); for (auto& x : c.samplerStates) bits(o, x, 99); bits(o, c.vertexBuffers, 99); bits(o, c.textures, 99); bits(o, c.clipPlanes, 99); bits(o, c.streamFreq, 99); bits(o, c.transforms, 99); bits(o, c.textureStages, 99); for (auto& x : c.textureStageStates) bits(o, x, 99);
    bits(o, c.vsConsts.fConsts, 8); bits(o, c.vsConsts.iConsts, 1); bits(o, c.vsConsts.bConsts, 1); bits(o, c.psConsts.fConsts, 99); bits(o, c.psConsts.iConsts, 99); bits(o, c.psConsts.bConsts, 99); for (auto l : c.lightsEnabled) o.push_back(l); s.copy("captures", std::move(o)); o = {};
    if (m.renderStates) s.raw("block render states", &m.renderStates.get(), 1024); if (m.samplerStates) s.raw("block sampler states", &m.samplerStates.get(), 21 * 14 * 4); if (m.textureStages) s.raw("block texture stages", &m.textureStages.get(), 1024);
    if (m.textures) for (auto* t : m.textures.get()) o.push_back(id(t)); s.copy("block textures", std::move(o)); o = {};
    if (m.vertexBuffers) for (auto& x : m.vertexBuffers.get()) { o.push_back(id(x.vertexBuffer.ptr())); o.push_back(x.offset); o.push_back(x.length); o.push_back(x.stride); } s.copy("block vertex buffers", std::move(o)); o = {};
    s.copy("block objects", { id(m.indices.ptr()), id(m.vertexShader.ptr()), id(m.pixelShader.ptr()), declaration(m.vertexDecl.ptr()) });
    s.raw("block viewport", &m.viewport, sizeof m.viewport); s.raw("block scissor", &m.scissorRect, sizeof m.scissorRect); if (m.clipPlanes) s.raw("block clip planes", &m.clipPlanes.get(), 96); s.raw("block stream frequencies", &m.streamFreq, 64);
    if (m.vsConsts) { s.raw("block vs constants", &m.vsConsts.get(), sizeof(D3D9ShaderConstantsVSSoftware)); } if (m.psConsts) s.raw("block ps constants", &m.psConsts.get(), sizeof(D3D9ShaderConstantsPS));
    if (m.transforms) s.raw("block transforms", &m.transforms.get(), 266 * 64); if (m.material) s.raw("block material", &m.material.get(), sizeof(D3DMATERIAL9)); lights(m.lights, s);
  }
  // Runs ResetState on a copy of the state, and drops what it records
  void defaults(bool autoDepth, Snapshot& s) override {
    auto& r = reset[autoDepth];
    if (r.empty()) {
      auto dirty = d->m_dirty; auto push = d->m_pushData; auto spec = d->m_specData; auto t = d->m_textureSlotTracking; auto view = d->m_state.viewport; auto scissor = d->m_state.scissorRect;
      std::vector<DWORD> old(256 + 294 + 256); memcpy(old.data(), &d->m_state.renderStates.get(), 1024); memcpy(old.data() + 256, &d->m_state.samplerStates.get(), 294 * 4); memcpy(old.data() + 550, &d->m_state.textureStages.get(), 1024);
      D3DPRESENT_PARAMETERS pp = {}; pp.EnableAutoDepthStencil = autoDepth; sync(); d->ResetState(&pp); d->m_csChunk = DxvkCsChunkRef(); d->m_csChunk = d->AllocCsChunk();
      r.resize(806); memcpy(r.data(), &d->m_state.renderStates.get(), 1024); memcpy(r.data() + 256, &d->m_state.samplerStates.get(), 294 * 4); memcpy(r.data() + 550, &d->m_state.textureStages.get(), 1024);
      memcpy(&d->m_state.renderStates.get(), old.data(), 1024); memcpy(&d->m_state.samplerStates.get(), old.data() + 256, 294 * 4); memcpy(&d->m_state.textureStages.get(), old.data() + 550, 1024);
      d->m_dirty = dirty; d->m_pushData = push; d->m_specData = spec; d->m_textureSlotTracking = t; d->m_state.viewport = view; d->m_state.scissorRect = scissor; d->m_alphaTestEnabled = d->m_atocEnabled = d->m_nvdbEnabled = d->m_validSampleMask = false; d->m_samplerBindCount = 0;
    }
    s.raw("default render states", r.data(), 1024); s.raw("default sampler states", r.data() + 256, 294 * 4); s.raw("default texture stages", r.data() + 550, 1024);
  }
  long textureState(IDirect3DBaseTexture9* p) override { auto* t = GetCommonTexture(p); return t->NeedsMipGen() + 2 * t->NeedsAnyReadback(); }
  long references(IUnknown* p, int kind) override { switch (kind) {
    case 0: return long(static_cast<D3D9Texture2D*>(static_cast<IDirect3DTexture9*>(p))->GetPrivateRefCount()); case 1: return long(static_cast<D3D9Texture3D*>(static_cast<IDirect3DVolumeTexture9*>(p))->GetPrivateRefCount()); case 2: return long(static_cast<D3D9TextureCube*>(static_cast<IDirect3DCubeTexture9*>(p))->GetPrivateRefCount());
    case 3: return long(static_cast<D3D9Surface*>(static_cast<IDirect3DSurface9*>(p))->GetPrivateRefCount()); case 4: return long(static_cast<D3D9VertexBuffer*>(static_cast<IDirect3DVertexBuffer9*>(p))->GetPrivateRefCount()); case 5: return long(static_cast<D3D9IndexBuffer*>(static_cast<IDirect3DIndexBuffer9*>(p))->GetPrivateRefCount());
    case 6: return long(static_cast<D3D9VertexDecl*>(static_cast<IDirect3DVertexDeclaration9*>(p))->GetPrivateRefCount()); case 7: return long(static_cast<D3D9VertexShader*>(static_cast<IDirect3DVertexShader9*>(p))->GetPrivateRefCount()); case 8: return long(static_cast<D3D9PixelShader*>(static_cast<IDirect3DPixelShader9*>(p))->GetPrivateRefCount());
    case 9: return long(static_cast<D3D9StateBlock*>(static_cast<IDirect3DStateBlock9*>(p))->GetPrivateRefCount()); default: return long(static_cast<D3D9Query*>(static_cast<IDirect3DQuery9*>(p))->GetPrivateRefCount()); } }
} up;
Side& upstream() { return up; }
void releaseUpstream() { up.release(); }

static Rc<DxvkResourceAllocation> allocation(VkDeviceSize size) {
  auto* a = static_cast<DxvkResourceAllocation*>(up.zeroed(sizeof(DxvkResourceAllocation)));
  a->m_useCount = 1000; a->m_mapPtr = up.zeroed(size); a->m_size = ++up.allocations; return a; }

namespace dxvk {
#ifdef DIFF_DRAW
#include "../diff_draw/up_context.inl"
#endif
Logger Logger::s_instance("");
D3D9CommonTexture::D3D9CommonTexture(D3D9DeviceEx* pDevice, IUnknown*, const D3D9_COMMON_TEXTURE_DESC* pDesc, D3DRESOURCETYPE type, HANDLE*, void*)
  : m_device(pDevice), m_desc(*pDesc), m_type(type), m_mapMode(D3D9_COMMON_TEXTURE_MAP_MODE_NONE), m_d3d9Interop(nullptr, this) {
  m_mapping = ConvertFormatUnfixed(m_desc.Format); m_shadow = nextTexture.shadow; m_upgradedToD32f = nextTexture.d32f; m_supportsFetch4 = nextTexture.fetch4; m_needsMipGen = nextTexture.mipGen; m_exposedMipLevels = m_desc.Usage & D3DUSAGE_AUTOGENMIPMAP ? 1 : m_desc.MipLevels; if (nextTexture.upload) m_needsUpload.set(0, true);
  { // Also without memory of the GPU, for which RESZ would crash
    auto* i = static_cast<DxvkImage*>(up.zeroed(sizeof(DxvkImage))); i->m_useCount = 1000; i->m_info.format = m_mapping.Format; i->m_info.extent = { m_desc.Width, m_desc.Height, m_desc.Depth }; i->m_info.mipLevels = m_desc.MipLevels; up.name(i); m_image = i;
#ifdef DIFF_DRAW
    Up::finishTexture(*this);
#endif
  } }
D3D9CommonTexture::~D3D9CommonTexture() { up.add("destroy texture %u x %u levels %u", m_desc.Width, m_desc.Height, m_desc.MipLevels); }
VkImageSubresource D3D9CommonTexture::GetSubresourceFromIndex(VkImageAspectFlags Aspect, UINT Subresource) const { return { Aspect, Subresource % m_desc.MipLevels, Subresource / m_desc.MipLevels }; }
D3D9VkInteropTexture::D3D9VkInteropTexture(IUnknown*, D3D9CommonTexture* t) : m_interface(nullptr), m_texture(t) { }
D3D9VkInteropTexture::~D3D9VkInteropTexture() { }
Rc<DxvkBuffer> DxvkDevice::createBuffer(const DxvkBufferCreateInfo& i, VkMemoryPropertyFlags m) {
  up.add("buffer %llu usage %x stages %x access %x flags %x memory %x", (unsigned long long)i.size, i.usage, i.stages, i.access, i.flags, m);
  auto* b = static_cast<DxvkBuffer*>(up.zeroed(sizeof(DxvkBuffer))); up.buffers.emplace(b, uint32_t(up.buffers.size() + 1));
  b->m_useCount = 1000; b->m_info = i; b->m_info.debugName = nullptr; b->m_properties = m; new (&b->m_storage) Rc<DxvkResourceAllocation>(allocation(i.size)); b->m_bufferInfo.mapPtr = b->m_storage->m_mapPtr; return b; }
Rc<DxvkResourceAllocation> DxvkMemoryAllocator::createBufferResource(const VkBufferCreateInfo& i, const DxvkAllocationInfo& a, DxvkLocalAllocationCache*) {
  up.add("allocate %llu usage %x memory %x", (unsigned long long)i.size, i.usage, a.properties); return allocation(i.size); }
Rc<DxvkQuery> DxvkDevice::createGpuQuery(VkQueryType t, VkQueryControlFlags f, uint32_t) { up.add("create query %d %x", t, f); auto* q = static_cast<DxvkQuery*>(up.zeroed(sizeof(DxvkQuery))); q->m_refCount = 1000; up.name(q); return q; }
Rc<DxvkEvent> DxvkDevice::createGpuEvent() { up.add("create event"); auto* q = static_cast<DxvkEvent*>(up.zeroed(sizeof(DxvkEvent))); q->m_refCount = 1000; up.name(q); return q; }
DxvkGpuQueryStatus DxvkQuery::getData(DxvkQueryData& r) { int n = 0; for (auto& s : up.queryValues) n += 0 * int(s); up.add("get query %u", up.id(this)); r.occlusion.samplesPassed = up.queryValues[up.id(this) & 1]; return DxvkGpuQueryStatus(up.queryStatus); }
DxvkGpuEventStatus DxvkEvent::test() { up.add("test event %u", up.id(this)); return DxvkGpuEventStatus(up.queryStatus == 3 ? 0 : up.queryStatus); }
void DxvkDevice::requestCompileShader(const Rc<DxvkShader>& s) { up.add("compile %u", up.id(s.ptr())); s->m_needsCompile = false; }
HRESULT D3D9ShaderModuleSet::GetShaderModule(D3D9DeviceEx*, const DxvkShaderHash&, D3D9ShaderAnalysis&& a, const D3D9ShaderCreateInfo& i, const void* code, D3D9CommonShader* s) {
  up.add("module %u.%u length %llu %llx flat %x flags %x emulation %d forced %d", a.GetShaderInfo().getVersion().first, a.GetShaderInfo().getVersion().second, (unsigned long long)a.GetLength(), (unsigned long long)Side::hash(code, a.GetLength()), i.irCreateInfo.flatShadingInputs, i.irCreateInfo.options.flags.raw(), int(i.shaderOptions.d3d9FloatEmulation), i.shaderOptions.forceSamplerTypeSpecConstants);
  s->m_analysis = std::move(a); s->m_shader = up.shader("module"); return D3D_OK; }
void DxvkDevice::waitForFence(sync::Fence&, uint64_t n) { up.add("wait fence %llu", (unsigned long long)n); up.sync(); up.complete(); }
void DxvkContext::copyBuffer(const Rc<DxvkBuffer>&, VkDeviceSize, const Rc<DxvkBuffer>&, VkDeviceSize, VkDeviceSize) { up.add("copy buffer"); }
void DxvkContext::uploadBuffer(const Rc<DxvkBuffer>& b, VkDeviceSize o, const Rc<DxvkBuffer>& s, VkDeviceSize f, VkDeviceSize n) { up.add("upload %u +%llu from %u +%llu %llu", up.bufferId(b.ptr()), (unsigned long long)o, up.bufferId(s.ptr()), (unsigned long long)f, (unsigned long long)n); memcpy(b->mapPtr(o), s->mapPtr(f), n); }
void DxvkContext::invalidateBuffer(const Rc<DxvkBuffer>& b, Rc<DxvkResourceAllocation>&& s) { up.add("invalidate %u %d", up.bufferId(b.ptr()), int(s->m_size)); b->m_storage = std::move(s); b->m_bufferInfo.mapPtr = b->m_storage->m_mapPtr; }
void DxvkContext::setBlendConstants(DxvkBlendConstants c) { up.add("blend constants %a %a %a %a", c.r, c.g, c.b, c.a); }
void DxvkContext::setStencilReference(uint32_t r) { up.add("stencil reference %u", r); }
void DxvkContext::beginQuery(const Rc<DxvkQuery>& q) { up.add("begin query %u", up.id(q.ptr())); }
void DxvkContext::endQuery(const Rc<DxvkQuery>& q) { up.add("end query %u", up.id(q.ptr())); }
void DxvkContext::writeTimestamp(const Rc<DxvkQuery>& q) { up.add("timestamp %u", up.id(q.ptr())); }
void DxvkContext::signalGpuEvent(const Rc<DxvkEvent>& q) { up.add("signal event %u", up.id(q.ptr())); }
static void layers(const char* n, const Rc<DxvkImage>& i, const VkImageSubresourceLayers& l) { up.add("  %s %u aspect %x mip %u layer %u %u", n, up.id(i.ptr()), l.aspectMask, l.mipLevel, l.baseArrayLayer, l.layerCount); }
void DxvkContext::copyImage(const Rc<DxvkImage>& d, VkImageSubresourceLayers dl, VkOffset3D, const Rc<DxvkImage>& s, VkImageSubresourceLayers sl, VkOffset3D, VkExtent3D e) { up.add("copy image %u %u %u", e.width, e.height, e.depth); layers("to", d, dl); layers("from", s, sl); }
void DxvkContext::resolveImage(const Rc<DxvkImage>& d, const Rc<DxvkImage>& s, const VkImageResolve& r, VkFormat f, VkResolveModeFlagBits m, VkResolveModeFlagBits n) { up.add("resolve image %u %u %u format %d mode %d %d", r.extent.width, r.extent.height, r.extent.depth, f, m, n); layers("to", d, r.dstSubresource); layers("from", s, r.srcSubresource); }
void DxvkContext::signal(const Rc<sync::Signal>& s, uint64_t n) { up.signals.push_back({s.ptr() == up.d->m_stagingBufferFence.ptr(), n}); }
void DxvkContext::flushCommandList(const VkDebugUtilsLabelEXT*, uint64_t id) { up.add("submit %llu", (unsigned long long)id); up.submits++; }
uint64_t DxvkCsThread::dispatchChunk(DxvkCsChunkRef&& c) { c->executeAll(up.ctx); c = DxvkCsChunkRef(); return ++up.seq; }
void DxvkCsThread::synchronize(uint64_t s) { up.add("synchronize %llx", (unsigned long long)s); }
void D3D9Initializer::NotifyContextFlush() { }
}
