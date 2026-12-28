/// @file hud_renderer.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Draws the text of the HUD
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <hud/hud_font.hxx>
#include <hud/hud_renderer.hxx>
#include <hud/shaders/text_frag.hxx>
#include <hud/shaders/text_vert.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace hud {

namespace {

constexpr uint32t kLabelColor               = 0xF0C0DCU;

/// Two triangles
constexpr uint32t kVerticesPerGlyph         = 6U;
constexpr usize   kGlyphCount               = 256U;
constexpr usize   kPaddingWords             = 2U;

/// Memory that the host writes and the GPU reads directly
constexpr VkMemoryPropertyFlags kMappedVram = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
                                              | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                              | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

/// @brief A glyph, as the vertex shader reads it
struct GlyphGpuData {
    int16t x       = 0;
    int16t y       = 0;
    int16t w       = 0;
    int16t h       = 0;
    int16t originX = 0;
    int16t originY = 0;
};

/// @brief The font, as the vertex shader reads it
struct FontGpuData {
    float                               size      = 0.0F;
    float                               advance   = 0.0F;
    dakt::array<uint32t, kPaddingWords> padding   = {};
    /// Indexed by character
    dakt::array<GlyphGpuData, kGlyphCount> glyphs = {};
};

/// @returns The built-in font. Characters that it does not have are empty.
[[nodiscard]] auto makeFontData() noexcept -> FontGpuData {
  FontGpuData result;
  result.size    = static_cast<float>(kHudFont.size);
  result.advance = static_cast<float>(kHudFont.advance);

  for (const HudGlyph& glyph : kHudFont.glyphs) {
    result.glyphs[glyph.codePoint] = {
     .x       = static_cast<int16t>(glyph.x),
     .y       = static_cast<int16t>(glyph.y),
     .w       = static_cast<int16t>(glyph.w),
     .h       = static_cast<int16t>(glyph.h),
     .originX = static_cast<int16t>(glyph.originX),
     .originY = static_cast<int16t>(glyph.originY),
    };
  }

  return result;
}

} // namespace

auto makePremultipliedBlendState() noexcept -> VkPipelineColorBlendAttachmentState {
  return {
   .blendEnable         = VK_TRUE,
   .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
   .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
   .colorBlendOp        = VK_BLEND_OP_ADD,
   .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
   .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
   .alphaBlendOp        = VK_BLEND_OP_ADD,
   .colorWriteMask      = VK_COLOR_COMPONENT_R_BIT
                          | VK_COLOR_COMPONENT_G_BIT
                          | VK_COLOR_COMPONENT_B_BIT
                          | VK_COLOR_COMPONENT_A_BIT,
  };
}

auto makeTriangleStripState() noexcept -> VkPipelineInputAssemblyStateCreateInfo {
  auto result = vk::makeStruct<VkPipelineInputAssemblyStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
  result.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
  return result;
}

auto discardHudBuffer(SwvkDevice&                 device,
                      const Rc<SwvkCommandList>&  cmd,
                      Rc<SwvkBuffer>&             buffer,
                      const SwvkBufferCreateInfo& createInfo) -> bool {
  if (buffer == nullptr || buffer->info().size < createInfo.size) {
    buffer = device.createBuffer(createInfo, kMappedVram);
    return true;
  }

  Rc<SwvkResourceAllocation> storage = buffer->allocateStorage();

  if (storage == nullptr) [[unlikely]] {
    return false;
  }

  cmd->track(buffer->assignStorage(dakt::move(storage)));
  return true;
}

void writeHudBuffer(const SwvkBuffer&            buffer,
                    usize                        offset,
                    usize                        size,
                    dakt::span<const dakt::byte> data) {
  dakt::memcpy(buffer.mapPtr(offset), data.data(), data.size());
  dakt::memset(buffer.mapPtr(offset + data.size()), 0, size - data.size());
}

HudRenderer::HudRenderer(Rc<SwvkDevice> device)
    : m_device(dakt::move(device))
    , m_text_pipeline_layout(createPipelineLayout()) {
}

HudRenderer::~HudRenderer() {
  const auto& vkd = m_device->vkd();

  for (const auto& [key, pipeline] : m_text_pipelines) {
    vkd->vkDestroyPipeline(vkd->device(), pipeline, nullptr);
  }
}

