// See up_context.inl
Rc<SwvkImageView> D3D9CommonTexture::createView(UINT layer, UINT lod, VkImageUsageFlags usage, VkImageLayout layout, bool isSrgb) { return sw.view(m_image.ptr(), layer, lod, usage, layout, isSrgb); }
Rc<SwvkSampler> SwvkSamplerPool::createSampler(const SwvkSamplerKey& k) { auto* s = static_cast<SwvkSampler*>(sw.zeroed(sizeof(SwvkSampler))); s->m_ref_count = 1000; auto w = k.propertyWords(); sw.ids[s] = sw.samplerId(w.data(), k.properties.hasBorder ? &k.borderColor : nullptr); sw.add("sampler %x %x %x %x", w[0], w[1], w[2], w[3]); return Rc<SwvkSampler>(s); }
Rc<SwvkSampler> SwvkDevice::createSampler(const SwvkSamplerKey& k) { return m_objects.samplerPool().createSampler(k); }
void SwvkContext::draw(dakt::span<const VkDrawIndirectCommand> p) { for (auto& x : p) sw.words("draw", x); sw.atDraw("state"); }
void SwvkContext::drawIndexed(dakt::span<const VkDrawIndexedIndirectCommand> p) { for (auto& x : p) sw.words("draw indexed", x); sw.atDraw("state"); }
void SwvkContext::clearRenderTarget(const SwvkAttachment& a, VkImageAspectFlags c, VkClearValue v, VkImageAspectFlags x) { sw.add("clear %x aspects %x %x", sw.id(a.view.ptr()), c, x); sw.words("  value", v.color.uint32[0]); sw.words("  value", v.color.uint32[1]); if (c == 1) sw.words("  value", v); }
void SwvkContext::clearImageView(const Rc<SwvkImageView>& a, VkOffset3D o, VkExtent3D e, VkImageAspectFlags c, VkClearValue v) { sw.add("clear part %x: %d %d %d, %u %u %u aspects %x", sw.id(a.ptr()), o.x, o.y, o.z, e.width, e.height, e.depth, c); sw.words("  value", v.color.uint32[0]); sw.words("  value", v.color.uint32[1]); if (c == 1) sw.words("  value", v); }
void SwvkContext::setViewports(dakt::span<const SwvkViewport> v) { sw.words(v.size() == 1 ? "viewport" : "viewports", v[0]); }
void SwvkContext::setDepthBias(const SwvkDepthBias& b) { sw.words("depth bias", b); }
void SwvkContext::setDepthBounds(const SwvkDepthBounds& b) { sw.words("depth bounds", b); }
void SwvkContext::setInputAssemblyState(const SwvkInputAssemblyState& s) { sw.words("input assembly", s); }
void SwvkContext::setInputLayout(dakt::span<const SwvkVertexInput> a, dakt::span<const SwvkVertexInput> b) { sw.add("input layout %u %u", uint32t(a.size()), uint32t(b.size())); for (auto& x : a) sw.words("  attribute", x); for (auto& x : b) sw.words("  binding", x); }
void SwvkContext::setRasterizerState(const SwvkRasterizerState& s) { sw.words("rasterizer", s); }
void SwvkContext::setMultisampleState(const SwvkMultisampleState& s) { sw.words("multisample", s); }
void SwvkContext::setDepthStencilState(const SwvkDepthStencilState& s) { sw.words("depth stencil", s); }
void SwvkContext::setBlendMode(uint32t i, const SwvkBlendMode& m) { sw.add("blend %u", i); sw.words("  mode", m); }
void SwvkContext::emitGraphicsBarrier(VkPipelineStageFlags a, VkAccessFlags b, VkPipelineStageFlags c, VkAccessFlags e) { sw.add("barrier %x %x %x %x", a, b, c, e); }
auto SwvkContext::ensureImageCompatibility(const Rc<SwvkImage>& i, const SwvkImageUsageInfo& u) -> bool { sw.add("image %u usage %x layout %d %x %x %x", sw.id(i.ptr()), u.usage, u.layout, u.flags, u.stages, u.access); return true; }
void SwvkContext::generateMipmaps(const Rc<SwvkImageView>& v, VkFilter f) { sw.add("mips %x filter %d", sw.id(v.ptr()), f); }
void Port::finishTexture(D3D9CommonTexture& t) { auto& e = t.m_image->m_info; e.sampleCount = VK_SAMPLE_COUNT_1_BIT; (void)decodeMultiSampleType(t.m_desc.multiSample, t.m_desc.multisampleQuality, &e.sampleCount); t.m_sample_view.color = sw.view(t.m_image.ptr(), ~0u, 0, 4, 0, false); if (t.isSrgbCompatible()) t.m_sample_view.srgb = sw.view(t.m_image.ptr(), ~0u, 0, 4, 0, true); }
