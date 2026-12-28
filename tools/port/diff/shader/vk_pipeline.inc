// Pipeline functions of the stub Vulkan device, on top of those of the pipeline layout harness.
// Included inside the namespace of each half. Everything goes to the trace, including the code.
struct ShaderVk : StubVk {
  void vkOps(uint32_t x) { failMask = x & (x >> 8) & (x >> 16); cached = x >> 31; }
  uint32_t failMask = 0; bool cached = false; uint32_t calls = 0;
  void addChain(const void* p) { for (auto* s = static_cast<const VkBaseInStructure*>(p); s; s = s->pNext) {
    add({ 50, uint64_t(s->sType) });
    switch (s->sType) {
      case VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO: add({ reinterpret_cast<const VkPipelineCreateFlags2CreateInfo*>(s)->flags }); break;
      case VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT: add({ reinterpret_cast<const VkGraphicsPipelineLibraryCreateInfoEXT*>(s)->flags }); break;
      case VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO: { auto* i = reinterpret_cast<const VkPipelineRenderingCreateInfo*>(s); add({ i->viewMask, i->colorAttachmentCount, uint64_t(i->depthAttachmentFormat), uint64_t(i->stencilAttachmentFormat) }); } break;
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT: add({ reinterpret_cast<const VkPipelineRasterizationDepthClipStateCreateInfoEXT*>(s)->depthClipEnable }); break;
      case VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO: { auto* i = reinterpret_cast<const VkShaderModuleCreateInfo*>(s); add({ i->flags, i->codeSize }); for (size_t n = 0; n < i->codeSize / 4; n++) add({ i->pCode[n] }); } break;
      case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT: { auto* i = reinterpret_cast<const VkPipelineShaderStageModuleIdentifierCreateInfoEXT*>(s); add({ i->identifierSize }); for (uint32_t n = 0; n < i->identifierSize; n++) add({ i->pIdentifier[n] }); } break;
      case VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT: { auto* i = reinterpret_cast<const VkShaderDescriptorSetAndBindingMappingInfoEXT*>(s); add({ i->mappingCount });
        for (uint32_t n = 0; n < i->mappingCount; n++) { auto& e = i->pMappings[n]; add({ e.descriptorSet, e.firstBinding, e.bindingCount, e.resourceMask, uint64_t(e.source) }); } } break;
      default: add({ ~0ull });
    } } }
  void addStage(const VkPipelineShaderStageCreateInfo& s) { add({ 51, uint64_t(s.sType), s.flags, uint64_t(s.stage), uint64_t(s.pSpecializationInfo) }); for (const char* c = s.pName; *c; c++) add({ uint64_t(*c) }); addChain(s.pNext); }
  VkResult result(VkPipeline* o, const void* chain) {
    VkPipelineCreateFlags2 f = 0; for (auto* s = static_cast<const VkBaseInStructure*>(chain); s; s = s->pNext) if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO) f = reinterpret_cast<const VkPipelineCreateFlags2CreateInfo*>(s)->flags;
    *o = VK_NULL_HANDLE; calls++;
    if ((f & VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) && !cached) return VK_PIPELINE_COMPILE_REQUIRED;
    if (failMask >> (calls & 31) & 1) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *o = VkPipeline(nextHandle++); return VK_SUCCESS; }
  VkResult vkCreateGraphicsPipelines(VkDevice, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo* i, const void*, VkPipeline* o) {
    add({ 52, uint64_t(c), n, uint64_t(i->sType), i->flags, i->stageCount, uint64_t(i->layout), uint64_t(i->renderPass), i->subpass, uint64_t(i->basePipelineHandle), uint64_t(int64_t(i->basePipelineIndex)) }); addChain(i->pNext);
    for (uint32_t s = 0; s < i->stageCount; s++) addStage(i->pStages[s]);
    add({ i->pVertexInputState != nullptr, i->pInputAssemblyState != nullptr, i->pColorBlendState != nullptr });
    if (auto* t = i->pTessellationState) add({ 53, uint64_t(t->sType), uint64_t(t->pNext), t->flags, t->patchControlPoints });
    if (auto* v = i->pViewportState) add({ 54, uint64_t(v->sType), uint64_t(v->pNext), v->flags, v->viewportCount, v->scissorCount, v->pViewports != nullptr, v->pScissors != nullptr });
    if (auto* r = i->pRasterizationState) { uint32_t lw, a, b, d; memcpy(&lw, &r->lineWidth, 4); memcpy(&a, &r->depthBiasConstantFactor, 4); memcpy(&b, &r->depthBiasClamp, 4); memcpy(&d, &r->depthBiasSlopeFactor, 4);
      add({ 55, uint64_t(r->sType), r->flags, r->depthClampEnable, r->rasterizerDiscardEnable, uint64_t(r->polygonMode), r->cullMode, uint64_t(r->frontFace), r->depthBiasEnable, lw, a, b, d }); addChain(r->pNext); }
    if (auto* m = i->pMultisampleState) { uint32_t f; memcpy(&f, &m->minSampleShading, 4); add({ 56, uint64_t(m->sType), uint64_t(m->pNext), m->flags, uint64_t(m->rasterizationSamples), m->sampleShadingEnable, f, m->pSampleMask ? *m->pSampleMask : ~0ull, m->alphaToCoverageEnable, m->alphaToOneEnable }); }
    if (auto* d = i->pDepthStencilState) add({ 57, uint64_t(d->sType), uint64_t(d->pNext), d->flags, d->depthTestEnable, d->depthWriteEnable, uint64_t(d->depthCompareOp), d->depthBoundsTestEnable, d->stencilTestEnable });
    if (auto* d = i->pDynamicState) { add({ 58, uint64_t(d->sType), uint64_t(d->pNext), d->flags, d->dynamicStateCount }); for (uint32_t s = 0; s < d->dynamicStateCount; s++) add({ uint64_t(d->pDynamicStates[s]) }); }
    return result(o, i->pNext); }
  VkResult vkCreateComputePipelines(VkDevice, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo* i, const void*, VkPipeline* o) {
    add({ 59, uint64_t(c), n, uint64_t(i->sType), i->flags, uint64_t(i->layout), uint64_t(i->basePipelineHandle), uint64_t(int64_t(i->basePipelineIndex)) }); addChain(i->pNext); addStage(i->stage); return result(o, i->pNext); }
  void vkDestroyPipeline(VkDevice, VkPipeline p, const void*) { add({ 60, uint64_t(p) }); }
  void vkGetShaderModuleCreateInfoIdentifierEXT(VkDevice, const VkShaderModuleCreateInfo* i, VkShaderModuleIdentifierEXT* o) {
    add({ 61, uint64_t(i->sType), uint64_t(i->pNext), i->codeSize }); uint32_t h = 2166136261u; for (size_t n = 0; n < i->codeSize / 4; n++) h = (h ^ i->pCode[n]) * 16777619u;
    o->identifierSize = 4 + h % 29; for (uint32_t n = 0; n < o->identifierSize; n++) o->identifier[n] = uint8_t(h >> (n % 4 * 8)); }
};
