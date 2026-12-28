// The commands of draws. Those that the backend defines in its header store into the zeroed context, which atDraw() logs.
Rc<DxvkImageView> D3D9CommonTexture::CreateView(UINT Layer, UINT Lod, VkImageUsageFlags Usage, VkImageLayout Layout, bool Srgb) { return up.view(m_image.ptr(), Layer, Lod, Usage, Layout, Srgb); }
// Upstream's samplers are changed to what the port has to create, by the rules of docs/D3D9_HANDOFF.md, "Anisotropic filtering":
//   1. the option is the least anisotropy and not the only one, and not for samplers with a negative bias
//      nor for volume textures
//   2. textures with one level, or without a mip filter, are filtered anisotropically if the application asks for it, but not cube maps
//   3. those with mips and an anisotropy of 8 or more get the bias of another option, after the limit for negative ones
static DxvkSamplerKey expected(DxvkSamplerKey k) {
  if (samplerSources.empty()) { printf("a sampler from nowhere\n"); abort(); }
  const SamplerSource s = samplerSources.front(); samplerSources.pop_front(); auto& p = k.u.p; const bool ask = s.minFilter == D3DTEXF_ANISOTROPIC;
  if (!s.mips || s.mipFilter == D3DTEXF_NONE) { if (!s.cube && ask && s.maxAnisotropy) { p.anisotropy = std::min<uint32_t>(s.maxAnisotropy, 16u); singleSamplers++; } return k; }
  if (!s.volume && D3DTEXTUREFILTERTYPE(s.minFilter) > D3DTEXF_POINT && s.bias >= 0.0f && p.anisotropy < std::min(forcedAnisotropy, 16u)) { p.anisotropy = std::min(forcedAnisotropy, 16u); forcedSamplers++; }
  if (p.anisotropy >= 8 && anisotropyBias != 0.0f) { auto& q = up.d->m_d3d9Options; float b = s.bias + q.samplerLodBias; if (q.clampNegativeLodBias) b = std::max(b, 0.0f); k.setLodRange(float(s.maxMipLevel), 16.0f, b + anisotropyBias); biasedSamplers++; }
  return k; }
Rc<DxvkSampler> DxvkSamplerPool::createSampler(const DxvkSamplerKey& key) { const DxvkSamplerKey k = expected(key); auto* s = static_cast<DxvkSampler*>(up.zeroed(sizeof(DxvkSampler))); s->m_refCount = 1000; up.ids[s] = up.samplerId(k.u.properties, k.u.p.hasBorder ? &k.borderColor : nullptr); up.add("sampler %x %x %x %x", k.u.properties[0], k.u.properties[1], k.u.properties[2], k.u.properties[3]); return s; }
Rc<DxvkSampler> DxvkDevice::createSampler(const DxvkSamplerKey& k) { return m_objects.samplerPool().createSampler(k); }
void DxvkContext::draw(uint32_t n, const VkDrawIndirectCommand* p) { for (uint32_t i = 0; i < n; i++) up.words("draw", p[i]); up.atDraw("state"); }
void DxvkContext::drawIndexed(uint32_t n, const VkDrawIndexedIndirectCommand* p) { for (uint32_t i = 0; i < n; i++) up.words("draw indexed", p[i]); up.atDraw("state"); }
void DxvkContext::clearRenderTarget(const DxvkAttachment& a, VkImageAspectFlags c, VkClearValue v, VkImageAspectFlags x) { up.add("clear %x aspects %x %x", up.id(a.view.ptr()), c, x); up.words("  value", v.color.uint32[0]); up.words("  value", v.color.uint32[1]); if (c == 1) up.words("  value", v); }
void DxvkContext::clearImageView(const Rc<DxvkImageView>& a, VkOffset3D o, VkExtent3D e, VkImageAspectFlags c, VkClearValue v) { up.add("clear part %x: %d %d %d, %u %u %u aspects %x", up.id(a.ptr()), o.x, o.y, o.z, e.width, e.height, e.depth, c); up.words("  value", v.color.uint32[0]); up.words("  value", v.color.uint32[1]); if (c == 1) up.words("  value", v); }
void DxvkContext::setViewports(uint32_t n, const DxvkViewport* v) { up.words(n == 1 ? "viewport" : "viewports", *v); }
void DxvkContext::setDepthBias(DxvkDepthBias b) { up.words("depth bias", b); }
void DxvkContext::setDepthBounds(DxvkDepthBounds b) { up.words("depth bounds", b); }
void DxvkContext::setInputAssemblyState(const DxvkInputAssemblyState& s) { up.words("input assembly", s); }
void DxvkContext::setInputLayout(uint32_t n, const DxvkVertexInput* a, uint32_t m, const DxvkVertexInput* b) { up.add("input layout %u %u", n, m); for (uint32_t i = 0; i < n; i++) up.words("  attribute", a[i]); for (uint32_t i = 0; i < m; i++) up.words("  binding", b[i]); }
void DxvkContext::setRasterizerState(const DxvkRasterizerState& s) { up.words("rasterizer", s); }
void DxvkContext::setMultisampleState(const DxvkMultisampleState& s) { up.words("multisample", s); }
void DxvkContext::setDepthStencilState(const DxvkDepthStencilState& s) { up.words("depth stencil", s); }
void DxvkContext::setBlendMode(uint32_t i, const DxvkBlendMode& m) { up.add("blend %u", i); up.words("  mode", m); }
void DxvkContext::emitGraphicsBarrier(VkPipelineStageFlags a, VkAccessFlags b, VkPipelineStageFlags c, VkAccessFlags e) { up.add("barrier %x %x %x %x", a, b, c, e); }
bool DxvkContext::ensureImageCompatibility(const Rc<DxvkImage>& i, const DxvkImageUsageInfo& u) { up.add("image %u usage %x layout %d %x %x %x", up.id(i.ptr()), u.usage, u.layout, u.flags, u.stages, u.access); return true; }
void DxvkContext::generateMipmaps(const Rc<DxvkImageView>& v, VkFilter f) { up.add("mips %x filter %d", up.id(v.ptr()), f); }
} void Up::finishTexture(D3D9CommonTexture& t) { auto& e = t.m_image->m_info; e.sampleCount = VK_SAMPLE_COUNT_1_BIT; DecodeMultiSampleType(t.m_desc.MultiSample, t.m_desc.MultisampleQuality, &e.sampleCount); t.m_sampleView.Color = up.view(t.m_image.ptr(), ~0u, 0, 4, 0, false); if (t.IsSrgbCompatible()) t.m_sampleView.Srgb = up.view(t.m_image.ptr(), ~0u, 0, 4, 0, true); } namespace dxvk {
