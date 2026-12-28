// One random case, the same for both halves. N(x) is the type x of this half. Types with the same
// name differ between the halves, so they must not have external linkage.
namespace {
using Info = N(BindingInfo); using Block = N(PushDataBlock); using Bind = N(ShaderBinding); using Shader = N(Shader); using State = N(GraphicsPipelineStateInfo);
using Shaders = N(GraphicsPipelineShaders); using Pipeline = N(GraphicsPipeline); using Manager = N(PipelineManager);

struct Facts { uint32_t stage = 0; std::vector<std::array<uint32_t, 2>> bindings; };
static Facts scan(const Module& m) {
  Facts f; std::map<uint32_t, std::array<uint32_t, 2>> b;
  for (size_t i = 5; i < m.size(); i += m[i] >> 16) { uint32_t op = m[i] & 0xffff;
    if (op == 15) f.stage = m[i + 1] == 5 ? 32 : 1u << m[i + 1];
    if (op == 71 && m[i + 2] == 34) b[m[i + 1]][0] = m[i + 3];
    if (op == 71 && m[i + 2] == 33) b[m[i + 1]][1] = m[i + 3]; }
  for (auto& e : b) f.bindings.push_back(e.second); return f;
}

static Rc<Shader> rndShader(Rng& r, const std::vector<Module>& mods, uint32_t stage) {
  static const VkDescriptorType ty[] = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
  for (;;) { const Module& m = mods[r(mods.size())]; Facts f = scan(m); if (f.stage != stage) continue;
    std::vector<Info> b; uint32_t base = Block::computeBlockOffsetForStage(f.stage);
    for (auto& e : f.bindings) if (r(8)) { Info i; i.set = e[0]; i.binding = e[1]; i.resourceIndex = r(99); i.descriptorType = ty[r(4)]; i.descriptorCount = 1 + r(3); i.viewType = VkImageViewType(r(7)); i.access = r(3) ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_SHADER_WRITE_BIT; b.push_back(i); }
    auto pick = [&] { if (f.bindings.empty() || !r(6)) return Bind(f.stage, r(4), r(6)); auto& e = f.bindings[r(f.bindings.size())]; return Bind(f.stage, e[0], e[1]); };
    Block local; if (r(4)) local = Block(f.stage, base, 4 * (1 + r(8)), 4, r(16));
    Bind heap = r(3) ? Bind() : pick(), spec = r(2) ? pick() : Bind();
    return newShader(b, r(3) ? r(256) : 0, Block(), local, heap, spec, "name " + std::to_string(r(100000)), m); }
}

static State rndState(Rng& r) {
  State s; uint32_t odd = r(4);
  static const VkPrimitiveTopology top[] = { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY };
  // Tessellation is not ported, so there are no patches with vertices
  s.ia = N(IaInfo)(r(40) ? top[r(9)] : r(2) ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : VK_PRIMITIVE_TOPOLOGY_MAX_ENUM, r(4) == 0, 0);
  uint32_t samples = 1u << r(4);
  s.rs = N(RsInfo)(r(6) != 0, r(6) < odd ? VkPolygonMode(r(3)) : VK_POLYGON_MODE_FILL, r(4) ? 0 : 1u << r(5), r(12) < odd ? VkConservativeRasterizationModeEXT(r(3)) : VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT, !r(4), r(3) ? VK_LINE_RASTERIZATION_MODE_DEFAULT_EXT : VkLineRasterizationModeEXT(r(4)));
  s.ms = N(MsInfo)(r(9) ? (r(2) ? 1 : samples) : 0, r(3) ? 0xffff : r(0x10000), !r(4));
  s.om = N(OmInfo)(!r(6), VkLogicOp(r(16)), r(3) ? 0 : r(4));
  std::array<VkFormat, MAXRT> f = { }; uint32_t rts = r(5); static const VkFormat common[] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8_UNORM, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_A8_UNORM, VK_FORMAT_R5G6B5_UNORM_PACK16, VK_FORMAT_A1B5G5R5_UNORM_PACK16 };
  for (uint32_t i = 0; i < 8; i++) if (i < rts ? r(8) : !r(30)) f[i] = r(4) ? common[r(8)] : VkFormat(1 + r(123));
  s.rt = RTINFO(f, r(2) ? VkFormat(124 + r(7)) : VK_FORMAT_UNDEFINED, 2 * r(4));
  for (uint32_t i = 0; i < SCCOUNT; i++) if (!r(4)) s.sc.specConstants[i] = r(3) ? r(4) : r();
  for (uint32_t i = 0; i < 8; i++) {
    VkComponentMapping m = { VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A };
    if (r(8) < odd) { if (r(2)) m = { VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_R }; else m = { VkComponentSwizzle(3 + r(4)), VkComponentSwizzle(3 + r(4)), VkComponentSwizzle(3 + r(4)), VkComponentSwizzle(3 + r(4)) }; }
    s.omSwizzle[i] = N(OmAttachmentSwizzle)(m); auto fac = [&] { return VkBlendFactor(r(4) ? r(15) : r(19)); };
    auto a = fac(), b = fac(), c = fac(), d = fac(); auto o = VkBlendOp(r(5)), p = VkBlendOp(r(5));
    s.omBlend[i] = N(OmAttachmentBlend)(!r(3), a, b, o, c, d, p, r(3) ? 15 : r(16));
  }
  uint32_t bindings = r(5), attributes = bindings ? r(10) : 0, used = 0, locs = 0; bool strides = r(3); s.il = N(IlInfo)(attributes, bindings); std::vector<uint32_t> slots;
  for (uint32_t i = 0; i < bindings; i++) { uint32_t b; do b = r(32); while (used >> b & 1); used |= 1u << b; slots.push_back(b); bool inst = !r(3); uint32_t st = strides ? r(200) : 0, div = inst ? r(4) : 0; s.ilBindings[i] = N(IlBinding)(b, st, VkVertexInputRate(inst), div); }
  for (uint32_t i = 0; i < attributes; i++) { uint32_t l; do l = r(12); while (locs >> l & 1); if (r(50)) locs |= 1u << l; uint32_t slot = r(50) ? slots[r(slots.size())] : r(32), fmt = 1 + r(123), off = r(2048); s.ilAttributes[i] = N(IlAttribute)(l, slot, VkFormat(fmt), off); }
  if (!r(3)) { s.il = N(IlInfo)(12, 1); s.ilBindings[0] = N(IlBinding)(0, 64, VK_VERTEX_INPUT_RATE_VERTEX, 0); for (uint32_t l = 0; l < 12; l++) s.ilAttributes[l] = N(IlAttribute)(l, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 4 * l); }
  return s;
}