void HudRenderer::beginFrame(const Rc<SwvkCommandList>& cmd,
                             const Rc<SwvkImageView>&   dstView,
                             const HudOptions&          options) {
  if (m_device->debugFlags().test(SwvkDebugFlag::kCapture)) [[unlikely]] {
    cmd->cmdBeginDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer, vk::makeLabel(kLabelColor, "HUD"));
  }

  if (m_font_texture_view == nullptr) {
    createFontResources();
    uploadFontResources(cmd);
  }

  const VkExtent3D Extent      = dstView->mipLevelExtent(0U);

  m_push_constants.surfaceSize = {.width = Extent.width, .height = Extent.height};
  m_push_constants.opacity     = options.opacity;
  m_push_constants.scale       = options.scale;
  m_push_constants.sampler     = m_font_sampler->getDescriptor().samplerIndex;

  const VkViewport Viewport    = {
   .x        = 0.0F,
   .y        = 0.0F,
   .width    = static_cast<float>(Extent.width),
   .height   = static_cast<float>(Extent.height),
   .minDepth = 0.0F,
   .maxDepth = 1.0F,
  };

  const VkRect2D Scissor = {.offset = {}, .extent = m_push_constants.surfaceSize};

  cmd->cmdSetViewport(dakt::span(&Viewport, 1U));
  cmd->cmdSetScissor(dakt::span(&Scissor, 1U));
}

void HudRenderer::endFrame(const Rc<SwvkCommandList>& cmd) {
  if (m_device->debugFlags().test(SwvkDebugFlag::kCapture)) [[unlikely]] {
    cmd->cmdEndDebugUtilsLabel(SwvkCmdBuffer::kExecBuffer);
  }
}

void HudRenderer::drawText(uint32t size, HudPos pos, uint32t color, dakt::string_view text) {
  if (text.empty()) {
    return;
  }

  m_text_draws.push_back({
   .textOffset = static_cast<uint32t>(m_text_data.size()),
   .textLength = static_cast<uint16t>(text.size()),
   .fontSize   = static_cast<uint16t>(size),
   .posX       = static_cast<int16t>(pos.x),
   .posY       = static_cast<int16t>(pos.y),
   .color      = color,
  });

  m_text_data += text;
}

void HudRenderer::drawValue(
  HudPos pos, uint32t color, dakt::string_view label, int32t valueOffset, dakt::string_view value) {
  drawText(kHudTextSize, pos, color, label);
  drawText(kHudTextSize, {.x = pos.x + valueOffset, .y = pos.y}, kHudWhite, value);
}

void HudRenderer::flushDraws(const Rc<SwvkCommandList>& cmd, const Rc<SwvkImageView>& dstView) {
  if (m_text_draws.empty()) {
    return;
  }

  const HudTextBufferLayout Layout = computeBufferLayout(m_text_data.size(), m_text_draws.size());

  if (uploadText(cmd, Layout)) [[likely]] {
    drawTextIndirect(cmd,
                     getPipelineKey(dstView),
                     m_text_buffer->getSliceInfo(Layout.drawArgsOffset, Layout.drawArgsSize),
                     m_text_buffer->getSliceInfo(Layout.drawInfoOffset, Layout.drawInfoSize),
                     m_text_buffer_view,
                     static_cast<uint32t>(m_text_draws.size()));

    cmd->track(m_text_buffer, SwvkAccess::kRead);
  }

  m_text_draws.clear();
  m_text_data.clear();
}

