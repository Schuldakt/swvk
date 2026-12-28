/// @file hud_frame_time.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Graph of the time between frames on the GPU
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <span>
#include <utility>

#include <hud/hud_frame_time.hxx>
#include <hud/hud_renderer.hxx>
#include <hud/shaders/graph_frag.hxx>
#include <hud/shaders/graph_vert.hxx>
#include <hud/shaders/time_eval_comp.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace hud {

namespace {

constexpr uint32t kLabelColor  = 0xF0C0DCU;
constexpr uint32t kTextColor   = 0xFF4040FFU;
constexpr uint32t kFontSize    = 12U;

/// The lowest and the highest frame time
constexpr uint32t kTextDraws   = 2U;
constexpr usize   kTextSize    = 256U;

constexpr HudPos  kMinPos      = {.x = 12, .y = -128};
constexpr HudPos  kMaxPos      = {.x = 162, .y = -128};
/// Distance between the labels and the numbers
constexpr int32t kNumberOffset = 48;

constexpr HudPos kGraphPos     = {.x = 8, .y = -120};
constexpr int32t kGraphHeight  = 80;

/// @brief What the shaders keep between frames
struct FrameTimeData {
    dakt::array<uint64t, 2U>                              timestamps = {};
    dakt::array<float, HudFrameTimeItem::kDataPointCount> intervals  = {};
    float                                                 avgMs      = 0.0F;
    float                                                 minMs      = 0.0F;
    float                                                 maxMs      = 0.0F;
};

/// @brief Arguments of the compute shader
struct ComputePushConstants {
    float   msPerTick   = 0.0F;
    uint32t dataPoint   = 0U;
    int16t  textPosMinX = 0;
    int16t  textPosMinY = 0;
    int16t  textPosMaxX = 0;
    int16t  textPosMaxY = 0;
};

/// @brief Arguments of the shaders that draw the graph
struct RenderPushConstants {
    HudPushConstants hud;
    int16t           x          = 0;
    int16t           y          = 0;
    int16t           w          = 0;
    int16t           h          = 0;
    uint32t          frameIndex = 0U;
};

static_assert(sizeof(ComputePushConstants) == 4U * sizeof(uint32t));
static_assert(sizeof(RenderPushConstants) == sizeof(HudPushConstants) + (3U * sizeof(uint32t)));

/// @brief Records a barrier for all memory
void recordBarrier(const Rc<SwvkCommandList>& cmd,
                   VkPipelineStageFlags2      srcStages,
                   VkAccessFlags2             srcAccess,
                   VkPipelineStageFlags2      dstStages,
                   VkAccessFlags2             dstAccess) {
  auto barrier               = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  barrier.srcStageMask       = srcStages;
  barrier.srcAccessMask      = srcAccess;
  barrier.dstStageMask       = dstStages;
  barrier.dstAccessMask      = dstAccess;

  auto depInfo               = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  depInfo.memoryBarrierCount = 1U;
  depInfo.pMemoryBarriers    = &barrier;

  cmd->cmdPipelineBarrier(SwvkCmdBuffer::kInitBuffer, depInfo);
}

} // namespace

HudFrameTimeItem::HudFrameTimeItem(Rc<SwvkDevice> device)
    : m_device(dakt::move(device))
    , m_compute_layout(createComputeLayout())
    , m_graphics_layout(createGraphicsLayout())
    , m_compute_pipeline(m_device->createBuiltInComputePipeline(
        m_compute_layout, util::SwvkBuiltInShaderStage(shaders::kHudTimeEvalComp))) {
}

HudFrameTimeItem::~HudFrameTimeItem() {
  const auto& vkd = m_device->vkd();

  for (const auto& [key, pipeline] : m_graphics_pipelines) {
    vkd->vkDestroyPipeline(vkd->device(), pipeline, nullptr);
  }

  vkd->vkDestroyPipeline(vkd->device(), m_compute_pipeline, nullptr);
}