static void addText(StubVk& t, const char* s) { t.add({ 30 }); for (; *s; s++) t.add({ uint64_t(uint8_t(*s)) }); }

/// Hashes and comparisons of the state objects
static void compareStates(PipeVk& t, N(Device)& dev, const State& a, const State& b, const Shaders& sh) {
  N(GraphicsPipelineVertexInputState) va(&dev, a, sh), vb(&dev, b, sh); t.add({ 80, va.hash(), va.eq(vb), va.eq(va) });
  N(GraphicsPipelineFragmentOutputState) fa(&dev, a, sh), fb(&dev, b, sh); t.add({ 81, fa.hash(), fa.eq(fb), fa.eq(fa) });
  N(GraphicsPipelineDynamicState) da(&dev, a, sh), db(&dev, b, sh); t.add({ 82, da.hash(), da.eq(db), da.eq(da) });
  N(GraphicsPipelineShaderState) sa(sh, a), sb(sh, b); t.add({ 83, sa.eq(sb), sa.vsInfo.hash(), sa.fsInfo.hash() });
  N(GraphicsPipelinePreRasterizationState) pa = PRERASTER(dev, a, sh), pb = PRERASTER(dev, b, sh); t.add({ 84, pa.eq(pb), pa.hash() == pb.hash() });
  N(PipelineSpecConstantState) ca(0xfffff, a.sc), cb(0xfffff, b.sc); t.add({ 85, ca.hash(), ca.eq(cb) });
}

