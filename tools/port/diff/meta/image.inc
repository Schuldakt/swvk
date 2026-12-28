class IMAGE;
class VIEW : public RcObject { public:
  VIEW(IMAGE* i, const KEY& k) : m_image(i), m_key(k) { }
  const KEY& info() const { return m_key; } IMAGE* image() const { return m_image; }
  VkExtent3D mipLevelExtent(uint32_t l) const;
  VkImageSubresourceRange imageSubresources() const { return { m_key.aspects, m_key.mipIndex, m_key.mipCount, m_key.layerIndex, m_key.layerCount }; }
  private: IMAGE* m_image; KEY m_key; };
struct StubImageInfo { VkImageType type; VkExtent3D extent; };
class IMAGE : public RcObject { public:
  IMAGE(StubImageInfo i) : m_info(i) { }
  const StubImageInfo& info() const { return m_info; }
  Rc<VIEW> createView(const KEY& k) {
    for (uint32_t v : { uint32_t(m_info.type), uint32_t(k.viewType), k.usage, uint32_t(k.format), uint32_t(k.layout), k.aspects, k.allowTypeMismatch, uint32_t(k.mipIndex), uint32_t(k.mipCount), uint32_t(k.layerIndex), uint32_t(k.layerCount), uint32_t(k.packedSwizzle) }) g_result->put(v);
    return Rc<VIEW>(new VIEW(this, k)); }
  private: StubImageInfo m_info; };
inline VkExtent3D VIEW::mipLevelExtent(uint32_t l) const { return mipExtent(m_image->info().extent, l + m_key.mipIndex); }
