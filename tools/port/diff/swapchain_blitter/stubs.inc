// Stands in for the device, the command list and all resources of either half. Everything that
// reaches them is written to the result. N(x) is the type name x. Nothing is ever freed.
struct Half { bool skipText = false; std::set<uint64_t> textIds; const Case* c = nullptr; const Frame* f = nullptr; Result* r = nullptr; std::map<std::string, uint64_t> ids; std::unordered_map<const void*, uint64_t> descriptors; std::unordered_map<uint64_t, std::shared_ptr<std::vector<char>>> memory; };
inline Half g;
inline std::vector<uint64_t>& stream(const std::string& n) { return g.r->streams[n]; }
inline uint64_t newId(const std::string& kind) { uint64_t k = kind == "image" ? 1u : kind == "buffer" ? 2u : kind == "pipeline" ? 3u : kind == "text buffer" ? 5u : 4u; return (k << 32) | ++g.ids[kind]; }
inline uint64_t mixHash(uint64_t a, uint64_t b) { a ^= b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2); return a * 0xff51afd7ed558ccdull; }
inline uint64_t hashBytes(const void* p, size_t n) { uint64_t h = n; for (size_t i = 0; i < n; i++) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 0x100000001b3ull; return h; }
template <typename T> inline T asHandle(uint64_t v) { T t; static_assert(sizeof(T) == 8); std::memcpy(&t, &v, 8); return t; }
template <typename T> inline uint64_t idOf(T h) { uint64_t v; static_assert(sizeof(T) == 8); std::memcpy(&v, &h, 8); return v; }
struct Counted { void incRef() { } void decRef() { } };

struct N(ResourceAllocation) : Counted { std::shared_ptr<std::vector<char>> data; };
template <typename T> inline T* leak(T* t) { return t; }

