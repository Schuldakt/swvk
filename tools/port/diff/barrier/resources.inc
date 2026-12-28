// The stub resources, command list and device of both halves: only what barriers use. N(x) is the
// type x of this half. Included inside the namespace of each half.
class N(Buffer) { public: int dummy = 0; };
struct StubViewInfo { VkDeviceSize offset = 0, size = 0; };
struct StubFormat { VkDeviceSize elementSize = 0; };
class N(BufferView) { public: N(Buffer)* b = nullptr; StubViewInfo i; const FORMAT* f = nullptr;
  N(Buffer)* buffer() const { return b; } StubViewInfo info() const { return i; } const FORMAT* formatInfo() const { return f; } };
class N(Image) { public: int dummy = 0; };
class N(ImageView) { public: N(Image)* im = nullptr; VkImageSubresourceRange r = {}; VkImageLayout l = VK_IMAGE_LAYOUT_UNDEFINED;
  N(Image)* image() const { return im; } VkImageSubresourceRange imageSubresources() const { return r; } VkImageLayout getLayout() const { return l; } };
struct StubHints { bool preferRenderPassOps = false; };
class N(Device) { public: StubHints h; StubHints perfHints() const { return h; } };
// Writes every batch that would go to Vulkan to the trace
class N(CommandList) : public RcObject { public: Trace* t = nullptr;
  void write(uint32_t cmd, const VkDependencyInfo& d) { auto& o = *t; o.push_back(0xBA44); o.push_back(cmd); o.push_back(d.sType); o.push_back(uint64_t(d.pNext)); o.push_back(d.dependencyFlags); o.push_back(d.memoryBarrierCount); o.push_back(d.bufferMemoryBarrierCount); o.push_back(d.imageMemoryBarrierCount);
    for (uint32_t i = 0; i < d.memoryBarrierCount; i++) { auto& b = d.pMemoryBarriers[i]; for (uint64_t v : { uint64_t(b.sType), uint64_t(b.pNext), uint64_t(b.srcStageMask), uint64_t(b.srcAccessMask), uint64_t(b.dstStageMask), uint64_t(b.dstAccessMask) }) o.push_back(v); }
    for (uint32_t i = 0; i < d.imageMemoryBarrierCount; i++) { auto& b = d.pImageMemoryBarriers[i]; for (uint64_t v : { uint64_t(b.sType), uint64_t(b.pNext), uint64_t(b.srcStageMask), uint64_t(b.srcAccessMask), uint64_t(b.dstStageMask), uint64_t(b.dstAccessMask), uint64_t(b.oldLayout), uint64_t(b.newLayout), uint64_t(b.srcQueueFamilyIndex), uint64_t(b.dstQueueFamilyIndex), uint64_t(b.image), uint64_t(b.subresourceRange.aspectMask), uint64_t(b.subresourceRange.baseMipLevel), uint64_t(b.subresourceRange.levelCount), uint64_t(b.subresourceRange.baseArrayLayer), uint64_t(b.subresourceRange.layerCount) }) o.push_back(v); } }