/// Changes one thing of a state
static State mutate(Rng& r, State s) {
  State o = rndState(r); auto copy = [](auto& d, const auto& f) { std::copy(std::begin(f), std::end(f), std::begin(d)); };
  switch (r(9)) { case 0: s.ia = o.ia; break; case 1: s.rs = o.rs; break; case 2: s.ms = o.ms; break; case 3: s.om = o.om; break; case 4: s.rt = o.rt; break; case 5: s.sc = o.sc; break; case 6: copy(s.omBlend, o.omBlend); break; case 7: copy(s.omSwizzle, o.omSwizzle); break; case 8: s.il = o.il; copy(s.ilBindings, o.ilBindings); copy(s.ilAttributes, o.ilAttributes); break; }
  return s;
}

static void wait(Manager& m) { for (;;) { auto s = m.getWorkerStats(); if (s.tasksCompleted == s.tasksTotal) return; std::this_thread::yield(); } }

static void addPipeline(PipeVk& t, Pipeline& p) {
  auto* l = p.getLayout(); auto b = p.getGlobalBarrier(State()); t.add({ 90, uint64_t(p.flags().raw()), p.getSpecConstantMask(), b.stages, b.access, l->getHazardousStageMask(), l->getNonemptyStageMask() });
  for (int i = 0; i < 2; i++) { auto* x = l->getLayout(N(PipelineLayoutType)(i)); t.add({ x ? uint64_t(x->getPipelineLayout()) : ~0ull }); } addText(t, p.debugName());
}

static N(Device)* g_trial;
/// A shader whose bindings are valid. An exception would end the worker thread of upstream, and wait() would never return.
static Rc<Shader> goodShader(Rng& r, const std::vector<Module>& mods, uint32_t stage, Manager& m) {
  N(Device)* d = g_trial; for (;;) { Rc<Shader> s = rndShader(r, mods, stage); try { N(PipelineBindings) b(d, &m, s->getLayout()); return s; } catch (const N(Error)&) { } } }

/// Sets everything of a device that both the real and the throw-away one need
static void setup(N(Device)& d) { d.stages = 0xff8; d.samplerSet = VkDescriptorSetLayout(uintptr_t(0x501)); d.reserved = 4096; setProps(d); d.vk.slot = 128; }