auto HudFrameTimeItem::render(const Rc<SwvkCommandList>& cmd,
                              const HudPipelineKey&      key,
                              HudRenderer&               renderer,
                              HudPos                     position) -> HudPos {
  if (m_query == nullptr) {
    m_query = m_device->createRawQuery(VK_QUERY_TYPE_TIMESTAMP);

    if (m_query == nullptr) [[unlikely]] {
      return position;
    }
  }

  if (m_gpu_buffer == nullptr) {
    createResources(cmd);
  }

  const uint32t DataPoint = m_next_data_point;
  m_next_data_point       = (m_next_data_point + 1U) % kDataPointCount;

  processFrameTimes(cmd, DataPoint, kMinPos, kMaxPos);

  // Display the min/max numbers. The shader has written the draws for them.
  renderer.drawText(kFontSize, kMinPos, kTextColor, "min:");
  renderer.drawText(kFontSize, kMaxPos, kTextColor, "max:");

  const BufferLayout Layout = computeBufferLayout();
  renderer.drawTextIndirect(
    cmd,
    key,
    m_gpu_buffer->getSliceInfo(Layout.drawParamOffset, Layout.drawParamSize),
    m_gpu_buffer->getSliceInfo(Layout.drawInfoOffset, Layout.drawInfoSize),
    m_text_read_view,
    kTextDraws);

  drawFrameTimeGraph(cmd, key, renderer, DataPoint);

  cmd->track(m_gpu_buffer, SwvkAccess::kWrite);
  cmd->track(m_query);
  return position;
}

auto HudFrameTimeItem::computeBufferLayout() noexcept -> BufferLayout {
  BufferLayout result;
  result.timestampSize   = align(sizeof(FrameTimeData), kHudBufferAlignment);
  result.drawInfoOffset  = result.timestampSize;
  result.drawInfoSize    = align(sizeof(HudTextDrawInfo) * kTextDraws, kHudBufferAlignment);
  result.drawParamOffset = result.drawInfoOffset + result.drawInfoSize;
  result.drawParamSize   = align(sizeof(VkDrawIndirectCommand) * kTextDraws, kHudBufferAlignment);
  result.textOffset      = result.drawParamOffset + result.drawParamSize;
  result.textSize        = kTextSize;
  result.totalSize       = result.textOffset + result.textSize;
  return result;
}

void HudFrameTimeItem::createResources(const Rc<SwvkCommandList>& cmd) {
  const BufferLayout   Layout = computeBufferLayout();

  SwvkBufferCreateInfo info;
  info.size      = Layout.totalSize;
  info.usage     = VK_BUFFER_USAGE_TRANSFER_DST_BIT
                   | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                   | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT
                   | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                   | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT
                   | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
  info.stages    = VK_PIPELINE_STAGE_TRANSFER_BIT
                   | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT
                   | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                   | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                   | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  info.access    = VK_ACCESS_TRANSFER_READ_BIT
                   | VK_ACCESS_TRANSFER_WRITE_BIT
                   | VK_ACCESS_INDIRECT_COMMAND_READ_BIT
                   | VK_ACCESS_SHADER_READ_BIT
                   | VK_ACCESS_SHADER_WRITE_BIT;
  info.debugName = "HUD frame time data";

  m_gpu_buffer   = m_device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

  SwvkBufferViewKey viewInfo;
  viewInfo.format                    = VK_FORMAT_R8_UINT;
  viewInfo.usage                     = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
  viewInfo.offset                    = Layout.textOffset;
  viewInfo.size                      = Layout.textSize;
  m_text_write_view                  = m_gpu_buffer->createView(viewInfo);

  viewInfo.usage                     = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
  m_text_read_view                   = m_gpu_buffer->createView(viewInfo);

  // Zero-init buffer so we don't display random garbage at the start
  const SwvkResourceBufferInfo Slice = m_gpu_buffer->getSliceInfo();
  cmd->cmdFillBuffer(SwvkCmdBuffer::kInitBuffer, Slice.buffer, Slice.offset, Slice.size, 0U);

  recordBarrier(cmd,
                VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT,
                info.stages,
                info.access);
}

