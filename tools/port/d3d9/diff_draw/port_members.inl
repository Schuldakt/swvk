#define UNIFORM_BUFFERS m_uniform_buffers
#include "log.inl"
void beginDraws(const Opts& p) {
  auto& q = d->m_options; uint32_t x = p.draws; q.lenientClear = x & 1; q.seamlessCubes = x & 2; q.clampNegativeLodBias = x & 4; q.samplerAnisotropy = x & 8 ? -1 : int(x >> 8 & 31); q.samplerLodBias = x & 16 ? 0.0f : float(int(x >> 8 & 7) - 4) / 2; q.anisotropyLodBias = x & 64 ? 0.0f : float(int(x >> 13 & 7) - 4) / 8;
  d->m_hazard_layout = x & 32 ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT : VK_IMAGE_LAYOUT_GENERAL;
}
void draw(bool) override { }
Rc<SwvkImageView> view(SwvkImage* i, uint32t layer, uint32t lod, uint32t usage, uint32t layout, bool srgb) {
  auto* w = static_cast<SwvkImageView*>(zeroed(sizeof(SwvkImageView))); w->m_image = i; w->m_key.mipIndex = lod; w->m_key.aspects = lookupFormatInfo(i->m_info.format) ? lookupFormatInfo(i->m_info.format)->aspectMask : 0; w->m_key.format = i->m_info.format; w->m_key.packedSwizzle = uint16_t(0x1234 + srgb);
  ids[w] = mix({ id(i), layer, lod, usage, layout, srgb }); i->m_use_count += 1000; return Rc<SwvkImageView>(w); }

// The reasons are those in run.sh
const char* excluded(const Draw& c) override {
  if (c.kind == Draw::Process || d->m_state.vertexDecl == nullptr && c.kind != Draw::Clear) return nullptr;
  auto& m = d->m_state; int targets = 0; bool level = m.depthStencil != nullptr && m.depthStencil->getMipLevel(); for (auto& t : m.renderTargets) if (t != nullptr) { targets++; level |= t->getMipLevel() != 0; }
  if (level && targets + (m.depthStencil != nullptr) > 1) return "levels";
  const auto& v = m.viewport; const auto& s = m.scissorRect; bool on = m.renderStates[D3DRS_SCISSORTESTENABLE]; long long right = (long long)v.X + v.Width, bottom = (long long)v.Y + v.Height;
  if (c.kind != Draw::Clear) {
    if (on && (right < std::max<long long>(v.X, s.left) || bottom < std::max<long long>(v.Y, s.top))) return "scissor";
    if (!d->useProgrammablePs()) { uint32t n = d->countTextureStages(); for (uint32t i = 0; i < n; i++) { DWORD a = m.textureStages[i][27]; if ((a & D3DTA_SELECTMASK) == D3DTA_TEMP && (a != D3DTA_TEMP || i + 1 == n)) return "temporary register"; } }
    if (c.kind == Draw::Up || c.kind == Draw::IndexedUp) return nullptr;
    uint32t used = m.vertexDecl->getStreamMask() & d->m_vb_slot_tracking.bound; if (used != d->m_vb_slot_tracking.uploadPerDraw) return nullptr;
    for (uint32t i : bit::BitMask(used)) { auto& b = m.vertexBuffers[i]; if (b.vertexBuffer == nullptr) continue; if (m.streamFreq[i] & D3DSTREAMSOURCE_INSTANCEDATA) return "instances";
      uint32t skip = uint32t(c.first + (c.kind == Draw::Indexed ? c.base : 0)) * b.stride, at = b.offset + skip, size = b.vertexBuffer->getCommonBuffer().desc().size; uint32t n = c.kind == Draw::Indexed ? c.vertices : getVertexCount(c.type, c.count);
      if (at <= size && at + n * b.stride > size && skip) return "end of a buffer"; }
    return nullptr; }
  long long x = v.X, y = v.Y, w = v.Width, h = v.Height; if (on) { x = std::max<long long>(x, s.left); y = std::max<long long>(y, s.top); w = std::min<uint32t>(uint32t(w), uint32t(s.right - x)); h = std::min<uint32t>(uint32t(h), uint32t(s.bottom - y)); }
  if (on && (x + w > right || y + h > bottom || x + w > s.right || y + h > s.bottom)) return "scissor";
  auto leaves = [&](const D3D9Surface& t) { auto e = t.getSurfaceExtent(); auto test = [&](long long x, long long y, long long r, long long b) { return x < e.width && y < e.height && (x > 0 && r > e.width || y > 0 && b > e.height); };
    if (test(x, y, x + w, y + h)) return true; for (auto& q : c.rects) { long long l = std::max<long long>(q.x1, x), o = std::max<long long>(q.y1, y), r = std::min<long long>(q.x2, x + w), b = std::min<long long>(q.y2, y + h); if (l < r && o < b && test(l, o, r, b)) return true; } return false; };
  if (m.depthStencil != nullptr && leaves(*m.depthStencil.ptr())) return "target"; for (auto& t : m.renderTargets) if (t != nullptr && !t->isNull() && leaves(*t.ptr())) return "target";
  return nullptr;
}
static void finishTexture(D3D9CommonTexture& t);
