// One random case, the same for both halves.
namespace {
uint64_t mask(Rng& r) { // sparse, dense, or with bits that only synchronization2 has
  uint64_t v = (uint64_t(r()) << 32) | r(); switch (r(4)) { case 0: return uint64_t(1) << r(34); case 1: return v & ((uint64_t(r()) << 32) | r()) & 0x1FFFFFFFFull; case 2: return (uint64_t(1) << r(20)) | (uint64_t(1) << r(20)); default: return r(5) ? 0 : v; } }
VkMemoryBarrier2 memoryBarrier(Rng& r) { VkMemoryBarrier2 b = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 }; b.srcStageMask = mask(r); b.srcAccessMask = mask(r); b.dstStageMask = mask(r); b.dstAccessMask = mask(r); return b; }
VkImageMemoryBarrier2 imageBarrier(Rng& r) { VkImageMemoryBarrier2 b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 }; b.srcStageMask = mask(r); b.srcAccessMask = mask(r); b.dstStageMask = mask(r); b.dstAccessMask = mask(r);
  b.oldLayout = VkImageLayout(r(3)); b.newLayout = VkImageLayout(r(3)); b.srcQueueFamilyIndex = r(8) ? 0 : 1; b.dstQueueFamilyIndex = 0; b.image = VkImage(uint64_t(r(5))); b.subresourceRange = { r(8), r(12), r(12), r(6), r(6) }; return b; }

void dumpAccess(Trace& t, const N(ResourceAccess)& a, const void* buffer, const void* image) {
  for (uint64_t v : { uint64_t(a.stages), uint64_t(a.access), uint64_t(a.buffer == buffer), uint64_t(a.buffer != nullptr), uint64_t(a.bufferOffset), uint64_t(a.bufferSize), uint64_t(a.image == image), uint64_t(a.image != nullptr), uint64_t(a.imageSubresources.aspectMask), uint64_t(a.imageSubresources.baseMipLevel), uint64_t(a.imageSubresources.levelCount), uint64_t(a.imageSubresources.baseArrayLayer), uint64_t(a.imageSubresources.layerCount), uint64_t(a.imageOffset.x), uint64_t(a.imageExtent.width), uint64_t(a.imageLayout), uint64_t(a.discard) }) t.push_back(v); }

void accesses(Rng& r, Trace& t) {
  N(Buffer) b; N(BufferView) v; v.b = &b; v.i = { r(), r() }; FMT f = {}; f.elementSize = 1u << r(5); v.f = r(3) ? &f : nullptr;
  N(Image) im; N(ImageView) iv; iv.im = &im; iv.r = { r(8), r(12), r(12), r(6), r(6) }; iv.l = VkImageLayout(r(9)); uint64_t s = mask(r), a = mask(r), o = r(), n = r(); bool d = r(2);
  dumpAccess(t, N(ResourceAccess)(), &b, &im); dumpAccess(t, N(ResourceAccess)(b, o, n, s, a), &b, &im); dumpAccess(t, N(ResourceAccess)(v, s, a), &b, &im);
  dumpAccess(t, N(ResourceAccess)(v, o, n, s, a), &b, &im); dumpAccess(t, N(ResourceAccess)(im, iv.r, iv.l, s, a, d), &b, &im); dumpAccess(t, N(ResourceAccess)(iv, s, a, d), &b, &im); }

void tracker(Rng& r, Trace& t, Counts& c) {
  N(BarrierTracker) k; uint32_t resources = 1 + r(r(2) ? 4 : 200), grid = 4 + r(r(2) ? 60 : 4000), length = 1 + r(r(2) ? 4 : 40), ops = r(3) ? 1 : 4, scale = r(4) ? 0 : 40, steps = 20 + r(600), clear = 50 + r(400);
  auto range = [&] { N(AddressRange) a; a.resource = U48(uint64_t(1 + r(resources)) * (scale ? 0x10000001ull : 1)); a.rangeStart = uint64_t(r(grid)) << scale; a.rangeEnd = a.rangeStart + (uint64_t(1 + r(length)) << scale) - 1; a.accessOp = OPS(r(ops), r(3)); return a; };
  for (uint32_t i = 0; i < steps; i++) {
    if (r(3)) { auto a = range(); k.insertRange(a, ACCESS(r(3) ? 1 : 2)); c.inserts++; }
    else { auto a = range(); auto type = r(2); bool hit = k.findRange(a, ACCESS(1 + type)); t.push_back(hit); c.finds++; c.hits += hit; }
    if (!r(clear)) { k.clear(); c.clears++; }
    t.push_back(k.empty()); t.push_back(k.VALID); t.push_back(k.SUBTREE); t.push_back(k.m_nodes.size()); t.push_back(k.m_free.size());
    // The whole tree, node by node: the same operations have to leave the same tree behind
    if (i + 1 == steps || !r(64)) { c.nodes += k.m_nodes.size(); for (auto& n : k.m_nodes) { t.push_back(n.HEADER); t.push_back(uint64_t(n.RANGE.resource)); t.push_back(uint64_t(OPVALUE(n.RANGE.accessOp))); t.push_back(n.RANGE.rangeStart); t.push_back(n.RANGE.rangeEnd); } for (auto f : k.m_free) t.push_back(f); } } }

void batch(Rng& r, Trace& t, Counts& c) {
  N(Device) d; d.h.preferRenderPassOps = !r(4); uint32_t cmd = r(5); N(BarrierBatch) b(d, CMD(cmd)); N(CommandList)* p = new N(CommandList)(); p->t = &t; Rc<N(CommandList)> list(p); uint32_t steps = 1 + r(80);
  for (uint32_t i = 0; i < steps; i++) {
    switch (r(8)) { case 0: b.flush(list); c.batches++; break; case 1: b.finalize(list); c.batches++; break; case 2: case 3: case 4: b.addMemoryBarrier(memoryBarrier(r)); c.memory++; break; default: b.addImageBarrier(imageBarrier(r)); c.images++; }
    uint64_t q = mask(r); t.push_back(b.hasLayoutTransitions()); t.push_back(b.hasPendingStages(q)); t.push_back(b.hasPendingAccess(q)); t.push_back(b.hasTargetAccess(q)); }
  b.finalize(list); b.finalize(list); }

void runCase(uint64_t seed, Trace& t, Counts& c) { Rng r{ (seed + 1) * 0x9E3779B97F4A7C15ull }; for (int i = 0; i < 8; i++) r(); accesses(r, t); tracker(r, t, c); batch(r, t, c); }
}
