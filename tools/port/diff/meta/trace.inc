// Writes what the stub device is given to the trace, field by field. Expects the Vulkan headers.
#pragma once
#include <cstring>
#include "common.inc"
inline VkPipeline traceHandle() { static uint64_t next = 0u; return reinterpret_cast<VkPipeline>(++next); }
inline void traceStage(const uint32_t* code, size_t bytes, const VkSpecializationInfo* spec) {
  g_result->put(code != nullptr); g_result->put(bytes); if (code) g_result->modules.emplace_back(code, code + bytes / 4u);
  g_result->put(spec != nullptr); if (!spec) return;
  g_result->put(spec->mapEntryCount); for (uint32_t i = 0; i < spec->mapEntryCount; i++) { auto& e = spec->pMapEntries[i]; g_result->put(e.constantID); g_result->put(e.offset); g_result->put(e.size); }
  g_result->put(spec->dataSize); for (size_t i = 0; i < spec->dataSize; i++) g_result->put(static_cast<const uint8_t*>(spec->pData)[i]);
}
inline void traceStencil(const VkStencilOpState& s) { for (uint32_t v : { uint32_t(s.failOp), uint32_t(s.passOp), uint32_t(s.depthFailOp), uint32_t(s.compareOp), s.compareMask, s.writeMask, s.reference }) g_result->put(v); }
inline void traceDepthStencil(const VkPipelineDepthStencilStateCreateInfo* s) {
  g_result->put(s != nullptr); if (!s) return;
  float a = s->minDepthBounds, b = s->maxDepthBounds; uint32_t x, y; std::memcpy(&x, &a, 4); std::memcpy(&y, &b, 4);
  for (uint32_t v : { uint32_t(s->sType), uint32_t(s->pNext != nullptr), s->flags, s->depthTestEnable, s->depthWriteEnable, uint32_t(s->depthCompareOp), s->depthBoundsTestEnable, s->stencilTestEnable, x, y }) g_result->put(v);
  traceStencil(s->front); traceStencil(s->back);
}
inline void traceBlend(const VkPipelineColorBlendAttachmentState* s, uint32_t count) {
  g_result->put(s != nullptr); if (!s) return;
  for (uint32_t i = 0; i < count; i++) for (uint32_t v : { s[i].blendEnable, uint32_t(s[i].srcColorBlendFactor), uint32_t(s[i].dstColorBlendFactor), uint32_t(s[i].colorBlendOp), uint32_t(s[i].srcAlphaBlendFactor), uint32_t(s[i].dstAlphaBlendFactor), uint32_t(s[i].alphaBlendOp), s[i].colorWriteMask }) g_result->put(v);
}
inline void traceExtent(VkExtent3D e) { g_result->put(e.width); g_result->put(e.height); g_result->put(e.depth); }
inline VkExtent3D mipExtent(VkExtent3D e, uint32_t l) { auto f = [l](uint32_t v) { v >>= l; return v ? v : 1u; }; return { f(e.width), f(e.height), f(e.depth) }; }
