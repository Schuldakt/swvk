// Pipeline functions of the stub Vulkan device, on top of those of the pipeline layout harness.
// Included inside the namespace of each half. Every field of every create info goes to the trace.
// Objects are destroyed in the order of a hash map, whose keys contain addresses, so destruction
// is collected and written in sorted order by flush().
struct PipeVk : StubVk {
  std::vector<std::array<uint64_t, 2>> destroyed; uint32_t failMask = 0, calls = 0; bool cached = false;
  void flush() { std::sort(destroyed.begin(), destroyed.end()); add({ 70, destroyed.size() }); for (auto& d : destroyed) add({ d[0], d[1] }); destroyed.clear(); }
  static uint64_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
  void addSpec(const VkSpecializationInfo* s) { add({ 71, s != nullptr }); if (!s) return; add({ s->mapEntryCount, s->dataSize, s->pMapEntries != nullptr, s->pData != nullptr });
    for (uint32_t n = 0; n < s->mapEntryCount; n++) add({ s->pMapEntries[n].constantID, s->pMapEntries[n].offset, s->pMapEntries[n].size });
    for (size_t n = 0; n < s->dataSize / 4; n++) add({ static_cast<const uint32_t*>(s->pData)[n] }); }
  void addChain(const void* p) { for (auto* s = static_cast<const VkBaseInStructure*>(p); s; s = s->pNext) {
    add({ 50, uint64_t(s->sType) });
    switch (s->sType) {
      case VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO: add({ reinterpret_cast<const VkPipelineCreateFlags2CreateInfo*>(s)->flags }); break;
      case VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT: add({ reinterpret_cast<const VkGraphicsPipelineLibraryCreateInfoEXT*>(s)->flags }); break;
      case VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR: { auto* i = reinterpret_cast<const VkPipelineLibraryCreateInfoKHR*>(s); add({ i->libraryCount }); for (uint32_t n = 0; n < i->libraryCount; n++) add({ uint64_t(i->pLibraries[n]) }); } break;
      case VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO: { auto* i = reinterpret_cast<const VkPipelineRenderingCreateInfo*>(s); add({ i->viewMask, i->colorAttachmentCount, i->pColorAttachmentFormats != nullptr, uint64_t(i->depthAttachmentFormat), uint64_t(i->stencilAttachmentFormat) });
        for (uint32_t n = 0; n < i->colorAttachmentCount; n++) add({ uint64_t(i->pColorAttachmentFormats[n]) }); } break;
      case VK_STRUCTURE_TYPE_ATTACHMENT_SAMPLE_COUNT_INFO_NV: { auto* i = reinterpret_cast<const VkAttachmentSampleCountInfoNV*>(s); add({ i->colorAttachmentCount, uint64_t(i->depthStencilAttachmentSamples) }); for (uint32_t n = 0; n < i->colorAttachmentCount; n++) add({ uint64_t(i->pColorAttachmentSamples[n]) }); } break;
      case VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT: { auto* i = reinterpret_cast<const VkPipelineVertexInputDivisorStateCreateInfoEXT*>(s); add({ i->vertexBindingDivisorCount }); for (uint32_t n = 0; n < i->vertexBindingDivisorCount; n++) add({ i->pVertexBindingDivisors[n].binding, i->pVertexBindingDivisors[n].divisor }); } break;
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT: { auto* i = reinterpret_cast<const VkPipelineRasterizationDepthClipStateCreateInfoEXT*>(s); add({ i->flags, i->depthClipEnable }); } break;
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT: { auto* i = reinterpret_cast<const VkPipelineRasterizationConservativeStateCreateInfoEXT*>(s); add({ i->flags, uint64_t(i->conservativeRasterizationMode), bits(i->extraPrimitiveOverestimationSize) }); } break;
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT: { auto* i = reinterpret_cast<const VkPipelineRasterizationLineStateCreateInfoEXT*>(s); add({ uint64_t(i->lineRasterizationMode), i->stippledLineEnable, i->lineStippleFactor, i->lineStipplePattern }); } break;
      case VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO: { auto* i = reinterpret_cast<const VkShaderModuleCreateInfo*>(s); uint64_t h = 0xcbf29ce484222325ull; for (size_t n = 0; n < i->codeSize / 4; n++) h = (h ^ i->pCode[n]) * 0x100000001b3ull; add({ i->flags, i->codeSize, h }); } break;
      case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT: { auto* i = reinterpret_cast<const VkPipelineShaderStageModuleIdentifierCreateInfoEXT*>(s); add({ i->identifierSize }); for (uint32_t n = 0; n < i->identifierSize; n++) add({ i->pIdentifier[n] }); } break;
      case VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT: { auto* i = reinterpret_cast<const VkShaderDescriptorSetAndBindingMappingInfoEXT*>(s); add({ i->mappingCount });
        for (uint32_t n = 0; n < i->mappingCount; n++) { auto& e = i->pMappings[n]; add({ e.descriptorSet, e.firstBinding, e.bindingCount, e.resourceMask, uint64_t(e.source) }); } } break;
      default: add({ ~0ull });
    } } }
  void addStage(const VkPipelineShaderStageCreateInfo& s) { add({ 51, uint64_t(s.sType), s.flags, uint64_t(s.stage) }); for (const char* c = s.pName; *c; c++) add({ uint64_t(*c) }); addSpec(s.pSpecializationInfo); addChain(s.pNext); }
  void addStencil(const VkStencilOpState& s) { add({ uint64_t(s.failOp), uint64_t(s.passOp), uint64_t(s.depthFailOp), uint64_t(s.compareOp), s.compareMask, s.writeMask, s.reference }); }
  VkResult result(VkPipeline* o, const void* chain) {
    VkPipelineCreateFlags2 f = 0; for (auto* s = static_cast<const VkBaseInStructure*>(chain); s; s = s->pNext) if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO) f = reinterpret_cast<const VkPipelineCreateFlags2CreateInfo*>(s)->flags;
    *o = VK_NULL_HANDLE; calls++;
    if ((f & VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) && !cached) return VK_PIPELINE_COMPILE_REQUIRED;
    if (failMask >> (calls & 31) & 1) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *o = VkPipeline(nextHandle++); return VK_SUCCESS; }
  VkResult vkCreateGraphicsPipelines(VkDevice, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo* i, const void*, VkPipeline* o) {
    add({ 52, uint64_t(c), n, uint64_t(i->sType), i->flags, i->stageCount, uint64_t(i->layout), uint64_t(i->renderPass), i->subpass, uint64_t(i->basePipelineHandle), uint64_t(int64_t(i->basePipelineIndex)) }); addChain(i->pNext);
    for (uint32_t s = 0; s < i->stageCount; s++) addStage(i->pStages[s]);
    add({ i->pVertexInputState != nullptr, i->pInputAssemblyState != nullptr, i->pTessellationState != nullptr, i->pViewportState != nullptr, i->pRasterizationState != nullptr, i->pMultisampleState != nullptr, i->pDepthStencilState != nullptr, i->pColorBlendState != nullptr, i->pDynamicState != nullptr });
    if (auto* v = i->pVertexInputState) { add({ uint64_t(v->sType), v->flags, v->vertexBindingDescriptionCount, v->vertexAttributeDescriptionCount, v->pVertexBindingDescriptions != nullptr, v->pVertexAttributeDescriptions != nullptr });
      for (uint32_t s = 0; s < v->vertexBindingDescriptionCount; s++) { auto& b = v->pVertexBindingDescriptions[s]; add({ b.binding, b.stride, uint64_t(b.inputRate) }); }
      for (uint32_t s = 0; s < v->vertexAttributeDescriptionCount; s++) { auto& a = v->pVertexAttributeDescriptions[s]; add({ a.location, a.binding, uint64_t(a.format), a.offset }); }
      addChain(v->pNext); }
    if (auto* a = i->pInputAssemblyState) add({ uint64_t(a->sType), uint64_t(a->pNext), a->flags, uint64_t(a->topology), a->primitiveRestartEnable });
    if (auto* v = i->pViewportState) add({ uint64_t(v->sType), uint64_t(v->pNext), v->flags, v->viewportCount, v->scissorCount, v->pViewports != nullptr, v->pScissors != nullptr });
    if (auto* r = i->pRasterizationState) { add({ uint64_t(r->sType), r->flags, r->depthClampEnable, r->rasterizerDiscardEnable, uint64_t(r->polygonMode), r->cullMode, uint64_t(r->frontFace), r->depthBiasEnable, bits(r->lineWidth), bits(r->depthBiasConstantFactor), bits(r->depthBiasClamp), bits(r->depthBiasSlopeFactor) }); addChain(r->pNext); }
    if (auto* m = i->pMultisampleState) add({ uint64_t(m->sType), uint64_t(m->pNext), m->flags, uint64_t(m->rasterizationSamples), m->sampleShadingEnable, bits(m->minSampleShading), m->pSampleMask ? *m->pSampleMask : ~0ull, m->alphaToCoverageEnable, m->alphaToOneEnable });
    if (auto* d = i->pDepthStencilState) { add({ uint64_t(d->sType), uint64_t(d->pNext), d->flags, d->depthTestEnable, d->depthWriteEnable, uint64_t(d->depthCompareOp), d->depthBoundsTestEnable, d->stencilTestEnable, bits(d->minDepthBounds), bits(d->maxDepthBounds) }); addStencil(d->front); addStencil(d->back); }
    if (auto* b = i->pColorBlendState) { add({ uint64_t(b->sType), uint64_t(b->pNext), b->flags, b->logicOpEnable, uint64_t(b->logicOp), b->attachmentCount, b->pAttachments != nullptr }); for (float f : b->blendConstants) add({ bits(f) });
      for (uint32_t s = 0; s < b->attachmentCount; s++) { auto& a = b->pAttachments[s]; add({ a.blendEnable, uint64_t(a.srcColorBlendFactor), uint64_t(a.dstColorBlendFactor), uint64_t(a.colorBlendOp), uint64_t(a.srcAlphaBlendFactor), uint64_t(a.dstAlphaBlendFactor), uint64_t(a.alphaBlendOp), a.colorWriteMask }); } }
    if (auto* d = i->pDynamicState) { add({ uint64_t(d->sType), uint64_t(d->pNext), d->flags, d->dynamicStateCount, d->pDynamicStates != nullptr || !d->dynamicStateCount }); for (uint32_t s = 0; s < d->dynamicStateCount; s++) add({ uint64_t(d->pDynamicStates[s]) }); }
    return result(o, i->pNext); }
  VkResult vkCreateComputePipelines(VkDevice, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo* i, const void*, VkPipeline* o) {
    add({ 59, uint64_t(c), n, uint64_t(i->sType), i->flags, uint64_t(i->layout), uint64_t(i->basePipelineHandle), uint64_t(int64_t(i->basePipelineIndex)) }); addChain(i->pNext); addStage(i->stage); return result(o, i->pNext); }
  void vkDestroyPipeline(VkDevice, VkPipeline p, const void*) { if (p) destroyed.push_back({ 60, uint64_t(p) }); }
  void vkDestroyDescriptorSetLayout(VkDevice, VkDescriptorSetLayout l, const void*) { if (l) destroyed.push_back({ 2, uint64_t(l) }); }
  void vkDestroyDescriptorUpdateTemplate(VkDevice, VkDescriptorUpdateTemplate t, const void*) { if (t) destroyed.push_back({ 4, uint64_t(t) }); }
  void vkDestroyPipelineLayout(VkDevice, VkPipelineLayout l, const void*) { if (l) destroyed.push_back({ 6, uint64_t(l) }); }
  void vkGetShaderModuleCreateInfoIdentifierEXT(VkDevice, const VkShaderModuleCreateInfo* i, VkShaderModuleIdentifierEXT* o) {
    uint32_t h = 2166136261u; for (size_t n = 0; n < i->codeSize / 4; n++) h = (h ^ i->pCode[n]) * 16777619u; add({ 61, i->codeSize, h });
    o->identifierSize = 4 + h % 29; for (uint32_t n = 0; n < o->identifierSize; n++) o->identifier[n] = uint8_t(h >> (n % 4 * 8)); }
};