static void runCase(uint64_t seed, const std::vector<Module>& mods, Trace& out, Counts& n) {
  Rng r{ (seed + 1) * 0x9E3779B97F4A7C15ull }; for (int i = 0; i < 4; i++) r();
  N(Device) dev; auto& t = dev.vk; uint32_t model = r(3); dev.heap = model == 2; dev.buffer = model == 1; dev.gpl = r(6); dev.locations = r(2); dev.track = r(2); dev.mixed = r(3) == 0; dev.hints.preferDescriptorByteOffsets = r(2); dev.formatSeed = r();
  setup(dev);
  dev.conf.enableGraphicsPipelineLibrary = Tristate(r(5) ? -1 : 1); dev.conf.numCompilerThreads = 1; if (!r(10)) dev.adap.driver = VK_DRIVER_ID_MESA_TURNIP;
  auto& e = dev.feat.extExtendedDynamicState3; e.extendedDynamicState3DepthClipEnable = r(2); e.extendedDynamicState3RasterizationSamples = r(3) != 0; e.extendedDynamicState3SampleMask = r(3) != 0; e.extendedDynamicState3AlphaToCoverageEnable = r(2);
  dev.feat.core.features.depthBounds = r(2); dev.feat.vk13.pipelineCreationCacheControl = r(4) != 0; dev.feat.extShaderModuleIdentifier.shaderModuleIdentifier = r(4) != 0;
  dev.feat.extVertexAttributeDivisor.vertexAttributeInstanceRateDivisor = r(3) != 0; dev.feat.extConservativeRasterization = r(2); dev.info.extConservativeRasterization.primitiveUnderestimation = r(2);
  N(Device) trial = dev; g_trial = &trial; Manager tm(&trial); trial.manager = &tm;
  { Manager m(&dev); dev.manager = &m; std::vector<Rc<Shader>> vs, fs, cs; std::vector<State> states;
    for (int i = 0; i < 2; i++) { vs.push_back(goodShader(r, mods, 1, tm)); fs.push_back(goodShader(r, mods, 16, tm)); states.push_back(rndState(r)); } cs.push_back(goodShader(r, mods, 32, tm)); fs.push_back(nullptr);
    // Upstream releases libraries that it did not acquire if a pipeline has no rasterization or
    // cannot be created, and keeps those of a failed link until the end. The port does not, so with
    // tracking neither may happen.
    bool discard = false; for (auto& v : vs) { Shaders s; s.vs = v; discard = discard || s.hasRasterizerDiscard(); }
    if (discard) dev.track = false; if (!dev.track && !r(3)) t.failMask = r() & r() & r();
    for (int k = 3 + r(8); k; k--) { t.cached = r(2) || dev.track; t.add({ 91, uint64_t(k) });
      try { switch (r(8)) {
        case 0: m.registerShader(r(2) ? vs[r(2)] : fs[r(2)]); break;
        case 1: m.requestCompileShader(r(3) ? r(2) ? vs[r(2)] : fs[r(2)] : cs[0]); break;
        case 2: { typename std::remove_reference_t<decltype(*m.createComputePipeline({ }))>* p = m.createComputePipeline({ cs[0] }); N(ComputePipelineStateInfo) s; s.sc = states[r(states.size())].sc;
          t.add({ 92, uint64_t(p->getPipelineHandle(s)), uint64_t(p->getPipelineHandle(s)), p->getSpecConstantMask() }); addText(t, p->debugName()); } break;
        case 3: { Shaders sh; sh.vs = vs[r(2)]; sh.fs = fs[r(3)]; const State& a = states[r(states.size())]; compareStates(t, dev, a, r(4) ? mutate(r, a) : a, sh); } break;
        case 4: { Shaders sh; sh.vs = vs[r(2)]; sh.fs = fs[r(3)]; auto* p = m.createGraphicsPipeline(sh); p->acquirePipeline(); p->compilePipeline(states[r(states.size())]); p->releasePipeline(); } break;
        default: { states.push_back(r(2) ? rndState(r) : mutate(r, states[r(states.size())])); Shaders sh; sh.vs = vs[r(2)]; sh.fs = fs[r(3)]; auto* p = m.createGraphicsPipeline(sh); addPipeline(t, *p); n.pipelines++;
          const State& s = states[r(states.size())]; p->acquirePipeline();
          // Upstream compiles missing libraries on this thread. The port has two workers do that at the same time, so do it before, in one order.
          for (auto& x : { sh.vs, sh.fs }) { N(ShaderPipelineLibraryKey) key; if (x != nullptr) key.addShader(x); m.createShaderPipelineLibrary(key)->compilePipeline(); }
          (void)p->getPipelineHandle(s); wait(m); auto h = p->getPipelineHandle(s); wait(m); n.handles++;
          t.add({ 93, uint64_t(h.handle), uint64_t(h.type) }); for (uint32_t i = 0; i < 8; i++) t.add({ uint64_t(h.attachments.getColorAccess(i)) }); auto b = p->getGlobalBarrier(s); t.add({ b.stages, b.access });
          (!h.handle ? n.null : uint64_t(h.type) ? n.full : n.linked)++; if (r(3)) p->releasePipeline(); } break;
      } } catch (const N(Error)&) { n.errors++; t.add({ 98 }); } catch (const std::exception&) { n.other++; t.add({ 99 }); }
      wait(m); t.flush(); auto c = m.getPipelineCount(); auto w = m.getWorkerStats(); t.add({ c.numGraphicsPipelines, c.numGraphicsLibraries, c.numComputePipelines, w.tasksTotal, w.tasksCompleted }); }
    for (auto& s : vs) t.add({ s->needsCompile() }); m.stopWorkerThreads(); }
  t.flush(); t.add({ r() }); out.swap(t.trace);
}
}
