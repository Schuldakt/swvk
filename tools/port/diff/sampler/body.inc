// The same random inputs for both halves. N(x) is the type x of this half. Types with the same
// name differ between the halves, so they must not have external linkage.
namespace {
using Key = N(SamplerKey); using Pool = N(SamplerPool); using Sampler = N(Sampler); using Heap = N(ResourceDescriptorHeap); using Range = N(ResourceDescriptorRange);
static uint64_t g_samplers, g_defaults, g_recycled;

static float rndFloat(Rng& r, float range) {
  static const float odd[] = { 0.0f, -0.0f, INFINITY, -INFINITY, NAN, 15.998f, 16.0f, 31.998f, -32.0f, 0.001953125f, -0.001953125f, 1e30f };
  if (!r(8)) return odd[r(12)];
  if (!r(8)) { uint32_t u = r(); float f; memcpy(&f, &u, 4); return f; }
  return (float(r(1 << 20)) / float(1 << 19) - 1.0f) * range;
}

// kind 0: anything; kind 1: always a custom border color, also after the swizzle
static Key rndKey(Rng& r, int kind) {
  Key k; k.setFilter(VkFilter(r(2)), VkFilter(r(2)), VkSamplerMipmapMode(r(2))); k.setAniso(r(4) ? r(20) : r());
  auto mode = [&] { return VkSamplerAddressMode(kind ? 3 : r(3) ? r(3) : 3 + r(2)); };
  auto a = mode(), b = mode(), c = mode(); k.setAddressModes(a, b, c);
  float lo = rndFloat(r, 20), hi = rndFloat(r, 20), bias = rndFloat(r, 40); k.setLodRange(lo, hi, bias);
  bool cmp = !r(3); auto op = VkCompareOp(r(8)); k.setDepthCompare(cmp, op); k.setReduction(VkSamplerReductionMode(r(4) ? 0 : r(3)));
  k.setUsePixelCoordinates(!r(5)); k.setLegacyCubeFilter(!r(3));
  VkClearColorValue col; static const float simple[] = { 0, 0, 1, 1, -0.0f, 0.5f };
  if (kind) { static const float some[] = { 0.25f, 0.5f, 0.75f }; for (auto& x : col.float32) x = some[r(3)]; }
  else if (r(2)) for (auto& x : col.float32) x = simple[r(6)]; else for (auto& x : col.float32) x = rndFloat(r, 2);
  k.setBorderColor(col);
  static const VkFormat fmt[] = { VK_FORMAT_UNDEFINED, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_D32_SFLOAT, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK, VK_FORMAT_A4R4G4B4_UNORM_PACK16, VkFormat(0x7ffffff0) };
  auto sw = [&](int i) { return VkComponentSwizzle(kind ? 0 : r(7)); };
  VkComponentMapping m; m.r = sw(0); m.g = sw(1); m.b = sw(2); m.a = sw(3);
  if (kind) { uint32_t s = r(4); m = { VkComponentSwizzle(3 + s), VkComponentSwizzle(3 + (s + 1) % 4), VkComponentSwizzle(3 + (s + 2) % 4), VkComponentSwizzle(3 + (s + 3) % 4) }; }
  k.setViewProperties(m, fmt[kind ? 1 + r(3) : r(9)]); return k;
}

static void traceKey(StubVk& t, const Key& k) { uint32_t w[8]; static_assert(sizeof(k) == 32); memcpy(w, &k, 32); for (auto x : w) t.add({ x }); t.add({ k.hash() }); }

static void setup(N(Device)& d, Rng& r, uint32_t model) {
  auto& f = d.feat; f.extCustomBorderColor.customBorderColors = r(4) != 0; f.extCustomBorderColor.customBorderColorWithoutFormat = r(2); f.extNonSeamlessCubeMap.nonSeamlessCubeMap = r(2);
  f.extBorderColorSwizzle.borderColorSwizzle = r(2); f.extBorderColorSwizzle.borderColorSwizzleFromImage = r(2);
  d.heap = model == 2; d.buffer = model == 1; d.cuda = d.heap && r(2); d.vk.header = 16 * r(5); d.vk.slot = 32 << r(3);
  auto& h = d.info.extDescriptorHeap; h.samplerDescriptorAlignment = 8 << r(5); h.samplerDescriptorSize = 4 * (1 + r(32)); h.minSamplerHeapReservedRange = 64 * r(40);
  h.minResourceHeapReservedRange = 64 * r(1000); h.maxResourceHeapSize = h.minResourceHeapReservedRange + (r(2) ? 1 << 30 : 65536 + r(16 << 20));
  d.info.extDescriptorBuffer.samplerDescriptorSize = 4 * (1 + r(32)); d.info.extDescriptorBuffer.maxResourceDescriptorBufferRange = r(2) ? 1 << 30 : 65536 + r(16 << 20);
  d.info.extCustomBorderColor.maxCustomBorderColorSamplers = 1 + r(300);
  for (int i = r(4); i; i--) d.vk.colors[r(20)] = 1; // registered by somebody else
}

static void samplers(Trace& out, Rng& r, uint32_t model, int kind, uint32_t keyCount, uint32_t slots, uint32_t steps, bool toTheEnd) {
  auto dev = std::make_unique<N(Device)>(); setup(*dev, r, model); auto& t = dev->vk; g_vk = &t;
  if (kind) { dev->feat.extCustomBorderColor.customBorderColors = true; }
  std::vector<Key> keys; for (uint32_t i = 0; i < keyCount; i++) keys.push_back(rndKey(r, kind));
  if (dev->cuda) t.failSampler = 1 + r(500); // not an error with descriptor heaps
  std::map<uint32_t, Key> seen;
  { std::unique_ptr<Pool> pool(newPool(dev.get())); std::vector<Rc<Sampler>> held(slots);
    auto set = pool->getDescriptorSetInfo(); t.add({ 30, uint64_t(set.set), uint64_t(set.layout) });
    if (model) { auto h = pool->getDescriptorHeapInfo(); t.add({ 31, uint64_t(h.buffer), h.gpuAddress, h.reservedSize, h.bufferSize }); }
    for (uint32_t i = 0; i < steps; i++) { uint32_t s = r(3) ? i % slots : r(slots);
      if (!r(6)) { held[s] = nullptr; t.add({ 32, pool->getStats().liveCount }); continue; }
      held[s] = pool->createSampler(keys[r(keyCount)]); auto d = held[s]->getDescriptor();
      g_samplers++; g_defaults += !d.samplerIndex;
      auto e = seen.try_emplace(d.samplerIndex, held[s]->key()); if (!e.second && !e.first->second.eq(held[s]->key())) { g_recycled++; e.first->second = held[s]->key(); }
      t.add({ 33, d.samplerIndex, uint64_t(d.samplerObject), pool->getStats().liveCount, held[s]->trackId(r(50)) }); traceKey(t, held[s]->key()); }
    for (auto x : t.logs) t.add({ x });
    if (!toTheEnd) t.frozen = true;
  }
  out.insert(out.end(), t.trace.begin(), t.trace.end());
}

static void resourceHeap(Trace& out, Rng& r, uint32_t model) {
  auto dev = std::make_unique<N(Device)>(); setup(*dev, r, model); auto& t = dev->vk; g_vk = &t; setAlignment(*dev, 64u << r(5));
  Rc<Heap> heap = newHeap(dev.get()); std::vector<Rc<Range>> held(1 + r(40));
  auto trace = [&](const auto& b) { t.add({ uint64_t(b.buffer), b.offset, b.size, uint64_t(b.mapPtr), b.gpuAddress }); };
  for (int i = 0; i < 400; i++) { auto& s = held[r(held.size())];
    switch (r(4)) {
      case 0: s = heap->getRange(); break;
      case 1: s = heap->allocRange(); break;
      case 2: s = nullptr; break;
      default: if (s) { uint64_t n = 64ull << r(16); t.add({ 41, s->testAllocation(n) }); if (s->testAllocation(n)) trace(s->alloc(n)); } }
    if (s) { auto h = s->getHeapInfo(); t.add({ 40, s->isInUse(), s->getAllocationOffset(), uint64_t(h.buffer), h.gpuAddress, h.reservedSize, h.bufferSize }); trace(s->getRangeInfo()); } }
  for (auto x : t.logs) t.add({ x });
  heap = nullptr; held.clear(); out.insert(out.end(), t.trace.begin(), t.trace.end());
}

static Trace run() {
  Trace out; Rng r{ 0xA0761D6478BD642Full };
  { StubVk t; Key last; for (int n = 0; n < 2000000; n++) { Key k = rndKey(r, n % 4 == 3); traceKey(t, k); Key o = r(2) ? k : last; if (!r(3)) { auto c = o.borderColor; c.float32[r(4)] = 0.125f; o.setBorderColor(c); } t.add({ k.eq(o), o.eq(k) }); last = k; } out = std::move(t.trace); }
  // Descriptor sets and buffers: anything goes, also more samplers than the pool has
  for (int n = 0; n < 60; n++) { uint32_t m = r(2); samplers(out, r, m, 0, 200 + r(400), 1 + r(300), 6000, true); samplers(out, r, m, 0, 6000, 4500, 20000, true); samplers(out, r, m, 0, 6000, 1500, 12000, true); }
  // Upstream releases border colors that a recycled slot no longer has. Not reached if no slot is
  // recycled, or if every sampler has a custom border color, and the destruction is left out.
  for (int n = 0; n < 60; n++) { samplers(out, r, 2, 0, 1900, 1 + r(1900), 8000, false); samplers(out, r, 2, 1, 6000, 1 + r(5000), 20000, false); }
  for (int n = 0; n < 3000; n++) resourceHeap(out, r, 1 + r(2));
  return out;
}
}
