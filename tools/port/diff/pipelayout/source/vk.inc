// The stub Vulkan device of both halves. Included inside the namespace of each half, after the
// Vulkan headers. Everything it is asked to do goes to the trace.
#pragma once
struct StubVk {
  std::vector<uint64_t> trace;
  uint64_t nextHandle = 0x1000;
  uint32_t slot = 64, header = 32, setsPerPool = 3;
  int failSet = 0, failLayout = 0, failAlloc = 0;
  std::map<uint64_t, std::vector<VkDescriptorSetLayoutBinding>> sets;
  std::map<uint64_t, uint32_t> live;
  void add(std::initializer_list<uint64_t> l) { trace.insert(trace.end(), l); }
  VkDevice device() const { return VkDevice(uintptr_t(0x77)); }
  static bool fail(int& n) { return n && !--n; }

  VkResult vkCreateDescriptorSetLayout(VkDevice, const VkDescriptorSetLayoutCreateInfo* i, const void*, VkDescriptorSetLayout* o) {
    add({1, uint64_t(i->sType), uint64_t(i->pNext), i->flags, i->bindingCount});
    if (fail(failSet)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    auto& s = sets[nextHandle];
    for (uint32_t n = 0; n < i->bindingCount; n++) { auto& b = i->pBindings[n]; s.push_back(b);
      add({b.binding, uint64_t(b.descriptorType), b.descriptorCount, b.stageFlags, uint64_t(b.pImmutableSamplers)}); }
    *o = VkDescriptorSetLayout(nextHandle++); return VK_SUCCESS;
  }
  void vkDestroyDescriptorSetLayout(VkDevice, VkDescriptorSetLayout l, const void*) { add({2, uint64_t(l)}); }
  VkResult vkCreateDescriptorUpdateTemplate(VkDevice, const VkDescriptorUpdateTemplateCreateInfo* i, const void*, VkDescriptorUpdateTemplate* o) {
    add({3, uint64_t(i->sType), uint64_t(i->pNext), i->flags, i->descriptorUpdateEntryCount, uint64_t(i->templateType), uint64_t(i->descriptorSetLayout), uint64_t(i->pipelineBindPoint), uint64_t(i->pipelineLayout), i->set});
    for (uint32_t n = 0; n < i->descriptorUpdateEntryCount; n++) { auto& e = i->pDescriptorUpdateEntries[n];
      add({e.dstBinding, e.dstArrayElement, e.descriptorCount, uint64_t(e.descriptorType), e.offset, e.stride}); }
    *o = VkDescriptorUpdateTemplate(nextHandle++); return VK_SUCCESS;
  }
  void vkDestroyDescriptorUpdateTemplate(VkDevice, VkDescriptorUpdateTemplate t, const void*) { add({4, uint64_t(t)}); }
  VkResult vkCreatePipelineLayout(VkDevice, const VkPipelineLayoutCreateInfo* i, const void*, VkPipelineLayout* o) {
    add({5, uint64_t(i->sType), uint64_t(i->pNext), i->flags, i->setLayoutCount, i->pushConstantRangeCount, i->pSetLayouts != nullptr, i->pPushConstantRanges != nullptr});
    for (uint32_t n = 0; n < i->setLayoutCount; n++) add({uint64_t(i->pSetLayouts[n])});
    for (uint32_t n = 0; n < i->pushConstantRangeCount; n++) add({i->pPushConstantRanges[n].stageFlags, i->pPushConstantRanges[n].offset, i->pPushConstantRanges[n].size});
    if (fail(failLayout)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *o = VkPipelineLayout(nextHandle++); return VK_SUCCESS;
  }
  void vkDestroyPipelineLayout(VkDevice, VkPipelineLayout l, const void*) { add({6, uint64_t(l)}); }
  void vkGetDescriptorSetLayoutSizeEXT(VkDevice, VkDescriptorSetLayout l, VkDeviceSize* o) {
    *o = header; for (auto& b : sets[uint64_t(l)]) *o += slot * b.descriptorCount; add({7, uint64_t(l), *o});
  }
  void vkGetDescriptorSetLayoutBindingOffsetEXT(VkDevice, VkDescriptorSetLayout l, uint32_t n, VkDeviceSize* o) {
    VkDeviceSize at = header; *o = 0; for (auto& b : sets[uint64_t(l)]) { if (b.binding == n) *o = at; at += slot * b.descriptorCount; } add({8, uint64_t(l), n, *o});
  }
  VkResult vkCreateDescriptorPool(VkDevice, const VkDescriptorPoolCreateInfo* i, const void*, VkDescriptorPool* o) {
    add({9, uint64_t(i->sType), uint64_t(i->pNext), i->flags, i->maxSets, i->poolSizeCount});
    for (uint32_t n = 0; n < i->poolSizeCount; n++) add({uint64_t(i->pPoolSizes[n].type), i->pPoolSizes[n].descriptorCount});
    *o = VkDescriptorPool(nextHandle++); return VK_SUCCESS;
  }
  void vkDestroyDescriptorPool(VkDevice, VkDescriptorPool p, const void*) { add({10, uint64_t(p)}); }
  VkResult vkResetDescriptorPool(VkDevice, VkDescriptorPool p, uint32_t f) { add({11, uint64_t(p), f}); live[uint64_t(p)] = 0; return VK_SUCCESS; }
  VkResult vkAllocateDescriptorSets(VkDevice, const VkDescriptorSetAllocateInfo* i, VkDescriptorSet* o) {
    add({12, uint64_t(i->sType), uint64_t(i->pNext), uint64_t(i->descriptorPool), i->descriptorSetCount, uint64_t(i->pSetLayouts[0])});
    if (fail(failAlloc)) return VK_ERROR_FRAGMENTED_POOL;
    if (live[uint64_t(i->descriptorPool)] >= setsPerPool) return VK_ERROR_OUT_OF_POOL_MEMORY;
    live[uint64_t(i->descriptorPool)]++; *o = VkDescriptorSet(nextHandle++); return VK_SUCCESS;
  }
};
