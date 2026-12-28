// The same random pipelines for both halves. N(x) is the type x of this half. Types with the same
// name differ between the halves, so they must not have external linkage.
namespace {
using Desc = N(ShaderDescriptor); using Block = N(PushDataBlock); using Builder = N(PipelineLayoutBuilder); using Bind = N(ShaderBinding);
using SetLay = N(DescriptorSetLayout); using SetKey = N(DescriptorSetLayoutKey); using PLay = N(PipelineLayout); using PKey = N(PipelineLayoutKey); using LType = N(PipelineLayoutType);
static uint64_t g_valid, g_errors;

static void addText(StubVk& t, std::string s) { if (s.size() > 4 && s.substr(1, 3) == "xvk" || s.substr(0, 4) == "Swvk") s = s.substr(4); t.add({ 30, s.size() }); for (char c : s) t.add({ uint64_t(c) }); }
static void addBlock(StubVk& t, const Block& b) { t.add({ b.getStageMask(), b.getAlignment(), b.getOffset(), b.getSize(), b.getResourceDwordMask() }); }
static void addRange(StubVk& t, Range r) { t.add({ 31, r.n }); for (size_t i = 0; i < r.n; i++) { uint64_t w[2]; memcpy(w, &r.p[i], 16); t.add({ w[0], w[1] }); } }

struct Factory final : FACTORY {
  N(Device)* dev; std::vector<std::pair<SetKey, std::unique_ptr<SetLay>>> sets; std::vector<std::pair<PKey, std::unique_ptr<PLay>>> layouts;
  // Set layouts are identified by their number, since addresses differ
  uint64_t id(const SetLay* l) { for (size_t i = 0; i < sets.size(); i++) if (sets[i].second.get() == l) return i + 1; return 0; }
  const SetLay* createDescriptorSetLayout(const SetKey& k) override {
    auto& t = dev->vk; t.add({ 32, k.getBindingCount(), k.hash() });
    for (uint32_t i = 0; i < k.getBindingCount(); i++) t.add({ k.getBinding(i).hash() });
    for (auto& s : sets) if (s.first.eq(k)) return s.second.get();
    sets.emplace_back(k, std::make_unique<SetLay>(dev, k)); auto* l = sets.back().second.get();
    t.add({ 33, l->isEmpty(), l->getBindingCount(), uint64_t(l->getSetLayout()), uint64_t(l->getSetUpdateTemplate()), l->getMemorySize() });
    for (uint32_t i = 0; i <= l->getBindingCount(); i++) t.add({ uint64_t(l->getBindingInfo(i).descriptorType), l->getBindingInfo(i).offset });
    return l;
  }
  const PLay* createPipelineLayout(const PKey& k) override {
    auto& t = dev->vk; t.add({ 34, uint64_t(k.getType()), uint64_t(k.getFlags().raw()), k.getStageMask(), k.getPushDataMask(), k.getDescriptorSetCount(), k.getVaBindingCount() });
    for (uint32_t i = 0; i < 6; i++) addBlock(t, k.getPushDataBlock(i));
    for (uint32_t i = 0; i < 2; i++) t.add({ id(k.getDescriptorSetLayout(i)) });
    for (uint32_t i = 0; i < k.getVaBindingCount(); i++) t.add({ k.getVaBinding(i).hash() });
    layouts.emplace_back(k, std::unique_ptr<PLay>(newLayout(dev, k))); return layouts.back().second.get();
  }
};

static void traceLayout(Factory& f, const PLay& l, Rng& r) {
  auto& t = f.dev->vk;
  t.add({ 35, uint64_t(l.getBindPoint()), l.getShaderStageMask(), uint64_t(l.getPipelineLayout()), l.usesSamplerHeap(), f.id(l.getDescriptorSetLayout(0)), f.id(l.getDescriptorSetLayout(1)),
    l.getDescriptorOffsetShift(), l.getDescriptorMemorySize(), l.getSpecDataMemorySize(), l.getPushDataMask(), l.needsPushDataGather() });
  addBlock(t, l.getPushData()); for (uint32_t i = 0; i < 6; i++) addBlock(t, l.getPushDataBlock(i));
  auto m = l.getMappingInfo(); t.add({ uint64_t(m.sType), m.mappingCount });
  for (uint32_t i = 0; i < m.mappingCount; i++) { auto& e = m.pMappings[i];
    t.add({ uint64_t(e.sType), uint64_t(e.pNext), e.descriptorSet, e.firstBinding, e.bindingCount, e.resourceMask, uint64_t(e.source) });
    std::array<uint32_t, sizeof(e.sourceData) / 4> w; memcpy(w.data(), &e.sourceData, sizeof(w)); for (auto x : w) t.add({ x }); }
  std::array<uint8_t, 256> d, a, b; for (int i = 0; i < 256; i++) { d[i] = r(); a[i] = r(); b[i] = r(); }
  gather(l, d, a, b); for (auto x : d) t.add({ x });
  if (l.getSpecDataMemorySize()) { std::vector<uint8_t> s(l.getSpecDataMemorySize() + 16, 0xcc); std::array<uint32_t, 20> v; for (auto& x : v) x = r(); spec(l, s, v); for (auto x : s) t.add({ x }); }
}

static Desc rndDesc(Rng& r, uint32_t stage, bool strange) {
  static const VkDescriptorType ty[] = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT };
  N(BindingInfo) i; bool push = r(4) == 0;
  i.set = r(3); i.binding = r(24); i.resourceIndex = r(2000); i.viewType = r(2) ? VkImageViewType(r(7)) : VK_IMAGE_VIEW_TYPE_MAX_ENUM;
  i.descriptorType = ty[r(7)]; i.descriptorCount = r(8) ? 1 + r(3) : r(5); i.access = r(3) ? VK_ACCESS_SHADER_READ_BIT : r(128); i.accessOp = mkOp(r(3) ? 0 : r(10));
  uint32_t fl = (i.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || r(8) == 0) | r(2) << 1;
  if (push) { i.descriptorType = r(2) ? VK_DESCRIPTOR_TYPE_SAMPLER : ty[4 + r(2)]; i.descriptorCount = r(3); fl |= 4; i.blockOffset = Block::computeBlockOffsetForStage(stage) + 4 * r(strange ? 12 : 2); }
  if (strange && !r(12)) i.descriptorType = r(2) ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  i.flags = mkFlags(fl); return Desc(i, stage);
}

static Trace run() {
  Trace out; Rng r{ 0xD1B54A32D192ED03ull };
  for (int n = 0; n < 20000; n++) {
    N(Device) dev; auto& t = dev.vk; g_vk = &t;
    uint32_t model = r(3); dev.heap = model == 2; dev.buffer = model == 1; dev.gpl = r(2); dev.hints.preferDescriptorByteOffsets = r(2);
    dev.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | (r(4) ? VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT | VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT | VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT : 0);
    dev.samplerSet = VkDescriptorSetLayout(uintptr_t(0x501)); dev.specSet = VkDescriptorSetLayout(uintptr_t(0x502)); dev.reserved = 256 * r(100);
    dev.info.core.properties.limits.minUniformBufferOffsetAlignment = 1ull << r(9);
    std::array<std::array<uint16_t, 2>, 11> types; static const uint16_t sizes[] = { 4, 8, 16, 24, 32, 48, 64, 96, 128, 256 };
    for (auto& x : types) { x[0] = sizes[r(10)]; x[1] = model == 1 ? 1 : (x[0] & -x[0]) >> r(2); }
    setProps(dev, types, 64ull << r(3)); t.slot = 64 << r(3); t.header = 16 * r(4);
    { VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 63, nullptr }; t.sets[0x502] = { b }; t.slot = std::max(t.slot, 128u); }
    if (!r(20)) t.failSet = 1 + r(3); if (!r(20)) t.failLayout = 1 + r(2);

    bool compute = !r(5), strange = !r(8); Builder b; uint32_t stages = compute ? 32 : r(4) ? 17 | r(32) : 1 + r(31); if (!(stages & 32) && !(dev.stages & VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT)) stages = stages & 17 ? stages & 17 : 17;
    for (uint32_t s = 1; s < 64; s <<= 1) if (stages & s) {
      Builder one(s); std::vector<Desc> v;
      uint32_t base = Block::computeBlockOffsetForStage(s);
      if (r(5)) one.addPushData(Block(s, base, 4 * (2 + r(8)), 4u << r(2), r(16)));
      if (s != 32 && r(3)) one.addPushData(Block(31 & (stages | 17), 4 * r(3), 4 * r(6), 4, 0));
      for (int k = r(3); k; k--) { v.clear(); for (int i = r(5); i; i--) v.push_back(rndDesc(r, s, strange)); addBindings(one, v); }
      if (r(2)) one.addSamplerHeap(Bind(s, 14, r(2))); if (r(2)) one.addSpecDataBuffer(Bind(s, 13, r(2)));
      if (r(16)) b.addLayout(one); else { Builder again(s); again.addLayout(one); again.addLayout(one); b.addLayout(again); }
    }
    t.add({ 40, b.getStageMask(), b.getPushDataMask(), b.getSamplerHeapBindingCount(), b.getSpecDataBindingCount() }); addRange(t, b.getBindings());
    for (uint32_t i = 0; i < 6; i++) addBlock(t, b.getPushDataBlock(i));
    for (uint32_t i = 0; i < b.getSamplerHeapBindingCount(); i++) t.add({ b.getSamplerHeapBinding(i).hash() });
    for (uint32_t i = 0; i < b.getSpecDataBindingCount(); i++) t.add({ b.getSpecDataBinding(i).hash() });

    { Factory f; f.dev = &dev;
      try {
        N(PipelineBindings) p(&dev, &f, b); g_valid++;
        t.add({ 41, p.getNonemptyStageMask(), p.getDescriptorCount(), p.getHazardousStageMask(), p.getGlobalBarrier().stages, p.getGlobalBarrier().access }); addRange(t, p.getReadWriteResources());
        for (int i = 0; i < 6; i++) addRange(t, p.getReadOnlyResourcesForStage(VkShaderStageFlagBits(1 << i)));
        for (uint32_t ty = 0; ty < 2; ty++) { auto y = LType(ty); auto* map = p.getBindingMap(y); t.add({ 42, p.getLayout(y) != nullptr });
          for (uint32_t s = 0; s < 2; s++) { addRange(t, p.getAllDescriptorsInSet(y, s)); addRange(t, p.getResourcesInSet(y, s)); addRange(t, p.getUniformBuffersInSet(y, s)); }
          addRange(t, p.getSamplers(y)); addRange(t, p.getVaBindings(y));
          for (uint32_t s = 1; s < 64; s <<= 1) { N(DescriptorState) st; st.dirtyViews(s); t.add({ p.getDirtySetMask(y, st) }); st.dirtyBuffers(s); t.add({ p.getDirtySetMask(y, st) });
            for (uint32_t o = 0; o < 256; o += 4) t.add({ map->mapPushData(s, o) });
            for (uint32_t set : { 0, 1, 2, 13, 14 }) for (uint32_t k = 0; k < 24; k++) { auto* m = map->mapBinding(Bind(s, set, k)); t.add({ m ? m->hash() : ~0ull }); } }
          if (p.getLayout(y)) traceLayout(f, *p.getLayout(y), r); }
      } catch (const N(Error)& e) { g_errors++; addText(t, what(e)); }

      // Built-in layouts are created from a key
      try { SetKey k; for (int i = r(4); i; i--) k.add(N(DescriptorSetLayoutBinding)(VkDescriptorType(1 + r(7) + (0)), r(4), r(64)));
        const SetLay* l = f.createDescriptorSetLayout(k); std::vector<const SetLay*> sl; if (r(2)) sl.push_back(r(2) ? l : nullptr); if (r(2)) sl.push_back(l);
        std::vector<Block> bl; if (r(3)) { uint32_t st = 1u << r(6); // Per-stage data has to fit in the 256 bytes that are gathered from
          bl.push_back(Block(st, 0, 4 * r(std::min(30u, (256 - Block::computeBlockOffsetForStage(st)) / 4)), 4, r())); }
        traceLayout(f, *f.createPipelineLayout(mkKey(2, r(2), r(64), bl, sl)), r);
      } catch (const N(Error)& e) { g_errors++; addText(t, what(e)); }
    }
    { N(DescriptorPool) p(&dev); uint64_t id = 1; t.setsPerPool = 1 + r(5);
      for (int i = r(60); i; i--) switch (r(8)) {
        case 0: p.notifyCompletion(id - std::min<uint64_t>(id, r(4))); break;
        case 1: t.add({ 43, setCount(p) }); break;
        case 2: t.failAlloc = r(6) ? 0 : 1; break;
        default: { id += r(2); auto l = VkDescriptorSetLayout(uintptr_t(r(9) + 1));
          // A failure in a new pool is an error
          try { t.add({ 44, uint64_t(p.alloc(id, l)) }); } catch (const N(Error)& e) { g_errors++; addText(t, what(e)); } }
      } }
    out.insert(out.end(), t.trace.begin(), t.trace.end());
  }
  return out;
}
}