auto HudRenderer::uploadText(const Rc<SwvkCommandList>& cmd, const HudTextBufferLayout& layout)
  -> bool {
  SwvkBufferCreateInfo info;
  info.size      = layout.totalSize;
  info.usage     = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT
                   | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                   | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
  info.stages    = VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
  info.access    = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
  info.debugName = "HUD text buffer";

  if (!discardHudBuffer(*m_device, cmd, m_text_buffer, info)) [[unlikely]] {
    return false;
  }

  if (m_text_buffer_view == nullptr || m_text_buffer_view->buffer() != m_text_buffer.ptr()) {
    m_text_buffer_view = m_text_buffer->createView({
     .format = VK_FORMAT_R8_UINT,
     .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
     .offset = 0U,
     .size   = m_text_buffer->info().size,
    });
  }

  dakt::vector<VkDrawIndirectCommand> drawArgs;
  drawArgs.reserve(m_text_draws.size());

  for (const HudTextDrawInfo& draw : m_text_draws) {
    drawArgs.push_back({
     .vertexCount   = kVerticesPerGlyph * draw.textLength,
     .instanceCount = 1U,
     .firstVertex   = 0U,
     .firstInstance = 0U,
    });
  }

  writeHudBuffer(*m_text_buffer, 0U, layout.textSize, dakt::as_bytes(dakt::span(m_text_data)));
  writeHudBuffer(*m_text_buffer,
                 layout.drawInfoOffset,
                 layout.drawInfoSize,
                 dakt::as_bytes(dakt::span(m_text_draws)));
  writeHudBuffer(*m_text_buffer,
                 layout.drawArgsOffset,
                 layout.drawArgsSize,
                 dakt::as_bytes(dakt::span(drawArgs)));
  return true;
}

void HudRenderer::drawTextIndirect(const Rc<SwvkCommandList>&    cmd,
                                   const HudPipelineKey&         key,
                                   const SwvkResourceBufferInfo& drawArgs,
                                   const SwvkResourceBufferInfo& drawInfos,
                                   const Rc<SwvkBufferView>&     textView,
                                   uint32t                       drawCount) {
  cmd->cmdBindPipeline(
    SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, getPipeline(key));

  dakt::array<SwvkDescriptorWrite, 4U> descriptors;
  descriptors[0U].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  descriptors[0U].buffer         = m_font_buffer->getSliceInfo();

  descriptors[1U].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  descriptors[1U].buffer         = drawInfos;

  descriptors[2U].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
  descriptors[2U].descriptor     = textView->getDescriptor(false);

  descriptors[3U].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  descriptors[3U].descriptor     = m_font_texture_view->getDescriptor();

  cmd->bindResources(SwvkCmdBuffer::kExecBuffer,
                     m_text_pipeline_layout,
                     descriptors,
                     dakt::as_bytes(dakt::span(&m_push_constants, 1U)));

  cmd->cmdDrawIndirect(drawArgs.buffer, drawArgs.offset, drawCount, sizeof(VkDrawIndirectCommand));

  // The caller keeps its own buffers alive
  cmd->track(m_font_buffer, SwvkAccess::kRead);
  cmd->track(m_font_texture, SwvkAccess::kRead);
  cmd->track(m_font_sampler);
}

auto HudRenderer::getPipelineKey(const Rc<SwvkImageView>& dstView) noexcept -> HudPipelineKey {
  return {
   .format     = dstView->info().format,
   .colorSpace = dstView->image()->info().colorSpace,
  };
}

auto HudRenderer::getSpecConstants(const HudPipelineKey& key) noexcept -> HudSpecConstants {
  const bool bSrgb = lookupFormatInfo(key.format)->flags.test(SwvkFormatFlag::kColorSpaceSrgb);

  return {
   .dstSpace  = key.colorSpace,
   .dstIsSrgb = bSrgb ? VK_TRUE : VK_FALSE,
  };
}

auto HudRenderer::getSpecInfo(const HudSpecConstants& constants) noexcept -> VkSpecializationInfo {
  static constexpr auto kMap = dakt::to_array<VkSpecializationMapEntry>({
   {.constantID = 0U,
    .offset     = offsetof(HudSpecConstants,  dstSpace),
    .size       = sizeof(HudSpecConstants::dstSpace) },
   {.constantID = 1U,
    .offset     = offsetof(HudSpecConstants, dstIsSrgb),
    .size       = sizeof(HudSpecConstants::dstIsSrgb)},
  });

  return {
   .mapEntryCount = static_cast<uint32t>(kMap.size()),
   .pMapEntries   = kMap.data(),
   .dataSize      = sizeof(constants),
   .pData         = &constants,
  };
}

auto HudRenderer::computeBufferLayout(usize textSize, usize drawCount) noexcept
  -> HudTextBufferLayout {
  HudTextBufferLayout result;
  result.textSize       = align(textSize, kHudBufferAlignment);
  result.drawInfoOffset = result.textSize;
  result.drawInfoSize   = align(drawCount * sizeof(HudTextDrawInfo), kHudBufferAlignment);
  result.drawArgsOffset = result.drawInfoOffset + result.drawInfoSize;
  result.drawArgsSize   = align(drawCount * sizeof(VkDrawIndirectCommand), kHudBufferAlignment);
  result.totalSize = align(result.drawArgsOffset + result.drawArgsSize, kHudBufferSizeAlignment);
  return result;
}