void HudFrameTimeItem::writeTimestamp(const Rc<SwvkCommandList>& cmd, uint32t dataPoint) {
  const SwvkResourceBufferInfo Slice = m_gpu_buffer->getSliceInfo();
  const auto [Pool, Index]           = m_query->getQuery();

  cmd->cmdResetQueryPool(SwvkCmdBuffer::kInitBuffer, Pool, Index, 1U);
  cmd->cmdWriteTimestamp(
    SwvkCmdBuffer::kInitBuffer, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, Pool, Index);
  cmd->cmdCopyQueryPoolResults(SwvkCmdBuffer::kInitBuffer,
                               Pool,
                               Index,
                               1U,
                               Slice.buffer,
                               Slice.offset + ((dataPoint & 1U) * sizeof(uint64t)),
                               sizeof(uint64t),
                               VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);

  recordBarrier(cmd,
                VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
}

void HudFrameTimeItem::processFrameTimes(const Rc<SwvkCommandList>& cmd,
                                         uint32t                    dataPoint,
                                         HudPos                     minPos,
                                         HudPos                     maxPos) {
  constexpr float    kNsPerMs = 1'000'000.0F;

  const bool         bLabel   = m_device->debugFlags().test(SwvkDebugFlag::kCapture);
  const BufferLayout Layout   = computeBufferLayout();

  // Everything here has to happen before the render pass
  if (bLabel) [[unlikely]] {
    cmd->cmdBeginDebugUtilsLabel(SwvkCmdBuffer::kInitBuffer,
                                 vk::makeLabel(kLabelColor, "HUD frame time processing"));
  }

  writeTimestamp(cmd, dataPoint);

  dakt::array<SwvkDescriptorWrite, 4U> descriptors;
  descriptors[0U].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  descriptors[0U].buffer         = m_gpu_buffer->getSliceInfo(0U, Layout.timestampSize);

  descriptors[1U].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  descriptors[1U].buffer = m_gpu_buffer->getSliceInfo(Layout.drawParamOffset, Layout.drawParamSize);

  descriptors[2U].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  descriptors[2U].buffer = m_gpu_buffer->getSliceInfo(Layout.drawInfoOffset, Layout.drawInfoSize);

  descriptors[3U].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
  descriptors[3U].descriptor      = m_text_write_view->getDescriptor(false);

  const ComputePushConstants Args = {
   .msPerTick   = m_device->properties().core.properties.limits.timestampPeriod / kNsPerMs,
   .dataPoint   = dataPoint,
   .textPosMinX = static_cast<int16t>(minPos.x + kNumberOffset),
   .textPosMinY = static_cast<int16t>(minPos.y),
   .textPosMaxX = static_cast<int16t>(maxPos.x + kNumberOffset),
   .textPosMaxY = static_cast<int16t>(maxPos.y),
  };

  cmd->cmdBindPipeline(
    SwvkCmdBuffer::kInitBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_compute_pipeline);
  cmd->bindResources(SwvkCmdBuffer::kInitBuffer,
                     m_compute_layout,
                     descriptors,
                     dakt::as_bytes(dakt::span(&Args, 1U)));
  cmd->cmdDispatch(SwvkCmdBuffer::kInitBuffer, 1U, 1U, 1U);

  recordBarrier(cmd,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_SHADER_WRITE_BIT,
                m_gpu_buffer->info().stages,
                m_gpu_buffer->info().access);

  if (bLabel) [[unlikely]] {
    cmd->cmdEndDebugUtilsLabel(SwvkCmdBuffer::kInitBuffer);
  }
}

void HudFrameTimeItem::drawFrameTimeGraph(const Rc<SwvkCommandList>& cmd,
                                          const HudPipelineKey&      key,
                                          const HudRenderer&         renderer,
                                          uint32t                    dataPoint) {
  SwvkDescriptorWrite descriptor;
  descriptor.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  descriptor.buffer         = m_gpu_buffer->getSliceInfo(0U, computeBufferLayout().timestampSize);

  const RenderPushConstants Args = {
   .hud        = renderer.getPushConstants(),
   .x          = static_cast<int16t>(kGraphPos.x),
   .y          = static_cast<int16t>(kGraphPos.y),
   .w          = static_cast<int16t>(kDataPointCount),
   .h          = static_cast<int16t>(kGraphHeight),
   .frameIndex = dataPoint,
  };

  cmd->cmdBindPipeline(
    SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, getPipeline(key));
  cmd->bindResources(SwvkCmdBuffer::kExecBuffer,
                     m_graphics_layout,
                     dakt::span(&descriptor, 1U),
                     dakt::as_bytes(dakt::span(&Args, 1U)));
  cmd->cmdDraw(4U, 1U, 0U, 0U);
}

auto HudFrameTimeItem::createComputeLayout() const -> const SwvkPipelineLayout* {
  static constexpr auto kBindings = dakt::to_array<SwvkDescriptorSetLayoutBinding>({
   {      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, VK_SHADER_STAGE_COMPUTE_BIT},
   {      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, VK_SHADER_STAGE_COMPUTE_BIT},
   {      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, VK_SHADER_STAGE_COMPUTE_BIT},
   {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1U, VK_SHADER_STAGE_COMPUTE_BIT},
  });

  return m_device->createBuiltInPipelineLayout(
    {}, VK_SHADER_STAGE_COMPUTE_BIT, sizeof(ComputePushConstants), kBindings);
}

auto HudFrameTimeItem::createGraphicsLayout() const -> const SwvkPipelineLayout* {
  static constexpr auto kBindings = dakt::to_array<SwvkDescriptorSetLayoutBinding>({
   {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1U, VK_SHADER_STAGE_FRAGMENT_BIT},
  });

  return m_device->createBuiltInPipelineLayout({},
                                               VK_SHADER_STAGE_VERTEX_BIT
                                                 | VK_SHADER_STAGE_FRAGMENT_BIT,
                                               sizeof(RenderPushConstants),
                                               kBindings);
}

auto HudFrameTimeItem::createPipeline(const HudPipelineKey& key) const -> VkPipeline {
  const HudSpecConstants                       SpecConstants = HudRenderer::getSpecConstants(key);
  const VkSpecializationInfo                   SpecInfo = HudRenderer::getSpecInfo(SpecConstants);
  const VkPipelineColorBlendAttachmentState    Blend    = makePremultipliedBlendState();
  const VkPipelineInputAssemblyStateCreateInfo InputAssembly = makeTriangleStripState();

  util::SwvkBuiltInGraphicsState               state;
  state.vs               = util::SwvkBuiltInShaderStage(shaders::kHudGraphVert);
  state.fs               = util::SwvkBuiltInShaderStage(shaders::kHudGraphFrag, &SpecInfo);
  state.colorFormats[0U] = key.format;
  state.iaState          = &InputAssembly;
  state.cbAttachment     = &Blend;

  return m_device->createBuiltInGraphicsPipeline(m_graphics_layout, state);
}

auto HudFrameTimeItem::getPipeline(const HudPipelineKey& key) -> VkPipeline {
  if (const auto Entry = m_graphics_pipelines.find(key); Entry != m_graphics_pipelines.end()) {
    return Entry->second;
  }

  return m_graphics_pipelines.try_emplace(key, createPipeline(key)).first->second;
}

} // namespace hud

DAKTLIB_END_NAMESPACE_SWVK
