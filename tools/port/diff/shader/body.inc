// One random case, the same for both halves. N(x) is the type x of this half. Types with the same
// name differ between the halves, so they must not have external linkage.
namespace {
using Info = N(BindingInfo); using Block = N(PushDataBlock); using Bind = N(ShaderBinding); using Shader = N(Shader); using Link = N(ShaderLinkage);
using SetLay = N(DescriptorSetLayout); using SetKey = N(DescriptorSetLayoutKey); using PLay = N(PipelineLayout); using PKey = N(PipelineLayoutKey);
using Library = N(ShaderPipelineLibrary); using LibKey = N(ShaderPipelineLibraryKey);

struct Factory final : FACTORY {
  N(Device)* dev; std::vector<std::pair<SetKey, std::unique_ptr<SetLay>>> sets; std::vector<std::pair<PKey, std::unique_ptr<PLay>>> layouts;
  ~Factory() { layouts.clear(); }
  const SetLay* createDescriptorSetLayout(const SetKey& k) override { for (auto& s : sets) if (s.first.eq(k)) return s.second.get();
    sets.emplace_back(k, std::make_unique<SetLay>(dev, k)); return sets.back().second.get(); }
  const PLay* createPipelineLayout(const PKey& k) override { for (auto& s : layouts) if (s.first.eq(k)) return s.second.get();
    layouts.emplace_back(k, std::unique_ptr<PLay>(newLayout(dev, k))); return layouts.back().second.get(); }
};

static void addText(StubVk& t, std::string s) { t.add({ 30, s.size() }); for (char c : s) t.add({ uint64_t(uint8_t(c)) }); }
static void addError(StubVk& t, std::string s) { if (s.substr(0, 4) == "DXVK" || s.substr(0, 4) == "SWVK") s = s.substr(4); addText(t, s); }
static void addCode(StubVk& t, const SpirvCodeBuffer& c) { t.add({ 31, c.dwords() }); t.trace.insert(t.trace.end(), c.data(), c.data() + c.dwords()); }
static void addIo(StubVk& t, const N(ShaderIo)& io) { t.add({ 32, io.getVarCount(), io.computeMask() });
  for (uint32_t i = 0; i < io.getVarCount(); i++) { const auto& v = io.getVar(i); t.add({ uint64_t(v.builtIn), v.location, v.componentIndex, v.componentCount, v.isPatchConstant, v.semanticIndex, v.hash() }); } }
static void addBlock(StubVk& t, const Block& b) { t.add({ b.getStageMask(), b.getAlignment(), b.getOffset(), b.getSize(), b.getResourceDwordMask() }); }
static void addShader(StubVk& t, Shader& s) {
  const auto& m = s.metadata(); t.add({ 33, uint64_t(m.stage), uint64_t(m.flags.raw()) & ~2ull, m.specConstantMask, uint64_t(m.inputTopology), uint64_t(m.outputTopology), m.flatShadingInputs, m.patchVertexCount, s.getCookie(), s.needsCompile() });
  addIo(t, m.inputs); addIo(t, m.outputs); addText(t, s.debugName()); std::ostringstream o; s.dump(o); addText(t, o.str());
  auto l = s.getLayout(); t.add({ 34, l.getStageMask(), l.getPushDataMask(), l.getSamplerHeapBindingCount(), l.getSpecDataBindingCount() });
  for (uint32_t i = 0; i < 6; i++) addBlock(t, l.getPushDataBlock(i));
  for (uint32_t i = 0; i < l.getSamplerHeapBindingCount(); i++) t.add({ l.getSamplerHeapBinding(i).hash() });
  for (uint32_t i = 0; i < l.getSpecDataBindingCount(); i++) t.add({ l.getSpecDataBinding(i).hash() });
  Range r(l.getBindings()); t.add({ 35, r.n }); for (size_t i = 0; i < r.n; i++) { uint64_t w[2]; memcpy(w, &r.p[i], 16); t.add({ w[0], w[1] }); }
}

// Sets and bindings in a module, its stage, and the offsets of its push data
struct Facts { uint32_t stage = 0; std::vector<std::array<uint32_t, 2>> bindings; };
static Facts scan(const Module& m) {
  Facts f; std::map<uint32_t, std::array<uint32_t, 2>> b;
  for (size_t i = 5; i < m.size(); i += m[i] >> 16) { uint32_t op = m[i] & 0xffff;
    if (op == 15) f.stage = m[i + 1] == 5 ? 32 : 1u << m[i + 1];
    if (op == 71 && m[i + 2] == 34) b[m[i + 1]][0] = m[i + 3];
    if (op == 71 && m[i + 2] == 33) b[m[i + 1]][1] = m[i + 3]; }
  for (auto& e : b) f.bindings.push_back(e.second); return f;
}

static Rc<Shader> rndShader(Rng& r, const Module& m, const Facts& f) {
  static const VkDescriptorType ty[] = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
  std::vector<Info> b; uint32_t base = Block::computeBlockOffsetForStage(f.stage);
  for (auto& e : f.bindings) if (r(8)) { Info i; i.set = e[0]; i.binding = e[1]; i.resourceIndex = r(99); i.descriptorType = ty[r(4)]; i.descriptorCount = 1 + r(3); i.viewType = VkImageViewType(r(7)); i.access = r(3) ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_SHADER_WRITE_BIT; b.push_back(i); }
  auto pick = [&] { if (f.bindings.empty() || !r(6)) return Bind(r(2) ? f.stage : 63, r(4), r(6)); auto& e = f.bindings[r(f.bindings.size())]; return Bind(r(8) ? 63 : r(64), e[0], e[1]); };
  Block shared, local; if (r(4)) shared = Block(0, 4 * r(4), 4 * r(16), 4, 0); if (r(4)) local = Block(f.stage, r(2) ? base : 64 * r(4), 4 * (1 + r(12)), 4, r(16));
  Bind heap = r(3) ? Bind() : pick(), spec = r(3) ? pick() : Bind();
  return newShader(b, r(3) ? r(256) : 0, shared, local, heap, spec, r(5) ? 3 : r(40), r(3) ? "" : "name " + std::to_string(r(10)), m);
}

static Link rndLinkage(Rng& r) {
  Link l; l.fsDualSrcBlend = !r(3); l.fsFlatShading = !r(2); l.sampleLocations = !r(2); l.semanticIo = !r(4);
  static const VkPrimitiveTopology top[] = { VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_MAX_ENUM };
  l.inputTopology = top[r(7)]; uint32_t dense = r(5);
  for (uint32_t i = 0; i < 10; i++) if (r(5) < dense) { N(ShaderIoVar) v; v.location = i; v.componentCount = 1 + r(4); l.prevStageOutputs.add(std::move(v)); }
  if (!r(3)) { N(ShaderIoVar) v; v.builtIn = spv::BuiltInPosition; v.componentCount = 4; l.prevStageOutputs.add(std::move(v)); }
  uint32_t odd = r(4); auto c = [&] { return r(4) < odd ? VkComponentSwizzle(r(7)) : VK_COMPONENT_SWIZZLE_IDENTITY; };
  for (auto& s : l.rtSwizzles) { s.r = c(); s.g = c(); s.b = c(); s.a = c(); }
  return l;
}

static void patchCase(Rng& r, StubVk& t, const Module& m) {
  Facts f = scan(m); Rc<Shader> s = rndShader(r, m, f); addShader(t, *s);
  for (int n = 1 + r(3); n; n--) {
    N(ShaderBindingMap) map; for (auto& e : f.bindings) if (r(8)) map.addBinding(Bind(f.stage, e[0], e[1]), Bind(63, r(6), r(200)));
    for (int k = r(3); k; k--) map.addPushData(Block(r(3) ? f.stage | 1 : r(64), 32 * r(6), 4 * r(33), 4, 0), 4 * r(80));
    if (r(6)) { Link l = rndLinkage(r), o = r(2) ? l : rndLinkage(r); t.add({ 36, l.hash(), l.eq(o) }); addCode(t, s->getCode(&map, &l)); }
    else addCode(t, s->getCode(&map, nullptr));
  }
}

static void libraryCase(Rng& r, N(Device)& dev, const std::vector<Module>& mods) {
  auto& t = dev.vk; Factory f; f.dev = &dev; LibKey key; std::vector<uint32_t> stages; std::vector<Rc<Shader>> shaders;
  static const uint32_t sets[] = { 1, 1, 1, 16, 16, 16, 32, 32, 9, 7, 15, 8, 6, 0 }; uint32_t mask = sets[r(14)];
  for (uint32_t s = 1; s < 64; s <<= 1) if (mask & s) for (;;) { auto& m = mods[r(mods.size())]; Facts x = scan(m); if (x.stage != s) continue; shaders.push_back(rndShader(r, m, x)); key.addShader(shaders.back()); stages.push_back(s); break; }
  t.add({ 40, key.getShaderCount(), key.hash(), key.hasRasterizerDiscard(), key.findLastPreRasterShader() ? key.findLastPreRasterShader()->getCookie() : 0 });
  if (stages.empty()) stages.push_back(16);
  Stats stats; { Library lib = LIBRARY(dev, f, stats, key); int uses = 0; bool compiled = false;
    try { for (int n = 1 + r(8); n; n--) { t.vkOps(r()); switch (r(4)) {
      case 0: if (uses) { lib.releasePipelineHandle(); uses--; } break;
      case 1: lib.compilePipeline(); compiled = true; break;
      case 2: if (compiled) { auto i = lib.getModuleIdentifier(VkShaderStageFlagBits(stages[r(stages.size())])); t.add({ 41, i.identifierSize }); for (uint32_t k = 0; k < i.identifierSize; k++) t.add({ i.identifier[k] }); } break;
      case 3: { auto h = lib.acquirePipelineHandle(); uses++; compiled = true; t.add({ 42, uint64_t(h.handle), h.handle ? h.linkFlags : 0 }); } break;
    } } g_libraries++; } catch (const N(Error)& e) { g_errors++; addError(t, what(e)); }
    addStats(t, f, stats); for (auto& s : shaders) t.add({ s->needsCompile() });
  }
}

static void runCase(uint64_t seed, const std::vector<Module>& mods, Trace& out) {
  Rng r{ (seed + 1) * 0x9E3779B97F4A7C15ull }; for (int i = 0; i < 4; i++) r();
  N(Device) dev; auto& t = dev.vk; uint32_t model = r(3); dev.heap = model == 2; dev.buffer = model == 1; dev.gpl = r(8); dev.locations = r(2); dev.track = r(2); dev.hints.preferDescriptorByteOffsets = r(2);
  dev.stages = 0xff8; dev.samplerSet = VkDescriptorSetLayout(uintptr_t(0x501)); dev.specSet = VkDescriptorSetLayout(uintptr_t(0x502)); dev.reserved = 4096; setProps(dev);
  { VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 63, nullptr }; t.sets[0x502] = { b }; t.slot = 128; }
  auto& e = dev.feat.extExtendedDynamicState3; e.extendedDynamicState3DepthClipEnable = r(2); e.extendedDynamicState3RasterizationSamples = r(3) != 0; e.extendedDynamicState3SampleMask = r(3) != 0; e.extendedDynamicState3AlphaToCoverageEnable = r(2);
  dev.feat.core.features.depthBounds = r(2); dev.feat.vk13.pipelineCreationCacheControl = r(4) != 0; dev.feat.extShaderModuleIdentifier.shaderModuleIdentifier = r(4) != 0;
  try { if (r(3)) patchCase(r, t, mods[r(mods.size())]); else libraryCase(r, dev, mods); }
  catch (const N(Error)& e) { g_errors++; addError(t, what(e)); } catch (const std::exception&) { g_thrown++; t.add({ 99 }); }
  t.add({ r() }); out.swap(t.trace);
}
}
