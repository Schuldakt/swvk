/// @file hud_memory_details.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Picture of all memory chunks and their free space
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <hud/hud_item.hxx>
#include <hud/hud_memory_details.hxx>
#include <hud/hud_renderer.hxx>
#include <hud/shaders/chunk_background_frag.hxx>
#include <hud/shaders/chunk_background_vert.hxx>
#include <hud/shaders/chunk_visualize_frag.hxx>
#include <hud/shaders/chunk_visualize_vert.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/presenter.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace hud {

namespace {

constexpr uint32t kFontSize       = 14U;

/// Position of the bottom left corner of the item, relative to the opposite edges
constexpr HudPos kOrigin          = {.x = -564, .y = -20};
constexpr int32t kRightMargin     = 8;
/// Distance between a headline and what is above it
constexpr int32t kHeadlineGap     = 24;

constexpr int32t kChunkHeight     = 24;
constexpr int32t kChunkGap        = 6;
constexpr int32t kRowHeight       = 34;
/// Distance between the headline and the first row
constexpr int32t kRowOffset       = 8;

/// Number of pages that share a pixel
constexpr uint32t  kPagesPerPixel = 16U;
constexpr int32t   kChunkBorder   = 2;

constexpr uint16t  kActiveBit     = 0x8000U;

constexpr uint64t  kPercent       = 100U;
constexpr uint32t  kKibShift      = 10U;
constexpr uint32t  kMibShift      = 20U;

[[nodiscard]] auto getChunkWidth(const SwvkMemoryChunkStats& chunk) noexcept -> int32t {
  return static_cast<int32t>((chunk.pageCount + kPagesPerPixel - 1U) / kPagesPerPixel)
         + kChunkBorder;
}

/// @returns The chunks that belong to a memory type
[[nodiscard]] auto getChunks(const SwvkMemoryAllocationStats& stats,
                             const SwvkMemoryTypeStats&       type) noexcept
  -> dakt::span<const SwvkMemoryChunkStats> {
  return dakt::span(stats.chunks).subspan(type.chunkIndex, type.chunkCount);
}

} // namespace

HudMemoryDetailsItem::HudMemoryDetailsItem(Rc<SwvkDevice> device)
    : m_device(dakt::move(device))
    , m_pipeline_layout(createPipelineLayout()) {
}

HudMemoryDetailsItem::~HudMemoryDetailsItem() {
  const auto& vkd = m_device->vkd();

  for (const auto& [key, pipelines] : m_pipelines) {
    vkd->vkDestroyPipeline(vkd->device(), pipelines.background, nullptr);
    vkd->vkDestroyPipeline(vkd->device(), pipelines.visualize, nullptr);
  }
}

void HudMemoryDetailsItem::update(Presenter& /*presenter*/, HighResolutionClock::time_point time) {
  if (dakt::chrono::duration_cast<dakt::chrono::microseconds>(time - m_last_update)
      >= kHudUpdateInterval) {
    m_cache_stats         = m_device->getMemoryAllocationStats(m_stats);
    m_display_cache_stats = m_display_cache_stats || m_cache_stats.requestCount != 0U;

    m_last_update         = time;
  }
}

auto HudMemoryDetailsItem::render(const Rc<SwvkCommandList>& cmd,
                                  const HudPipelineKey&      key,
                                  HudRenderer&               renderer,
                                  HudPos                     position) -> HudPos {
  // Goes from the bottom to the top
  HudPos pos = kOrigin;

  if (m_display_cache_stats) {
    const uint64t HitCount = m_cache_stats.requestCount - m_cache_stats.missCount;
    const uint64t HitRate  = (kPercent * HitCount) / dakt::max(m_cache_stats.requestCount, 1U);

    renderer.drawText(
      kFontSize,
      pos,
      kHudWhite,
      dakt::format("Cache: {} kB ({}% hit)", m_cache_stats.size >> kKibShift, HitRate));

    pos.y -= kHeadlineGap;
  }

  for (usize i = m_stats.memoryTypes.size(); i != 0U; i--) {
    const SwvkMemoryTypeStats& type = m_stats.memoryTypes[i - 1U];

    if (type.chunkCount == 0U) {
      continue;
    }

    const auto        Chunks  = getChunks(m_stats, type);
    const ChunkLayout Layout  = arrangeChunks(Chunks, pos.x);

    pos.y                    -= Layout.height;

    for (usize j = 0U; j < Chunks.size(); j++) {
      drawChunk(
        {.x = pos.x + Layout.positions[j].x, .y = pos.y + kRowOffset + Layout.positions[j].y},
        getChunkColor(type.properties.propertyFlags, Chunks[j].mapped),
        Chunks[j]);
    }

    renderer.drawText(kFontSize, pos, kHudWhite, formatHeadline(i - 1U, type, Chunks));
    pos.y -= kHeadlineGap;
  }

  flushDraws(cmd, key, renderer);
  return position;
}

