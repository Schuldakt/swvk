// fields: P = properties class
struct StubVkd { VkDevice device() const { return nullptr; }
  VkResult vkWriteResourceDescriptorsEXT(VkDevice,uint32_t,const VkResourceDescriptorInfoEXT*i,const VkHostAddressRangeEXT*a) const { memset(a->address,0x40+i->type,7+i->type); return VK_SUCCESS; }
  void vkGetDescriptorEXT(VkDevice,const VkDescriptorGetInfoEXT*i,size_t n,void*d) const { memset(d,0x80+i->type,n); } };
struct StubVki { uint64_t s[16]; uint64_t vkGetPhysicalDeviceDescriptorSizeEXT(VkPhysicalDevice,VkDescriptorType t) const { return s[t]; } };
struct StubAd { StubVki i; const StubVki* vki() const { return &i; } VkPhysicalDevice handle() const { return nullptr; } };
struct StubProps { VkPhysicalDeviceDescriptorHeapPropertiesEXT extDescriptorHeap{}; VkPhysicalDeviceDescriptorBufferPropertiesEXT extDescriptorBuffer{}; };
class DEV { public: int mode=0; StubVkd v; StubAd a; StubProps p; PROPS* d=nullptr;
  bool canUseDescriptorHeap() const { return mode==2; } bool canUseDescriptorBuffer() const { return mode==1; }
  const StubVkd* vkd() const { return &v; } const StubAd* adapter() const { return &a; } const StubProps& properties() const { return p; }
  const PROPS& getDescriptorProperties() const { return *d; } };