class N(BufferView) : public Counted { public:
  N(Buffer)* m_buffer; N(BufferViewKey) m_key; uint64_t m_id; N(Descriptor) m_descriptor[1];
  const N(Descriptor)* getDescriptor(bool raw);
  N(Buffer)* buffer() const { return m_buffer; }
};
class N(Buffer) : public Counted { public:
  N(BufferCreateInfo) m_info; uint64_t m_id; std::shared_ptr<std::vector<char>> m_data;
  N(Buffer)(const N(BufferCreateInfo)& i, VkMemoryPropertyFlags m) : m_info(i), m_id(newId(i.debugName && !std::strcmp(i.debugName, "HUD text buffer") ? "text buffer" : "buffer")), m_data(std::make_shared<std::vector<char>>(i.size)) {
    g.memory[m_id] = m_data;
    if (i.debugName && !std::strcmp(i.debugName, "HUD text buffer")) { m_info.debugName = nullptr; if (g.skipText) { g.textIds.insert(m_id); return; } }
    auto& s = stream(std::string("buffer ") + (i.debugName ? i.debugName : "")); for (uint64_t v : { uint64_t(i.size), uint64_t(i.usage), uint64_t(i.stages), uint64_t(i.access), uint64_t(i.flags), uint64_t(m) }) s.push_back(v); }
  const N(BufferCreateInfo)& info() const { return m_info; }
  void* mapPtr(VkDeviceSize o) const { return m_data->data() + o; }
  N(ResourceBufferInfo) getSliceInfo() const { return getSliceInfo(0, m_info.size); }
  N(ResourceBufferInfo) getSliceInfo(VkDeviceSize o, VkDeviceSize n) const { N(ResourceBufferInfo) r = { }; r.buffer = asHandle<VkBuffer>(m_id); r.offset = o; r.size = n; r.mapPtr = mapPtr(o); return r; }
  Rc<N(BufferView)> createView(const N(BufferViewKey)& k) { auto v = leak(new N(BufferView)()); v->m_buffer = this; v->m_key = k; v->m_id = mixHash(m_id, k.hash()); return Rc<N(BufferView)>(v); }
  Rc<N(ResourceAllocation)> allocateStorage() { auto a = leak(new N(ResourceAllocation)()); a->data = std::make_shared<std::vector<char>>(m_info.size); return Rc<N(ResourceAllocation)>(a); }
  Rc<N(ResourceAllocation)> assignStorage(Rc<N(ResourceAllocation)>&& a) { std::swap(m_data, a->data); g.memory[m_id] = m_data; if (!g.textIds.count(m_id)) stream("discard").push_back(m_id); return std::move(a); }
};
inline const N(Descriptor)* N(BufferView)::getDescriptor(bool raw) { g.descriptors[m_descriptor] = g.textIds.count(m_buffer->m_id) ? 1u : mixHash(m_id, raw); return m_descriptor; }
class N(ImageView) : public Counted { public:
  N(Image)* m_image; N(ImageViewKey) m_key; uint64_t m_id; N(Descriptor) m_descriptor[1];
  const N(Descriptor)* getDescriptor() { g.descriptors[m_descriptor] = m_id; return m_descriptor; }
  VkImageView handle() const { return asHandle<VkImageView>(m_id); } const N(ImageViewKey)& info() const { return m_key; } N(Image)* image() const { return m_image; }
  const N(FormatInfo)* formatInfo() const { return lookupFormatInfo(m_key.format); }
  VkExtent3D mipLevelExtent(uint32_t) const; VkImageLayout getLayout() const { return g.c->unified ? VK_IMAGE_LAYOUT_GENERAL : m_key.usage == VK_IMAGE_USAGE_SAMPLED_BIT ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; }
  VkImageSubresourceRange imageSubresources() const { return { m_key.aspects, m_key.mipIndex, m_key.mipCount, m_key.layerIndex, m_key.layerCount }; }
};
class N(Image) : public Counted { public:
  N(ImageCreateInfo) m_info; uint64_t m_id;
  N(Image)(const N(ImageCreateInfo)& i, VkMemoryPropertyFlags m) : m_info(i), m_id(newId("image")) {
    auto& s = stream("image"); if (g.c->unified) m_info.layout = VK_IMAGE_LAYOUT_GENERAL;
    for (uint64_t v : { uint64_t(i.type), uint64_t(i.format), uint64_t(i.flags), uint64_t(i.sampleCount), uint64_t(i.extent.width), uint64_t(i.extent.height), uint64_t(i.extent.depth), uint64_t(i.numLayers), uint64_t(i.mipLevels), uint64_t(i.usage), uint64_t(i.stages), uint64_t(i.access), uint64_t(i.tiling), uint64_t(i.layout), uint64_t(i.initialLayout), uint64_t(i.colorSpace), uint64_t(i.shared), uint64_t(i.transient), uint64_t(m), i.debugName ? hashBytes(i.debugName, std::strlen(i.debugName)) : 0u }) s.push_back(v); }
  const N(ImageCreateInfo)& info() const { return m_info; } VkImage handle() const { return asHandle<VkImage>(m_id); }
  VkImageLayout pickLayout(VkImageLayout l) const { return g.c->unified ? VK_IMAGE_LAYOUT_GENERAL : l; }
  VkImageSubresourceRange getAvailableSubresources() const { return { lookupFormatInfo(m_info.format)->aspectMask, 0u, m_info.mipLevels, 0u, m_info.numLayers }; }
  void trackLayout(const VkImageSubresourceRange& r, VkImageLayout l) { auto& s = stream("layout"); s.push_back(m_id); s.push_back(r.aspectMask); s.push_back(r.levelCount); s.push_back(r.layerCount); s.push_back(l); }
  Rc<N(ImageView)> createView(const N(ImageViewKey)& k) { auto v = leak(new N(ImageView)()); v->m_image = this; v->m_key = k; v->m_id = mixHash(m_id, k.hash()); return Rc<N(ImageView)>(v); }
};
inline VkExtent3D N(ImageView)::mipLevelExtent(uint32_t) const { return m_image->m_info.extent; }
class N(Sampler) : public Counted { public: uint64_t m_id; N(SamplerDescriptor) getDescriptor() const { N(SamplerDescriptor) d = { }; d.samplerIndex = uint16_t(m_id); return d; } };
class N(GpuQuery) : public Counted { public: uint64_t m_id; std::pair<VkQueryPool, uint32_t> getQuery() const { return { asHandle<VkQueryPool>(m_id), 7u }; } };
class Presenter : public Counted { public:
  PresenterTimingFeedback queryPresentTiming() { PresenterTimingFeedback r = { }; r.frameId = g.f->frameId; r.presentTimeHost = g.f->presentTime; return r; }
#ifdef UPSTREAM
  PresenterLatencyInfo queryLatencyStats() { return { }; }
#endif
};
inline void putBarrier(std::vector<uint64_t>& s, const VkDependencyInfo& d) {
  s.push_back(d.memoryBarrierCount); for (uint32_t i = 0; i < d.memoryBarrierCount; i++) { auto& b = d.pMemoryBarriers[i]; for (uint64_t v : { uint64_t(b.sType), b.srcStageMask, b.srcAccessMask, b.dstStageMask, b.dstAccessMask }) s.push_back(v); }
  s.push_back(d.imageMemoryBarrierCount); for (uint32_t i = 0; i < d.imageMemoryBarrierCount; i++) { auto& b = d.pImageMemoryBarriers[i]; auto& r = b.subresourceRange;
    for (uint64_t v : { uint64_t(b.sType), b.srcStageMask, b.srcAccessMask, b.dstStageMask, b.dstAccessMask, uint64_t(b.oldLayout), uint64_t(b.newLayout), uint64_t(b.srcQueueFamilyIndex), uint64_t(b.dstQueueFamilyIndex), idOf(b.image), uint64_t(r.aspectMask), uint64_t(r.baseMipLevel), uint64_t(r.levelCount), uint64_t(r.baseArrayLayer), uint64_t(r.layerCount) }) s.push_back(v); } }
