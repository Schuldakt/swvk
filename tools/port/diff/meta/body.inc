// Runs one case with either half. M(x) is the type name x, P(x) creates a device pointer.
namespace {
template <typename Objects, typename Key> void getTwice(Objects& o, const Key& key, bool size) {
  g_result->put(key.hash()); g_result->put(key.eq(key)); g_result->put(key.eq(Key()));
  auto a = o.getPipeline(key); size_t n = g_result->trace.size(); auto b = o.getPipeline(key);
  g_result->put(g_result->trace.size() - n); g_result->put(a.pipeline == b.pipeline && a.layout == b.layout);
  if constexpr (requires { a.workgroupSize; }) traceExtent(a.workgroupSize);
}
void runCase(const Case& c, Result& r) {
  g_result = &r; auto& p = c.p; DEVICE device;
  auto fmt = [&](uint32_t i) { return VkFormat(p[i]); }; auto view = [&](uint32_t i) { return VkImageViewType(p[i]); }; auto smp = [&](uint32_t i) { return VkSampleCountFlagBits(p[i]); };
  switch (c.kind) {
    case Clear: { M(MetaClearObjects) o(&device); M(MetaClear)::Key k; k.viewType = view(0); k.format = fmt(1); getTwice(o, k, true); } break;
    case Blit: { M(MetaBlitObjects) o(&device); M(MetaBlit)::Key k; k.srcViewType = view(0); k.dstFormat = fmt(1); k.dstSamples = smp(2); k.srcSamples = smp(3); k.resolveMode = M(MetaBlitResolveMode)(p[4]); getTwice(o, k, false); } break;
    case MipGen: { M(MetaMipGenObjects) o(&device); auto a = o.getPipeline(fmt(0)); auto b = o.getPipeline(fmt(0)); r.put(a.pipeline == b.pipeline); r.put(a.mipsPerStep); r.put(sizeof(M(MetaMipGenPushConstants))); } break;
    case MipGenSupport: { M(MetaMipGenObjects) o(&device); r.put(o.checkFormatSupport(fmt(0))); r.put(o.checkFormatSupport(fmt(0))); } break;
    case MipGenViews: {
      Rc<IMAGE> image(new IMAGE({ VkImageType(p[0]), { p[1], p[2], p[3] } })); KEY k; k.viewType = view(4); k.format = fmt(5); k.usage = p[6]; k.aspects = p[7]; k.mipIndex = p[8]; k.mipCount = p[9]; k.layerIndex = p[10]; k.layerCount = p[11];
      M(MetaMipGenViews) v(image->createView(k), VkPipelineBindPoint(p[12])); r.put(v.getSrcViewType()); r.put(v.getPassCount());
      for (uint32_t i = 0; i < v.getPassCount(); i++) { traceExtent(v.computePassExtent(i)); r.put(v.getSrcView(i)->info().hash()); r.put(v.getDstView(i)->info().hash()); } } break;
    case ImageCopy: { M(MetaCopyObjects) o(&device); M(MetaImageCopy)::Key k; k.srcViewType = view(0); k.dstFormat = fmt(1); k.dstAspects = p[2]; k.samples = smp(3); k.bitwiseStencil = p[4]; getTwice(o, k, false); } break;
    case InputCopy: { M(MetaCopyObjects) o(&device); M(MetaInputAttachmentImageCopy)::Key k; k.srcViewType = view(0); k.dstViewType = view(1); k.dstFormat = fmt(2); k.srcAttachment = p[3]; for (uint32_t i = 0; i < 8u; i++) k.colorFormats[i] = fmt(4 + i); k.depthFormat = fmt(12); getTwice(o, k, false); } break;
    case BufferToImage: { M(MetaCopyObjects) o(&device); M(MetaBufferToImageCopy)::Key k; k.dstViewType = view(0); k.srcFormat = fmt(1); k.dstFormat = fmt(2); k.bufferFormat = fmt(3); k.dstAspects = p[4]; k.samples = smp(5); k.bitwiseStencil = p[6]; getTwice(o, k, false); } break;
    case ImageToBuffer: { M(MetaCopyObjects) o(&device); M(MetaImageToBufferCopy)::Key k; k.srcViewType = view(0); k.srcFormat = fmt(1); k.dstFormat = fmt(2); getTwice(o, k, true); } break;
    case CopyFormats: { M(MetaCopyObjects) o(&device); auto f = o.getCopyImageFormats(fmt(0), p[1], fmt(2), p[3]); r.put(f.dstFormat); r.put(f.srcFormat); } break;
    case Resolve: { M(MetaResolveObjects) o(&device); M(MetaResolve)::Key k; k.viewType = view(0); k.format = fmt(1); k.samples = smp(2); k.mode = VkResolveModeFlagBits(p[3]); k.modeStencil = VkResolveModeFlagBits(p[4]); k.bitwiseStencil = p[5]; getTwice(o, k, false); } break;
    case ResolveViews: {
      Rc<IMAGE> dst(new IMAGE({ VkImageType(p[0]), { 64u, 64u, 8u } })), src(new IMAGE({ VkImageType(p[1]), { 64u, 64u, 8u } }));
      VkImageSubresourceLayers d = { p[2], p[3], p[4], p[5] }, s = { p[6], p[7], p[8], p[9] };
      M(MetaResolveViews) v(IMAGEARG(dst), d, fmt(10), IMAGEARG(src), s, fmt(11), p[12]); r.put(v.dstView != nullptr); r.put(v.srcView != nullptr); r.put(v.srcStencilView != nullptr);
      r.put(M(MetaResolveViews)::viewType(*dst, d, p[13])); } break;
  }
}
}
