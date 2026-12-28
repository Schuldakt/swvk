// The stub Vulkan device and buffer of both halves. Included inside the namespace of each half,
// after the Vulkan headers. Everything the device is asked to do goes to the trace.
#pragma once
struct StubVk {
  std::vector<uint64_t> trace; bool frozen = false; // calls stay harmless, but leave no trace
  uint64_t nextHandle = 0x1000; uint32_t logs[4] = { }; int failSampler = 0;
  std::map<uint32_t, uint32_t> colors; uint32_t slot = 64, header = 32;
  void add(std::initializer_list<uint64_t> l) { if (!frozen) trace.insert(trace.end(), l); }
  void addf(std::initializer_list<float> l) { for (float f : l) { uint32_t u; memcpy(&u, &f, 4); add({ u }); } }
  VkDevice device() const { return VkDevice(uintptr_t(0x77)); }
  void info(const VkSamplerCreateInfo& i) {
    add({ 1, uint64_t(i.sType), i.flags, uint64_t(i.magFilter), uint64_t(i.minFilter), uint64_t(i.mipmapMode), uint64_t(i.addressModeU), uint64_t(i.addressModeV), uint64_t(i.addressModeW),
      i.anisotropyEnable, i.compareEnable, uint64_t(i.compareOp), uint64_t(i.borderColor), i.unnormalizedCoordinates });
    addf({ i.mipLodBias, i.maxAnisotropy, i.minLod, i.maxLod });
    for (auto p = (const VkBaseInStructure*)i.pNext; p; p = p->pNext) { add({ 2, uint64_t(p->sType) });
      switch (p->sType) {
        case VK_STRUCTURE_TYPE_SAMPLER_BORDER_COLOR_COMPONENT_MAPPING_CREATE_INFO_EXT: { auto& e = *(const VkSamplerBorderColorComponentMappingCreateInfoEXT*)p; add({ uint64_t(e.components.r), uint64_t(e.components.g), uint64_t(e.components.b), uint64_t(e.components.a), e.srgb }); } break;
        case VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT: color(*(const VkSamplerCustomBorderColorCreateInfoEXT*)p); break;
        case VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_INDEX_CREATE_INFO_EXT: add({ ((const VkSamplerCustomBorderColorIndexCreateInfoEXT*)p)->index }); break;
        case VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO: add({ uint64_t(((const VkSamplerReductionModeCreateInfo*)p)->reductionMode) }); break;
        default: add({ ~0ull }); } }
  }
  void color(const VkSamplerCustomBorderColorCreateInfoEXT& c) { add({ uint64_t(c.format) }); for (auto x : c.customBorderColor.uint32) add({ x }); }
  VkResult vkCreateSampler(VkDevice, const VkSamplerCreateInfo* i, const void*, VkSampler* o) { add({ 3 }); info(*i); if (failSampler && !--failSampler) return VK_ERROR_OUT_OF_HOST_MEMORY; *o = VkSampler(nextHandle++); return VK_SUCCESS; }
  void vkDestroySampler(VkDevice, VkSampler s, const void*) { add({ 4, uint64_t(s) }); }
  VkResult vkCreateDescriptorSetLayout(VkDevice, const VkDescriptorSetLayoutCreateInfo* i, const void*, VkDescriptorSetLayout* o) {
    auto& f = *(const VkDescriptorSetLayoutBindingFlagsCreateInfo*)i->pNext; auto& b = i->pBindings[0];
    add({ 5, uint64_t(i->sType), i->flags, i->bindingCount, b.binding, uint64_t(b.descriptorType), b.descriptorCount, b.stageFlags, uint64_t(b.pImmutableSamplers), uint64_t(f.sType), uint64_t(f.pNext), f.bindingCount, f.pBindingFlags[0] });
    *o = VkDescriptorSetLayout(nextHandle++); return VK_SUCCESS; }
  void vkDestroyDescriptorSetLayout(VkDevice, VkDescriptorSetLayout l, const void*) { add({ 6, uint64_t(l) }); }
  VkResult vkCreateDescriptorPool(VkDevice, const VkDescriptorPoolCreateInfo* i, const void*, VkDescriptorPool* o) {
    add({ 7, uint64_t(i->sType), uint64_t(i->pNext), i->flags, i->maxSets, i->poolSizeCount, uint64_t(i->pPoolSizes->type), i->pPoolSizes->descriptorCount }); *o = VkDescriptorPool(nextHandle++); return VK_SUCCESS; }
  void vkDestroyDescriptorPool(VkDevice, VkDescriptorPool p, const void*) { add({ 8, uint64_t(p) }); }
  VkResult vkAllocateDescriptorSets(VkDevice, const VkDescriptorSetAllocateInfo* i, VkDescriptorSet* o) {
    add({ 9, uint64_t(i->sType), uint64_t(i->pNext), uint64_t(i->descriptorPool), i->descriptorSetCount, uint64_t(i->pSetLayouts[0]) }); *o = VkDescriptorSet(nextHandle++); return VK_SUCCESS; }
  void vkGetDescriptorSetLayoutSizeEXT(VkDevice, VkDescriptorSetLayout l, VkDeviceSize* o) { add({ 10, uint64_t(l) }); *o = header + slot * 2048; }
  void vkGetDescriptorSetLayoutBindingOffsetEXT(VkDevice, VkDescriptorSetLayout l, uint32_t n, VkDeviceSize* o) { add({ 11, uint64_t(l), n }); *o = header; }
  void vkUpdateDescriptorSets(VkDevice, uint32_t n, const VkWriteDescriptorSet* w, uint32_t c, const VkCopyDescriptorSet* p) {
    add({ 12, n, c, uint64_t(p), uint64_t(w->sType), uint64_t(w->pNext), uint64_t(w->dstSet), w->dstBinding, w->dstArrayElement, w->descriptorCount, uint64_t(w->descriptorType), uint64_t(w->pBufferInfo), uint64_t(w->pTexelBufferView),
      uint64_t(w->pImageInfo->sampler), uint64_t(w->pImageInfo->imageView), uint64_t(w->pImageInfo->imageLayout) }); }
  void vkGetDescriptorEXT(VkDevice, const VkDescriptorGetInfoEXT* i, size_t s, void* d) { add({ 13, uint64_t(i->sType), uint64_t(i->pNext), uint64_t(i->type), uint64_t(*i->data.pSampler), s, uint64_t(d) }); }
  VkResult vkWriteSamplerDescriptorsEXT(VkDevice, uint32_t n, const VkSamplerCreateInfo* i, const VkHostAddressRangeEXT* h) { add({ 14, n, uint64_t(h->address), h->size }); info(*i); return VK_SUCCESS; }
  VkResult vkRegisterCustomBorderColorEXT(VkDevice, const VkSamplerCustomBorderColorCreateInfoEXT* c, VkBool32 r, uint32_t* i) {
    add({ 15, uint64_t(c->sType), uint64_t(c->pNext), r, *i }); color(*c); return colors[*i]++ ? (colors[*i]--, VK_ERROR_TOO_MANY_OBJECTS) : VK_SUCCESS; }
  void vkUnregisterCustomBorderColorEXT(VkDevice, uint32_t i) { add({ 16, i }); if (colors[i]) colors[i]--; }
  // Buffers have made-up addresses, and start somewhere in a larger Vulkan buffer
  uint64_t buffer(uint64_t size, uint32_t usage, uint32_t rest, const char* name, uint32_t mem) { add({ 17, size, usage, rest, strlen(name), mem }); return nextHandle++; }
};