inline void putFloat(std::vector<uint64_t>& s, float f) { uint32_t v; std::memcpy(&v, &f, 4); s.push_back(v); }
// Everything the host has written so far, since the GPU reads it later
inline void putMemory(std::vector<uint64_t>& s, uint64_t id, uint64_t offset, uint64_t size) { if (g.textIds.count(id)) return; auto& m = *g.memory.at(id); s.push_back(id); s.push_back(offset); s.push_back(size); s.push_back(hashBytes(m.data() + offset, size)); }
inline uint64_t g_drawInfos; inline uint64_t g_drawInfoOffset;
struct Recorder {
  static std::vector<uint64_t>& out(N(CmdBuffer) b, uint32_t op) { auto& s = stream("commands " + std::to_string(uint32_t(b))); s.push_back(op); return s; }
  static void rendering(N(CmdBuffer) b, const VkRenderingInfo& i) { auto& s = out(b, 1u); for (uint64_t v : { uint64_t(i.sType), uint64_t(i.flags), uint64_t(i.renderArea.offset.x), uint64_t(i.renderArea.offset.y), uint64_t(i.renderArea.extent.width), uint64_t(i.renderArea.extent.height), uint64_t(i.layerCount), uint64_t(i.viewMask), uint64_t(i.colorAttachmentCount), uint64_t(i.pDepthAttachment != nullptr), uint64_t(i.pStencilAttachment != nullptr) }) s.push_back(v);
    for (uint32_t k = 0; k < i.colorAttachmentCount; k++) { auto& a = i.pColorAttachments[k]; for (uint64_t v : { uint64_t(a.sType), idOf(a.imageView), uint64_t(a.imageLayout), uint64_t(a.resolveMode), uint64_t(a.loadOp), uint64_t(a.storeOp) }) s.push_back(v); if (a.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) for (int j = 0; j < 4; j++) s.push_back(a.clearValue.color.uint32[j]); } }
  static void viewport(const VkViewport& v) { auto& s = out(N(CmdBuffer)(0), 2u); for (float f : { v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth }) putFloat(s, f); }
  static void scissor(const VkRect2D& r) { auto& s = out(N(CmdBuffer)(0), 3u); for (uint64_t v : { uint64_t(r.offset.x), uint64_t(r.offset.y), uint64_t(r.extent.width), uint64_t(r.extent.height) }) s.push_back(v); }
  static void barrier(N(CmdBuffer) b, const VkDependencyInfo& d) { putBarrier(out(b, 4u), d); }
  static void bindPipeline(N(CmdBuffer) b, VkPipelineBindPoint p, VkPipeline h) { auto& s = out(b, 5u); s.push_back(p); s.push_back(idOf(h)); }
  static void bind(N(CmdBuffer) b, const void* layout, size_t n, const N(DescriptorWrite)* w, size_t size, const void* data) { auto& s = out(b, 6u); s.push_back(*static_cast<const uint64_t*>(layout)); s.push_back(n);
    for (size_t i = 0; i < n; i++) { s.push_back(w[i].descriptorType); bool buffer = w[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; if (buffer) { putMemory(s, idOf(w[i].buffer.buffer), w[i].buffer.offset, w[i].buffer.size); if (i == 1u) { g_drawInfos = idOf(w[i].buffer.buffer); g_drawInfoOffset = w[i].buffer.offset; } } else s.push_back(w[i].descriptor ? g.descriptors.at(w[i].descriptor) : 0u); }
    s.push_back(size); s.push_back(hashBytes(data, size)); }
  static void draw(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { auto& s = out(N(CmdBuffer)(0), 7u); for (uint32_t v : { a, b, c, d }) s.push_back(v); }
  static void drawIndirect(VkBuffer h, VkDeviceSize o, uint32_t n, uint32_t stride) { auto& s = out(N(CmdBuffer)(0), 8u); if (!g.textIds.count(idOf(h))) s.push_back(n); s.push_back(stride); putMemory(s, idOf(h), o, uint64_t(n) * stride);
    // The text of the frame: characters at the front of the buffer, then the parameters
    auto& m = *g.memory.at(idOf(h)); if (g_drawInfos != idOf(h) || std::all_of(m.begin(), m.end(), [](char c) { return !c; })) return; if (!g.skipText) stream("text buffer").push_back(hashBytes(m.data(), m.size()));
    std::vector<Text> t; bool good = true; for (uint32_t i = 0; i < n; i++) { struct { uint32_t offset; uint16_t length, size; int16_t x, y; uint32_t color; } d; std::memcpy(&d, m.data() + g_drawInfoOffset + 16u * i, 16); uint32_t args[4]; std::memcpy(args, m.data() + o + stride * i, 16); good = good && args[0] == 6u * d.length && args[1] == 1u && !args[2] && !args[3]; t.push_back({ std::string(m.data() + d.offset, d.length), d.size, d.color, d.x, d.y }); } g.r->texts.push_back(std::move(t)); stream("draw parameters").push_back(good); }
  static void copyToImage(N(CmdBuffer) b, const VkCopyBufferToImageInfo2& i) { auto& s = out(b, 9u); s.push_back(i.sType); s.push_back(idOf(i.dstImage)); s.push_back(i.dstImageLayout); s.push_back(i.regionCount); auto& r = i.pRegions[0]; auto& m = *g.memory.at(idOf(i.srcBuffer));
    for (uint64_t v : { uint64_t(r.sType), r.bufferOffset, uint64_t(r.bufferRowLength), uint64_t(r.bufferImageHeight), uint64_t(r.imageSubresource.aspectMask), uint64_t(r.imageSubresource.mipLevel), uint64_t(r.imageSubresource.baseArrayLayer), uint64_t(r.imageSubresource.layerCount), uint64_t(r.imageOffset.x), uint64_t(r.imageExtent.width), uint64_t(r.imageExtent.height), uint64_t(r.imageExtent.depth) }) s.push_back(v); s.push_back(hashBytes(m.data(), m.size())); }
  static void copyBuffer(N(CmdBuffer) b, const VkCopyBufferInfo2& i) { auto& s = out(b, 10u); auto& r = i.pRegions[0]; for (uint64_t v : { uint64_t(i.sType), uint64_t(i.regionCount), uint64_t(r.sType), r.srcOffset, r.dstOffset, r.size }) s.push_back(v); putMemory(s, idOf(i.dstBuffer), 0u, 0u); }
  static void label(N(CmdBuffer) b, const VkDebugUtilsLabelEXT& l) { auto& s = out(b, 11u); s.push_back(hashBytes(l.pLabelName, std::strlen(l.pLabelName))); for (float f : l.color) putFloat(s, f); }
  static void misc(N(CmdBuffer) b, uint32_t op, std::initializer_list<uint64_t> v) { auto& s = out(b, op); s.insert(s.end(), v.begin(), v.end()); }
};
inline void trackId(uint64_t id) { if (!g.textIds.count(id)) g.r->tracked.insert(id); }
template <typename T> inline void trackAny(const T& o) { if constexpr (requires { o->m_id; }) trackId(o->m_id); }

// Built-in pipelines
struct ShaderNames { std::map<const uint32_t*, uint32_t> present; }; ShaderNames& presentShaders();
inline void putStage(std::vector<uint64_t>& s, const uint32_t* code, size_t bytes, const VkSpecializationInfo* spec) {
  // The port fixes the pixel shaders for presenting, so only which one it is can be compared
  auto e = presentShaders().present.find(code); if (e != presentShaders().present.end()) s.push_back(e->second); else { s.push_back(bytes); s.push_back(code ? hashBytes(code, bytes) : 0u); }
  s.push_back(spec != nullptr); if (!spec) return; s.push_back(spec->mapEntryCount); for (uint32_t i = 0; i < spec->mapEntryCount; i++) { auto& m = spec->pMapEntries[i]; s.push_back(m.constantID); s.push_back(m.offset); s.push_back(m.size); } s.push_back(spec->dataSize); s.push_back(hashBytes(spec->pData, spec->dataSize)); }
inline VkPipeline putGraphics(uint64_t layout, const util::N(BuiltInGraphicsState)& st, void (*stage)(std::vector<uint64_t>&, const util::N(BuiltInShaderStage)&), size_t dynamicStates) {
  auto& s = stream("pipelines"); uint64_t id = newId("pipeline"); s.push_back(id); s.push_back(layout); stage(s, st.vs); stage(s, st.gs); stage(s, st.fs); for (auto f : st.colorFormats) s.push_back(f); s.push_back(st.depthFormat); s.push_back(st.sampleCount);
  s.push_back(st.viState != nullptr); s.push_back(st.rsState != nullptr); s.push_back(st.dsState != nullptr); s.push_back(dynamicStates); s.push_back(st.iaState != nullptr); if (st.iaState) { s.push_back(st.iaState->sType); s.push_back(st.iaState->topology); s.push_back(st.iaState->primitiveRestartEnable); s.push_back(st.iaState->flags); }
  s.push_back(st.cbAttachment != nullptr); if (auto* b = st.cbAttachment) for (uint64_t v : { uint64_t(b->blendEnable), uint64_t(b->srcColorBlendFactor), uint64_t(b->dstColorBlendFactor), uint64_t(b->colorBlendOp), uint64_t(b->srcAlphaBlendFactor), uint64_t(b->dstAlphaBlendFactor), uint64_t(b->alphaBlendOp), uint64_t(b->colorWriteMask) }) s.push_back(v);
  return asHandle<VkPipeline>(id); }
// A layout is known by what it was created with
inline const N(PipelineLayout)* putLayout(uint32_t flags, VkShaderStageFlags stages, uint64_t size, const N(DescriptorSetLayoutBinding)* b, size_t n) {
  uint64_t h = mixHash(mixHash(flags, stages), size); for (size_t i = 0; i < n; i++) h = mixHash(mixHash(mixHash(h, b[i].getDescriptorType()), b[i].getDescriptorCount()), b[i].getStageMask());
  return reinterpret_cast<const N(PipelineLayout)*>(new uint64_t(h)); }
inline uint64_t layoutId(const N(PipelineLayout)* l) { return *reinterpret_cast<const uint64_t*>(l); }
inline VKAPI_ATTR void VKAPI_CALL destroyStub(VkDevice, VkPipeline p, const VkAllocationCallbacks*) { g.r->tracked.insert(idOf(p) | (1ull << 60)); }

class N(DeviceBase) : public Counted { public:
  N(StatCounters) getStatCounters() { N(StatCounters) r; for (uint32_t i = 0; i < kCounters; i++) r.setCtr(N(StatCounter)(i), g.f->counters[i]); return r; }
  N(MemoryStats) getMemoryStats(uint32_t i) { N(MemoryStats) r = { }; r.memoryAllocated = g.f->heaps[i][0]; r.memoryUsed = g.f->heaps[i][1]; r.memoryBudget = g.f->heaps[i][2]; return r; }
  N(SharedAllocationCacheStats) getMemoryAllocationStats(N(MemoryAllocationStats)& s) { s = { }; for (uint32_t i = 0; i < kTypes; i++) { auto& t = g.f->types[i]; auto& d = s.memoryTypes[i]; d.properties.propertyFlags = t.flags; d.properties.heapIndex = t.heap; d.chunkIndex = t.first; d.chunkCount = t.count; }
    for (auto& k : g.f->chunks) { auto& d = s.chunks.emplace_back(); d.capacity = k.capacity; d.used = k.used; d.pageMaskOffset = k.pageMaskOffset; d.pageCount = k.pageCount; d.mapped = k.mapped; d.active = k.active; } s.pageMasks = g.f->masks; N(SharedAllocationCacheStats) r = { }; r.requestCount = g.f->requests; r.missCount = g.f->misses; r.size = g.f->cacheSize; return r; }
  Rc<N(Buffer)> createBuffer(const N(BufferCreateInfo)& i, VkMemoryPropertyFlags m) { return Rc<N(Buffer)>(leak(new N(Buffer)(i, m))); }
  Rc<N(Image)> createImage(const N(ImageCreateInfo)& i, VkMemoryPropertyFlags m) { return Rc<N(Image)>(leak(new N(Image)(i, m))); }
  Rc<N(Sampler)> createSampler(const N(SamplerKey)& k) { auto s = leak(new N(Sampler)()); s->m_id = k.hash() | 1u; return Rc<N(Sampler)>(s); }
  Rc<N(GpuQuery)> createRawQuery(VkQueryType t) { auto q = leak(new N(GpuQuery)()); q->m_id = newId("query") + t; return Rc<N(GpuQuery)>(q); }
};
inline VkPhysicalDeviceMemoryProperties memoryProperties() { VkPhysicalDeviceMemoryProperties r = { }; r.memoryHeapCount = kHeaps; for (uint32_t i = 0; i < kHeaps; i++) r.memoryHeaps[i].flags = g.c->heapFlags[i]; return r; }
template <typename Info> inline void fillInfo(Info& i) { std::snprintf(i.core.properties.deviceName, 256, "%s", g.c->deviceName.c_str()); std::snprintf(i.vk12.driverName, 256, "%s", g.c->driverName.c_str()); std::snprintf(i.vk12.driverInfo, 256, "%s", g.c->driverInfo.c_str()); i.core.properties.limits.timestampPeriod = g.c->timestampPeriod; uint32_t v = g.c->driverVersion; i.driverVersion = std::remove_reference_t<decltype(i.driverVersion)>(v & 0xffu, (v >> 8) & 0xffu, v >> 16); }