void HudRenderer::createFontResources() {
  SwvkBufferCreateInfo bufferInfo;
  bufferInfo.size   = sizeof(FontGpuData);
  bufferInfo.usage  = VK_BUFFER_USAGE_TRANSFER_DST_BIT
                      | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                      | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  bufferInfo.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
  bufferInfo.access =
    VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
  bufferInfo.debugName = "HUD font metadata";

  m_font_buffer        = m_device->createBuffer(bufferInfo, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  SwvkImageCreateInfo imageInfo;
  imageInfo.type        = VK_IMAGE_TYPE_2D;
  imageInfo.format      = VK_FORMAT_R8_UNORM;
  imageInfo.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  imageInfo.extent      = {.width = kHudFont.width, .height = kHudFont.height, .depth = 1U};
  imageInfo.numLayers   = 1U;
  imageInfo.mipLevels   = 1U;
  imageInfo.usage =
    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  imageInfo.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  imageInfo.access =
    VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
  imageInfo.layout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  imageInfo.debugName = "HUD font texture";

  m_font_texture      = m_device->createImage(imageInfo, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  SwvkSamplerKey samplerInfo;
  samplerInfo.setFilter(VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST);
  samplerInfo.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  samplerInfo.setUsePixelCoordinates(true);

  m_font_sampler = m_device->createSampler(samplerInfo);

  // Last, since it tells that everything exists
  SwvkImageViewKey viewInfo;
  viewInfo.viewType   = VK_IMAGE_VIEW_TYPE_2D;
  viewInfo.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
  viewInfo.format     = imageInfo.format;
  viewInfo.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
  viewInfo.mipCount   = 1U;
  viewInfo.layerCount = 1U;

  m_font_texture_view = m_font_texture->createView(viewInfo);
}

void HudRenderer::uploadFontResources(const Rc<SwvkCommandList>& cmd) {
  const FontGpuData    FontData = makeFontData();

  SwvkBufferCreateInfo uploadInfo;
  uploadInfo.size             = sizeof(FontData) + kHudFont.texture.size();
  uploadInfo.usage            = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  uploadInfo.stages           = VK_PIPELINE_STAGE_TRANSFER_BIT;
  uploadInfo.access           = VK_ACCESS_TRANSFER_READ_BIT;

  const Rc<SwvkBuffer> Upload = m_device->createBuffer(
    uploadInfo, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

  dakt::memcpy(Upload->mapPtr(0U), &FontData, sizeof(FontData));
  dakt::memcpy(Upload->mapPtr(sizeof(FontData)), kHudFont.texture.data(), kHudFont.texture.size());

  const SwvkResourceBufferInfo UploadSlice = Upload->getSliceInfo();
  const SwvkResourceBufferInfo FontSlice   = m_font_buffer->getSliceInfo();
  const VkImageLayout CopyLayout = m_font_texture->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

  // The draws of the frame are in the regular command buffer, inside of a render pass
  auto imageBarrier =
    vk::makeStruct<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
  imageBarrier.dstStageMask        = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  imageBarrier.dstAccessMask       = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  imageBarrier.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
  imageBarrier.newLayout           = CopyLayout;
  imageBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  imageBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  imageBarrier.image               = m_font_texture->handle();
  imageBarrier.subresourceRange    = m_font_texture->getAvailableSubresources();

  auto depInfo = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  depInfo.imageMemoryBarrierCount = 1U;
  depInfo.pImageMemoryBarriers    = &imageBarrier;

  cmd->cmdPipelineBarrier(SwvkCmdBuffer::kInitBuffer, depInfo);

  auto bufferRegion      = vk::makeStruct<VkBufferCopy2>(VK_STRUCTURE_TYPE_BUFFER_COPY_2);
  bufferRegion.srcOffset = UploadSlice.offset;
  bufferRegion.dstOffset = FontSlice.offset;
  bufferRegion.size      = sizeof(FontData);

  auto bufferCopy        = vk::makeStruct<VkCopyBufferInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2);
  bufferCopy.srcBuffer   = UploadSlice.buffer;
  bufferCopy.dstBuffer   = FontSlice.buffer;
  bufferCopy.regionCount = 1U;
  bufferCopy.pRegions    = &bufferRegion;

  cmd->cmdCopyBuffer(SwvkCmdBuffer::kInitBuffer, bufferCopy);

  auto imageRegion = vk::makeStruct<VkBufferImageCopy2>(VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2);
  imageRegion.bufferOffset                = UploadSlice.offset + sizeof(FontData);
  imageRegion.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  imageRegion.imageSubresource.layerCount = 1U;
  imageRegion.imageExtent                 = m_font_texture->info().extent;

  auto imageCopy =
    vk::makeStruct<VkCopyBufferToImageInfo2>(VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2);
  imageCopy.srcBuffer      = UploadSlice.buffer;
  imageCopy.dstImage       = m_font_texture->handle();
  imageCopy.dstImageLayout = CopyLayout;
  imageCopy.regionCount    = 1U;
  imageCopy.pRegions       = &imageRegion;

  cmd->cmdCopyBufferToImage(SwvkCmdBuffer::kInitBuffer, imageCopy);

  auto memoryBarrier         = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  memoryBarrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  memoryBarrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  memoryBarrier.dstStageMask  = m_font_buffer->info().stages;
  memoryBarrier.dstAccessMask = m_font_buffer->info().access;

  imageBarrier.srcStageMask   = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  imageBarrier.srcAccessMask  = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  imageBarrier.dstStageMask   = m_font_texture->info().stages;
  imageBarrier.dstAccessMask  = m_font_texture->info().access;
  imageBarrier.oldLayout      = CopyLayout;
  imageBarrier.newLayout      = m_font_texture->info().layout;

  depInfo.memoryBarrierCount  = 1U;
  depInfo.pMemoryBarriers     = &memoryBarrier;

  cmd->cmdPipelineBarrier(SwvkCmdBuffer::kInitBuffer, depInfo);

  m_font_texture->trackLayout(m_font_texture->getAvailableSubresources(),
                              m_font_texture->info().layout);

  cmd->track(Upload, SwvkAccess::kRead);
  cmd->track(m_font_buffer, SwvkAccess::kWrite);
  cmd->track(m_font_texture, SwvkAccess::kWrite);
}

auto HudRenderer::createPipelineLayout() const -> const SwvkPipelineLayout* {
  static constexpr auto kBindings = dakt::to_array<SwvkDescriptorSetLayoutBinding>({
   {      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U,   VK_SHADER_STAGE_VERTEX_BIT},
   {      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U,   VK_SHADER_STAGE_VERTEX_BIT},
   {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1U,   VK_SHADER_STAGE_VERTEX_BIT},
   {       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_FRAGMENT_BIT},
  });

  return m_device->createBuiltInPipelineLayout(SwvkPipelineLayoutFlag::kUsesSamplerHeap,
                                               VK_SHADER_STAGE_VERTEX_BIT
                                                 | VK_SHADER_STAGE_FRAGMENT_BIT,
                                               sizeof(HudPushConstants),
                                               kBindings);
}

auto HudRenderer::createPipeline(const HudPipelineKey& key) const -> VkPipeline {
  const HudSpecConstants                    SpecConstants = getSpecConstants(key);
  const VkSpecializationInfo                SpecInfo      = getSpecInfo(SpecConstants);
  const VkPipelineColorBlendAttachmentState Blend         = makePremultipliedBlendState();

  util::SwvkBuiltInGraphicsState            state;
  state.vs               = util::SwvkBuiltInShaderStage(shaders::kHudTextVert);
  state.fs               = util::SwvkBuiltInShaderStage(shaders::kHudTextFrag, &SpecInfo);
  state.colorFormats[0U] = key.format;
  state.cbAttachment     = &Blend;

  return m_device->createBuiltInGraphicsPipeline(m_text_pipeline_layout, state);
}

auto HudRenderer::getPipeline(const HudPipelineKey& key) -> VkPipeline {
  if (const auto Entry = m_text_pipelines.find(key); Entry != m_text_pipelines.end()) {
    return Entry->second;
  }

  return m_text_pipelines.try_emplace(key, createPipeline(key)).first->second;
}

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK
