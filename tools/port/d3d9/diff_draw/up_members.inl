#define UNIFORM_BUFFERS m_uniformBuffers
#include "log.inl"
void beginDraws(const Opts& p) {
  auto& q = d->m_d3d9Options; uint32_t x = p.draws; q.lenientClear = x & 1; q.seamlessCubes = x & 2; q.clampNegativeLodBias = x & 4; forcedAnisotropy = x & 8 ? 0 : x >> 8 & 31; q.samplerAnisotropy = -1; q.samplerLodBias = x & 16 ? 0.0f : float(int(x >> 8 & 7) - 4) / 2; anisotropyBias = x & 64 ? 0.0f : float(int(x >> 13 & 7) - 4) / 8; samplerSources.clear();
  d->m_hazardLayout = x & 32 ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT : VK_IMAGE_LAYOUT_GENERAL;
}
const char* excluded(const Draw&) override { return nullptr; }
void draw(bool) override { }
Rc<DxvkImageView> view(DxvkImage* i, uint32_t layer, uint32_t lod, uint32_t usage, uint32_t layout, bool srgb) {
  auto* w = static_cast<DxvkImageView*>(zeroed(sizeof(DxvkImageView))); w->m_image = i; w->m_key.mipIndex = lod; w->m_key.aspects = lookupFormatInfo(i->m_info.format) ? lookupFormatInfo(i->m_info.format)->aspectMask : 0; w->m_key.format = i->m_info.format; w->m_key.packedSwizzle = uint16_t(0x1234 + srgb);
  ids[w] = mix({ id(i), layer, lod, usage, layout, srgb }); i->m_useCount += 1000; return w; }
static void finishTexture(D3D9CommonTexture& t);