auto HudMemoryDetailsItem::arrangeChunks(dakt::span<const SwvkMemoryChunkStats> chunks, int32t x)
  -> ChunkLayout {
  ChunkLayout result;
  result.positions.reserve(chunks.size());

  HudPos pos;

  for (usize i = 0U; i < chunks.size(); i++) {
    const int32t Width     = getChunkWidth(chunks[i]);
    const bool   bSeparate = i != 0U && chunks[i - 1U].mapped != chunks[i].mapped;

    if (x + pos.x + Width > -kRightMargin || bSeparate) {
      pos.x  = 0;
      pos.y += kRowHeight;
    }

    result.positions.push_back(pos);
    pos.x += Width + kChunkGap;
  }

  result.height = chunks.empty() ? 0 : pos.y + kRowHeight;
  return result;
}

auto HudMemoryDetailsItem::getChunkColor(VkMemoryPropertyFlags properties, bool mapped) noexcept
  -> uint32t {
  constexpr uint32t kBlue   = 0xFF804020U;
  constexpr uint32t kGreen  = 0xFF208020U;
  constexpr uint32t kRed    = 0xFF202080U;
  constexpr uint32t kYellow = 0xFF208080U;
  constexpr uint32t kGrey   = 0xFF201C18U;

  if ((properties & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0U && !mapped) {
    // Fallback allocation
    return kGrey;
  }

  if ((properties & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0U) {
    return kGreen;
  }

  if ((properties & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0U) {
    // Uncached memory
    return kRed;
  }

  // Host-visible or default VRAM
  return mapped ? kYellow : kBlue;
}

auto HudMemoryDetailsItem::formatHeadline(usize                                  typeIndex,
                                          const SwvkMemoryTypeStats&             type,
                                          dakt::span<const SwvkMemoryChunkStats> chunks)
  -> dakt::string {
  VkDeviceSize allocated = 0U;
  VkDeviceSize used      = 0U;

  for (const SwvkMemoryChunkStats& chunk : chunks) {
    allocated += chunk.capacity;
    used      += chunk.used;
  }

  const bool bMib = (used >> kMibShift) != 0U;

  return dakt::format("Mem type {} [{}]: {} chunk{} ({} MB, {} {} used)",
                      typeIndex,
                      type.properties.heapIndex,
                      type.chunkCount,
                      type.chunkCount != 1U ? "s" : "",
                      allocated >> kMibShift,
                      used >> (bMib ? kMibShift : kKibShift),
                      bMib ? "MB" : "kB");
}

void HudMemoryDetailsItem::drawChunk(HudPos pos, uint32t color, const SwvkMemoryChunkStats& chunk) {
  const uint32t PageCount = chunk.pageCount | (chunk.active ? kActiveBit : 0U);

  m_draw_infos.push_back({
   .x                     = static_cast<int16t>(pos.x),
   .y                     = static_cast<int16t>(pos.y),
   .w                     = static_cast<int16t>(getChunkWidth(chunk)),
   .h                     = static_cast<int16t>(kChunkHeight),
   .pageMask              = static_cast<uint16t>(chunk.pageMaskOffset),
   .pageCountAndActiveBit = static_cast<uint16t>(PageCount),
   .color                 = color,
  });
}

void HudMemoryDetailsItem::flushDraws(const Rc<SwvkCommandList>& cmd,
                                      const HudPipelineKey&      key,
                                      const HudRenderer&         renderer) {
  if (m_draw_infos.empty()) {
    return;
  }

  const auto InstanceCount = static_cast<uint32t>(m_draw_infos.size());
  DataSlices slices;

  if (updateDataBuffer(cmd, slices)) [[likely]] {
    const PipelinePair&                  pipelines = getPipelines(key);

    dakt::array<SwvkDescriptorWrite, 2U> descriptors;
    descriptors[0U].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    descriptors[0U].buffer         = slices.drawInfos;

    descriptors[1U].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    descriptors[1U].buffer         = slices.pageMasks;

    cmd->bindResources(SwvkCmdBuffer::kExecBuffer,
                       m_pipeline_layout,
                       descriptors,
                       dakt::as_bytes(dakt::span(&renderer.getPushConstants(), 1U)));

    // Draw background first, then the actual usage info. The pipeline layout is the same for both
    // pipelines, so don't rebind resources.
    for (const VkPipeline Pipeline : {pipelines.background, pipelines.visualize}) {
      cmd->cmdBindPipeline(SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Pipeline);
      cmd->cmdDraw(4U, InstanceCount, 0U, 0U);
    }

    cmd->track(m_data_buffer, SwvkAccess::kRead);
  }

  m_draw_infos.clear();
}

auto HudMemoryDetailsItem::updateDataBuffer(const Rc<SwvkCommandList>& cmd, DataSlices& slices)
  -> bool {
  const auto           DrawInfos    = dakt::as_bytes(dakt::span(m_draw_infos));
  const auto           PageMasks    = dakt::as_bytes(dakt::span(m_stats.pageMasks));

  const usize          DrawInfoSize = align(DrawInfos.size(), kHudBufferAlignment);
  const usize          PageMaskSize = align(PageMasks.size(), kHudBufferAlignment);

  SwvkBufferCreateInfo info;
  info.size      = align(DrawInfoSize + PageMaskSize, kHudBufferSizeAlignment);
  info.usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  info.stages    = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access    = VK_ACCESS_SHADER_READ_BIT;
  info.debugName = "HUD memory data";

  if (!discardHudBuffer(*m_device, cmd, m_data_buffer, info)) [[unlikely]] {
    return false;
  }

  writeHudBuffer(*m_data_buffer, 0U, DrawInfoSize, DrawInfos);
  writeHudBuffer(*m_data_buffer, DrawInfoSize, PageMaskSize, PageMasks);

  slices.drawInfos = m_data_buffer->getSliceInfo(0U, DrawInfoSize);
  slices.pageMasks = m_data_buffer->getSliceInfo(DrawInfoSize, PageMaskSize);
  return true;
}

auto HudMemoryDetailsItem::createPipelineLayout() const -> const SwvkPipelineLayout* {
  static constexpr auto kBindings = dakt::to_array<SwvkDescriptorSetLayoutBinding>({
   {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U,   VK_SHADER_STAGE_VERTEX_BIT},
   {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, VK_SHADER_STAGE_FRAGMENT_BIT},
  });

  return m_device->createBuiltInPipelineLayout({},
                                               VK_SHADER_STAGE_VERTEX_BIT
                                                 | VK_SHADER_STAGE_FRAGMENT_BIT,
                                               sizeof(HudPushConstants),
                                               kBindings);
}

auto HudMemoryDetailsItem::getPipelines(const HudPipelineKey& key) -> const PipelinePair& {
  PipelinePair& pipelines = m_pipelines[key];

  if (pipelines.visualize != VK_NULL_HANDLE) [[likely]] {
    return pipelines;
  }

  const HudSpecConstants                       SpecConstants = HudRenderer::getSpecConstants(key);
  const VkSpecializationInfo                   SpecInfo = HudRenderer::getSpecInfo(SpecConstants);
  const VkPipelineColorBlendAttachmentState    Blend    = makePremultipliedBlendState();
  const VkPipelineInputAssemblyStateCreateInfo InputAssembly = makeTriangleStripState();

  util::SwvkBuiltInGraphicsState               state;
  state.colorFormats[0U] = key.format;
  state.iaState          = &InputAssembly;
  state.cbAttachment     = &Blend;

  // Stored one by one, so that the first is not lost if the second cannot be created
  if (pipelines.background == VK_NULL_HANDLE) {
    state.vs = util::SwvkBuiltInShaderStage(shaders::kHudChunkBackgroundVert);
    state.fs = util::SwvkBuiltInShaderStage(shaders::kHudChunkBackgroundFrag, &SpecInfo);
    pipelines.background = m_device->createBuiltInGraphicsPipeline(m_pipeline_layout, state);
  }

  state.vs            = util::SwvkBuiltInShaderStage(shaders::kHudChunkVisualizeVert);
  state.fs            = util::SwvkBuiltInShaderStage(shaders::kHudChunkVisualizeFrag, &SpecInfo);
  pipelines.visualize = m_device->createBuiltInGraphicsPipeline(m_pipeline_layout, state);
  return pipelines;
}

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK
