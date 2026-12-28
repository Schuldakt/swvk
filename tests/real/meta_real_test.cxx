/// @file meta_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Clears, blits, copies, resolves and mip map generation on the machine's Vulkan driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/descriptor_pool.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/fence.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_blit.hxx>
#include <swtor-vk/meta_clear.hxx>
#include <swtor-vk/meta_copy.hxx>
#include <swtor-vk/meta_mipgen.hxx>
#include <swtor-vk/meta_resolve.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/sampler.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <swtor-vk/util.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace ir = dxbc_spv::ir;

using ir::BasicType;
using ir::Op;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;
using test::real::RealDevice;
using Cmd                                 = SwvkCmdBuffer;
using Shader                              = SwvkBuiltInShader;
using Color                               = dakt::array<float, 4U>;

constexpr VkMemoryPropertyFlags kVidmem   = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags kCached   = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                            | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                            | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

constexpr VkPipelineStageFlags2 kCompute  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
constexpr VkPipelineStageFlags2 kFragment = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
constexpr VkAccessFlags2        kRead     = VK_ACCESS_2_SHADER_READ_BIT;
constexpr VkAccessFlags2        kWrite    = VK_ACCESS_2_SHADER_WRITE_BIT;

constexpr VkShaderStageFlags kGraphics = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

constexpr VkImageAspectFlags kDepthAspect   = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr VkImageAspectFlags kStencilAspect = VK_IMAGE_ASPECT_STENCIL_BIT;
constexpr VkImageAspectFlags kDepthStencil  = kDepthAspect | kStencilAspect;

constexpr VkFormat           kColor         = VK_FORMAT_R8G8B8A8_UNORM;
constexpr uint32t            kWidth         = 32U;
constexpr uint32t            kHeight        = 16U;
constexpr uint32t            kStencilBits   = 0x100U;
constexpr float              kMaxByte       = 255.0F;

/// Tolerance for values that go through an 8-bit format once
constexpr float            kRounding        = 0.6F / kMaxByte;

template <typename T> auto structOf(VkStructureType type) -> T {
  return vk::makeStruct<T>(type);
}

template <typename T> auto bytesOf(const T& value) -> dakt::span<const dakt::byte> {
  return dakt::as_bytes(dakt::span(&value, 1U));
}

void require(VkResult status) {
  if (status != VK_SUCCESS) {
    throw SwvkError("A Vulkan call of the test failed");
  }
}

/// @brief A command list, and barriers around everything that is recorded
///
/// The source of each barrier is everything before it, but its destination is exactly what the
/// next operation does, so that synchronization validation finds accesses that are not announced.
class Recorder {

  public:
    explicit Recorder(const Rc<SwvkDevice>& device)
        : m_device(device)
        , m_list(device->createCommandList())
        , m_batch(*device, Cmd::kExecBuffer)
        , m_graphics(device->createFence({}))
        , m_transfer(device->createFence({})) {
      if (device->canUseDescriptorHeap() || device->canUseDescriptorBuffer()) {
        m_heap = makeRc<SwvkResourceDescriptorHeap>(device.ptr());
      } else {
        m_pool = makeRc<SwvkDescriptorPool>(device.ptr());
      }

      begin();
    }

    ~Recorder() {
      m_device->waitForIdle();
      destroyPipelines();
    }

    Recorder(const Recorder&)                                  = delete;
    Recorder(Recorder&&)                                       = delete;
    auto               operator=(const Recorder&) -> Recorder& = delete;
    auto               operator=(Recorder&&) -> Recorder&      = delete;

    [[nodiscard]] auto list() const noexcept -> SwvkCommandList& { return *m_list; }

    [[nodiscard]] auto device() const noexcept -> SwvkDevice& { return *m_device; }

    /// @brief Destroys a pipeline once the list is done
    void keep(VkPipeline pipeline) { m_pipelines.push_back(pipeline); }

    /// @brief Synchronizes the next operation with everything before
    void use(dakt::span<const SwvkResourceAccess> accesses) {
      for (const SwvkResourceAccess& access : accesses) {
        const auto Kind =
          (access.access & vk::kAccessWriteMask) != 0U ? SwvkAccess::kWrite : SwvkAccess::kRead;

        if (access.image != nullptr) {
          addImage(access);
          m_list->track(access.image, Kind);
        } else {
          auto barrier          = structOf<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
          barrier.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
          barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
          barrier.dstStageMask  = access.stages;
          barrier.dstAccessMask = access.access;
          m_batch.addMemoryBarrier(barrier);
          m_list->track(access.buffer, Kind);
        }
      }

      m_batch.flush(m_list);
    }

    /// @brief Submits the list, waits for it and begins the next one
    void run() {
      auto barrier          = structOf<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
      barrier.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
      barrier.dstStageMask  = VK_PIPELINE_STAGE_2_HOST_BIT;
      barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
      m_batch.addMemoryBarrier(barrier);
      m_batch.finalize(m_list);
      m_list->finalize();

      require(m_list->submit({.graphics = m_graphics->handle(), .transfer = m_transfer->handle()},
                             m_timelines));

      const dakt::array Semaphores = {m_graphics->handle(), m_transfer->handle()};
      const dakt::array Values     = {m_timelines.graphics, m_timelines.transfer};

      auto              info = structOf<VkSemaphoreWaitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
      info.semaphoreCount    = static_cast<uint32t>(Semaphores.size());
      info.pSemaphores       = Semaphores.data();
      info.pValues           = Values.data();

      const auto& vkd        = m_device->vkd();
      require(vkd->vkWaitSemaphores(vkd->device(), &info, dakt::numeric_limits<uint64t>::max()));

      m_list->notifyObjects();
      m_list->reset();
      destroyPipelines();
      begin();
    }

  private:
    Rc<SwvkDevice>                 m_device;
    Rc<SwvkCommandList>            m_list;
    SwvkBarrierBatch               m_batch;
    Rc<SwvkFence>                  m_graphics;
    Rc<SwvkFence>                  m_transfer;
    SwvkTimelineSemaphoreValues    m_timelines;
    Rc<SwvkResourceDescriptorHeap> m_heap;
    Rc<SwvkDescriptorPool>         m_pool;
    dakt::vector<VkPipeline>       m_pipelines;
    uint64t                        m_tracking_id = 0U;

    void                           begin() {
      m_tracking_id += 1U;
      m_list->init();
      m_list->setTrackingId(m_tracking_id);

      if (m_heap != nullptr) {
        m_list->setDescriptorHeap(m_heap);
      } else {
        m_list->setDescriptorPool(m_pool);
      }
    }

    void destroyPipelines() {
      const auto& vkd = m_device->vkd();

      for (VkPipeline Pipeline : dakt::exchange(m_pipelines, {})) {
        vkd->vkDestroyPipeline(vkd->device(), Pipeline, nullptr);
      }
    }

    void addImage(const SwvkResourceAccess& access) {
      // Depth and stencil share their layout
      VkImageSubresourceRange range = access.imageSubresources;
      range.aspectMask              = access.image->formatInfo()->aspectMask;

      auto barrier = structOf<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
      barrier.srcStageMask        = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      barrier.srcAccessMask       = VK_ACCESS_2_MEMORY_WRITE_BIT;
      barrier.dstStageMask        = access.stages;
      barrier.dstAccessMask       = access.access;
      barrier.oldLayout           = access.image->queryLayout(range);
      barrier.newLayout           = access.imageLayout;
      barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.image               = access.image->handle();
      barrier.subresourceRange    = range;

      // With maintenance9, the layers of a barrier for these images are slices
      if ((access.image->info().flags & VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT) != 0U) {
        barrier.subresourceRange.baseArrayLayer = 0U;
        barrier.subresourceRange.layerCount     = VK_REMAINING_ARRAY_LAYERS;
      }

      m_batch.addImageBarrier(barrier);

      access.image->trackLayout(range, access.imageLayout);
    }
};

auto createBuffer(SwvkDevice& device, VkDeviceSize size, VkBufferUsageFlags usage)
  -> Rc<SwvkBuffer> {
  SwvkBufferCreateInfo info;
  info.size      = size;
  info.usage     = usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  info.stages    = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  info.access    = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  info.debugName = "Meta buffer";
  return device.createBuffer(info, kCached);
}

template <typename T> auto contents(const SwvkBuffer& buffer) -> dakt::span<T> {
  return {static_cast<T*>(buffer.mapPtr(0U)), static_cast<usize>(buffer.info().size / sizeof(T))};
}

/// @brief What an image of this test may differ in
struct ImageDesc {
    VkFormat              format  = kColor;
    VkExtent3D            extent  = {.width = kWidth, .height = kHeight, .depth = 1U};
    uint32t               layers  = 1U;
    uint32t               mips    = 1U;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkImageType           type    = VK_IMAGE_TYPE_2D;
    /// In addition to being an attachment and sampled
    VkImageUsageFlags usage       = 0U;
};

auto aspectsOf(VkFormat format) -> VkImageAspectFlags {
  return lookupFormatInfo(format)->aspectMask;
}

auto isDepthFormat(VkFormat format) -> bool {
  return (aspectsOf(format) & kDepthStencil) != 0U;
}

auto attachmentUsage(VkFormat format) -> VkImageUsageFlagBits {
  return isDepthFormat(format) ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                               : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
}

auto createImage(SwvkDevice& device, const ImageDesc& desc) -> Rc<SwvkImage> {
  SwvkImageCreateInfo info;
  info.type        = desc.type;
  info.format      = desc.format;
  info.flags       = desc.type == VK_IMAGE_TYPE_3D ? VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT
                                                   : VkImageCreateFlags{0U};
  info.sampleCount = desc.samples;
  info.extent      = desc.extent;
  info.numLayers   = desc.layers;
  info.mipLevels   = desc.mips;
  info.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | attachmentUsage(desc.format) | desc.usage;
  info.stages      = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  info.access      = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  info.layout      = VK_IMAGE_LAYOUT_GENERAL;
  info.debugName   = "Meta image";
  return device.createImage(info, kVidmem);
}

/// @returns Number of layers that a render target view of one mip level has
auto targetLayers(const SwvkImage& image, uint32t mip = 0U) -> uint32t {
  return image.info().type == VK_IMAGE_TYPE_3D ? image.mipLevelExtent(mip).depth
                                               : image.info().numLayers;
}

/// @returns A view of all layers and aspects of a mip level
auto createView(SwvkImage&         image,
                VkImageUsageFlags  usage,
                uint32t            mip     = 0U,
                VkImageAspectFlags aspects = 0U) -> Rc<SwvkImageView> {
  constexpr VkImageUsageFlags kAttachment =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

  const bool       bVolume = image.info().type == VK_IMAGE_TYPE_3D;
  const bool       bTarget = (usage & kAttachment) != 0U;

  SwvkImageViewKey key;
  key.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  key.usage    = usage;
  key.format   = image.info().format;
  key.aspects  = aspects != 0U ? aspects : image.formatInfo()->aspectMask;
  key.mipIndex = static_cast<uint8t>(mip);
  key.mipCount = 1U;
  key.layerCount =
    static_cast<uint16t>(bTarget ? targetLayers(image, mip) : image.info().numLayers);

  if (bVolume && !bTarget) {
    key.viewType = VK_IMAGE_VIEW_TYPE_3D;
  }

  if (usage == VK_IMAGE_USAGE_STORAGE_BIT) {
    key.layout = VK_IMAGE_LAYOUT_GENERAL;
  }

  return image.createView(key);
}

auto createTarget(SwvkImage& image, uint32t mip = 0U) -> Rc<SwvkImageView> {
  return createView(image, attachmentUsage(image.info().format), mip);
}

auto descriptorOf(VkDescriptorType type, const SwvkDescriptor* descriptor) -> SwvkDescriptorWrite {
  SwvkDescriptorWrite write;
  write.descriptorType = type;
  write.descriptor     = descriptor;
  return write;
}

auto descriptorOf(const Rc<SwvkImageView>& view) -> SwvkDescriptorWrite {
  return descriptorOf(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                      view != nullptr ? view->getDescriptor() : nullptr);
}

/// @brief How an attachment is loaded
struct PassOptions {
    VkAttachmentLoadOp loadOp        = VK_ATTACHMENT_LOAD_OP_LOAD;
    VkAttachmentLoadOp stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    VkClearValue       clearValue    = {};
};

/// @brief Begins a render pass on a view of one image, and sets the viewport to the area
void beginPass(const Recorder&          recorder,
               const Rc<SwvkImageView>& view,
               const VkRect2D&          area,
               const PassOptions&       options = {}) {
  auto attachment =
    structOf<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
  attachment.imageView   = view->handle();
  attachment.imageLayout = view->getLayout();
  attachment.loadOp      = options.loadOp;
  attachment.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
  attachment.clearValue  = options.clearValue;

  auto stencil           = attachment;
  stencil.loadOp         = options.stencilLoadOp;

  auto info              = structOf<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
  info.renderArea        = area;
  info.layerCount        = view->info().layerCount;

  if ((view->info().aspects & kDepthStencil) == 0U) {
    info.colorAttachmentCount = 1U;
    info.pColorAttachments    = &attachment;
  }

  if ((view->info().aspects & kDepthAspect) != 0U) {
    info.pDepthAttachment = &attachment;
  }

  if ((view->info().aspects & kStencilAspect) != 0U) {
    info.pStencilAttachment = &stencil;
  }

  const VkViewport Viewport = {.x        = static_cast<float>(area.offset.x),
                               .y        = static_cast<float>(area.offset.y),
                               .width    = static_cast<float>(area.extent.width),
                               .height   = static_cast<float>(area.extent.height),
                               .minDepth = 0.0F,
                               .maxDepth = 1.0F};

  recorder.list().cmdBeginRendering(Cmd::kExecBuffer, info);
  recorder.list().cmdSetViewport(dakt::array{Viewport});
  recorder.list().cmdSetScissor(dakt::array{area});
}

/// @returns Access to an attachment
auto targetAccess(SwvkImageView& view) -> SwvkResourceAccess {
  if ((view.info().aspects & kDepthStencil) != 0U) {
    return {
     view,
     VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
     VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
     false};
  }

  return {view,
          VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
          false};
}

auto wholeArea(VkExtent3D extent) -> VkRect2D {
  return {
   .offset = {},
     .extent = {.width = extent.width, .height = extent.height}
  };
}

// The test pattern. Every sample of every image has its own value.

constexpr uint32t kStepX      = 13U;
constexpr uint32t kStepY      = 29U;
constexpr uint32t kStepLayer  = 71U;
constexpr uint32t kStepSample = 53U;
constexpr uint32t kCodeMask   = 0xFFU;

/// @returns Stencil value of a sample. Its depth is this divided by 255.
auto codeAt(uint32t x, uint32t y, uint32t layer = 0U, uint32t sample = 0U) -> uint32t {
  return ((x * kStepX) + (y * kStepY) + (layer * kStepLayer) + (sample * kStepSample)) & kCodeMask;
}

/// @returns Color of a sample
auto colorAt(uint32t x, uint32t y, uint32t layer = 0U, uint32t sample = 0U) -> Color {
  const float fCode = static_cast<float>(codeAt(x, y, layer, sample)) / kMaxByte;
  return {fCode, 1.0F - fCode, fCode, 1.0F};
}

/// @brief Shader arguments of the pattern
struct FillArgs {
    uint32t layer      = 0U;
    uint32t stencilBit = 0U;
};

/// @brief Creates a pipeline that draws the pattern
/// @param aspect The aspect to write. Stencil is written one bit at a time.
auto createFill(SwvkDevice&                device,
                const SwvkPipelineLayout*  layout,
                const SwvkImageCreateInfo& image,
                VkImageAspectFlagBits      aspect) -> VkPipeline {
  const Type      Uint(ScalarType::kU32);
  const Type      Float(ScalarType::kF32);
  const BasicType Scalar(ScalarType::kU32);

  ir::Builder     vsBuilder;
  Shader          vs(layout, "fill_vs");
  vs.buildFullscreenVertexShader(vsBuilder);
  Shader::exportBuiltIn(
    vsBuilder, ir::BuiltIn::kLayerIndex, Shader::declarePushData(vsBuilder, Scalar, 0U, "layer"));

  ir::Builder  builder;
  Shader       ps(layout, "fill_ps");
  const auto   Pixel = ps.buildPixelShader(builder);
  const SsaDef Layer = Shader::declarePushData(builder, Scalar, 0U, "layer");
  const SsaDef Bit   = Shader::declarePushData(builder, Scalar, sizeof(uint32t), "bit");
  const SsaDef Position =
    Shader::declareBuiltInInput(builder, BasicType(ScalarType::kF32, 4U), ir::BuiltIn::kPosition);

  SsaDef     code = builder.makeConstant(0U);
  const auto Add  = [&](SsaDef value, uint32t factor) -> void {
    const SsaDef Product = builder.add(Op::makeIMul(Uint, value, builder.makeConstant(factor)));
    code                 = builder.add(Op::makeIAdd(Uint, code, Product));
  };

  for (uint32t i = 0U; i < 2U; i++) {
    const SsaDef Coord = Shader::emitExtractVector(builder, Position, i, 1U);
    Add(builder.add(Op::makeConvertFtoI(Uint, Coord)), i == 0U ? kStepX : kStepY);
  }

  Add(Layer, kStepLayer);

  if (image.sampleCount != VK_SAMPLE_COUNT_1_BIT) {
    Add(Pixel.sampleId, kStepSample);
  }

  code                = builder.add(Op::makeIAnd(Uint, code, builder.makeConstant(kCodeMask)));

  const SsaDef Scaled = builder.add(Op::makeFDiv(
    Float, builder.add(Op::makeConvertItoF(Float, code)), builder.makeConstant(kMaxByte)));

  if (aspect == VK_IMAGE_ASPECT_STENCIL_BIT) {
    const SsaDef Masked = builder.add(Op::makeIAnd(Uint, code, Bit));
    const SsaDef Cond =
      builder.add(Op::makeIEq(Type(ScalarType::kBool), Masked, builder.makeConstant(0U)));
    const SsaDef Merge = Shader::emitConditionalBlock(builder, Cond);
    builder.add(Op::makeDemote());
    builder.setCursor(Merge);
  } else if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
    Shader::exportBuiltIn(builder, ir::BuiltIn::kDepth, Scaled);
  } else {
    const SsaDef One     = builder.makeConstant(1.0F);
    const SsaDef Inverse = builder.add(Op::makeFSub(Float, One, Scaled));
    Shader::exportOutput(builder,
                         0U,
                         builder.add(Op::makeCompositeConstruct(
                           Type(ScalarType::kF32, 4U), Scaled, Inverse, Scaled, One)),
                         "color");
  }

  constexpr dakt::array kDynamicStates = {VK_DYNAMIC_STATE_STENCIL_WRITE_MASK};

  const bool            bStencil       = aspect == VK_IMAGE_ASPECT_STENCIL_BIT;
  auto                  dsState        = structOf<VkPipelineDepthStencilStateCreateInfo>(
    VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
  dsState.depthTestEnable               = bStencil ? VK_FALSE : VK_TRUE;
  dsState.depthWriteEnable              = bStencil ? VK_FALSE : VK_TRUE;
  dsState.depthCompareOp                = VK_COMPARE_OP_ALWAYS;
  dsState.stencilTestEnable             = bStencil ? VK_TRUE : VK_FALSE;
  dsState.front                         = {.failOp      = VK_STENCIL_OP_REPLACE,
                                           .passOp      = VK_STENCIL_OP_REPLACE,
                                           .depthFailOp = VK_STENCIL_OP_REPLACE,
                                           .compareOp   = VK_COMPARE_OP_ALWAYS,
                                           .compareMask = 0U,
                                           .writeMask   = 0U,
                                           .reference   = kCodeMask};
  dsState.back                          = dsState.front;

  const dakt::vector<uint32t>    VsCode = vs.buildShader(vsBuilder);
  const dakt::vector<uint32t>    PsCode = ps.buildShader(builder);

  util::SwvkBuiltInGraphicsState state;
  state.vs          = util::SwvkBuiltInShaderStage(VsCode);
  state.fs          = util::SwvkBuiltInShaderStage(PsCode);
  state.sampleCount = image.sampleCount;

  if (isDepthFormat(image.format)) {
    state.depthFormat = image.format;
    state.dsState     = &dsState;
  } else {
    state.colorFormats[0U] = image.format;
  }

  if (bStencil) {
    state.dynamicStates = kDynamicStates;
  }

  return device.createBuiltInGraphicsPipeline(layout, state);
}

/// @brief Draws the pattern to a mip level of an image
void fill(Recorder& recorder, SwvkImage& image, uint32t mip = 0U) {
  SwvkDevice&               device  = recorder.device();
  SwvkCommandList&          list    = recorder.list();
  const VkImageAspectFlags  Aspects = image.formatInfo()->aspectMask;
  const SwvkPipelineLayout* pLayout =
    device.createBuiltInPipelineLayout({}, kGraphics, sizeof(FillArgs), {});
  const Rc<SwvkImageView> Target = createTarget(image, mip);

  recorder.use(dakt::array{targetAccess(*Target)});
  beginPass(recorder,
            Target,
            wholeArea(image.mipLevelExtent(mip)),
            {.loadOp        = VK_ATTACHMENT_LOAD_OP_CLEAR,
             .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
             .clearValue    = {}});

  for (const VkImageAspectFlagBits Aspect :
       {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT}) {
    if ((Aspects & Aspect) == 0U) {
      continue;
    }

    VkPipeline Pipeline = createFill(device, pLayout, image.info(), Aspect);
    recorder.keep(Pipeline);
    list.cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Pipeline);

    const uint32t End = Aspect == VK_IMAGE_ASPECT_STENCIL_BIT ? kStencilBits : 2U;

    for (uint32t layer = 0U; layer < Target->info().layerCount; layer++) {
      for (uint32t bit = 1U; bit < End; bit <<= 1U) {
        const FillArgs Args = {.layer = layer, .stencilBit = bit};
        list.bindResources(Cmd::kExecBuffer, pLayout, {}, bytesOf(Args));

        if (Aspect == VK_IMAGE_ASPECT_STENCIL_BIT) {
          list.cmdSetStencilWriteMask(VK_STENCIL_FACE_FRONT_AND_BACK, bit);
        }

        list.cmdDraw(3U, 1U, 0U, 0U);
      }
    }
  }

  list.cmdEndRendering(Cmd::kExecBuffer);
}

auto createFilled(Recorder& recorder, const ImageDesc& desc) -> Rc<SwvkImage> {
  Rc<SwvkImage> image = createImage(recorder.device(), desc);
  fill(recorder, *image);
  return image;
}

/// @brief All samples of one aspect of a mip level, which can be read once the list is done
class Pixels {

  public:
    Pixels(Rc<SwvkBuffer> buffer, VkExtent3D extent, uint32t samples, bool isUint)
        : m_buffer(dakt::move(buffer))
        , m_extent(extent)
        , m_samples(samples)
        , m_uint(isUint) {}

    /// @returns Width, height, and number of layers or slices
    [[nodiscard]] auto extent() const noexcept -> VkExtent3D { return m_extent; }

    [[nodiscard]] auto samples() const noexcept -> uint32t { return m_samples; }

    /// @returns The value of a sample. Integers are converted.
    [[nodiscard]] auto at(uint32t x, uint32t y, uint32t layer = 0U, uint32t sample = 0U) const
      -> Color {
      const usize Row   = (((usize{layer} * m_extent.height) + y) * m_extent.width) + x;
      const usize Index = (Row * m_samples) + sample;

      if (!m_uint) {
        return contents<Color>(*m_buffer)[Index];
      }

      Color result = {};
      dakt::ranges::transform(contents<dakt::array<uint32t, 4U>>(*m_buffer)[Index],
                              result.begin(),
                              [](uint32t value) -> float { return static_cast<float>(value); });
      return result;
    }

  private:
    Rc<SwvkBuffer> m_buffer;
    VkExtent3D     m_extent;
    uint32t        m_samples = 1U;
    bool           m_uint    = false;
};

/// @brief Shader arguments of @ref read
struct ReadArgs {
    VkExtent3D extent = {};
};

/// @brief Reads every sample of an image with a compute shader of the test
auto read(Recorder& recorder, SwvkImage& image, VkImageAspectFlagBits aspect, uint32t mip = 0U)
  -> Pixels {
  SwvkDevice&             device  = recorder.device();
  SwvkCommandList&        list    = recorder.list();
  const Rc<SwvkImageView> View    = createView(image, VK_IMAGE_USAGE_SAMPLED_BIT, mip, aspect);
  const VkFormat          Format  = image.info().format;
  const auto              Samples = static_cast<uint32t>(image.info().sampleCount);
  const auto              Sampled = Shader::determineSampledType(Format, aspect);
  const VkFormat          Texel =
    Sampled == ScalarType::kF32 ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R32G32B32A32_UINT;

  constexpr auto            kBindings = dakt::to_array<SwvkDescriptorSetLayoutBinding>({
   {       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT},
   {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1U, VK_SHADER_STAGE_COMPUTE_BIT},
  });
  const SwvkPipelineLayout* pLayout   = device.createBuiltInPipelineLayout(
    {}, VK_SHADER_STAGE_COMPUTE_BIT, sizeof(ReadArgs), kBindings);

  const Type   Uint(ScalarType::kU32);
  const Type   PixelType(Sampled, 4U);

  ir::Builder  builder;
  Shader       cs(pLayout, "read_cs");
  const auto   Compute = cs.buildComputeShader(builder, {.width = 1U, .height = 1U, .depth = 1U});
  const SsaDef Source  = Shader::declareImageSrv(
    builder, 0U, "image", View->type(), Format, aspect, image.info().sampleCount);
  const SsaDef Target = Shader::declareTexelBufferUav(builder, 1U, "target", Texel);
  const SsaDef Extent =
    Shader::declarePushData(builder, BasicType(ScalarType::kU32, 3U), 0U, "extent");

  const auto Get = [&](SsaDef vector, uint32t index) -> SsaDef {
    return Shader::emitExtractVector(builder, vector, index, 1U);
  };

  const auto MulAdd = [&](SsaDef a, SsaDef b, SsaDef c) -> SsaDef {
    return builder.add(Op::makeIAdd(Uint, builder.add(Op::makeIMul(Uint, a, b)), c));
  };

  const bool   bVolume = View->type() == VK_IMAGE_VIEW_TYPE_3D;
  const SsaDef Layer   = bVolume ? SsaDef() : Get(Compute.globalId, 2U);
  const SsaDef Coord = Shader::emitExtractVector(builder, Compute.globalId, 0U, bVolume ? 3U : 2U);
  const SsaDef Row = MulAdd(Get(Compute.globalId, 2U), Get(Extent, 1U), Get(Compute.globalId, 1U));
  const SsaDef Index = MulAdd(Row, Get(Extent, 0U), Get(Compute.globalId, 0U));

  for (uint32t i = 0U; i < Samples; i++) {
    const bool   bMulti = Samples != 1U;
    const SsaDef Sample = bMulti ? builder.makeConstant(i) : SsaDef();
    const SsaDef Mip    = bMulti ? SsaDef() : builder.makeConstant(0U);
    const SsaDef Value =
      builder.add(Op::makeImageLoad(PixelType, Source, Mip, Layer, Coord, Sample, SsaDef()));
    const SsaDef Address = MulAdd(Index, builder.makeConstant(Samples), builder.makeConstant(i));
    builder.add(Op::makeBufferStore(Target, Address, Value, 0U));
  }

  const dakt::vector<uint32t> Code = cs.buildShader(builder);
  VkPipeline                  Pipeline =
    device.createBuiltInComputePipeline(pLayout, util::SwvkBuiltInShaderStage(Code));
  recorder.keep(Pipeline);

  VkExtent3D size           = image.mipLevelExtent(mip);
  size.depth                = targetLayers(image, mip);

  const VkDeviceSize Bytes  = sizeof(Color) * util::flattenImageExtent(size) * Samples;
  Rc<SwvkBuffer>     buffer = createBuffer(device, Bytes, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT);
  const Rc<SwvkBufferView> Texels =
    buffer->createView({.format = Texel,
                        .usage  = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
                        .offset = 0U,
                        .size   = Bytes});

  recorder.use(dakt::array{SwvkResourceAccess(*View, kCompute, kRead, false),
                           SwvkResourceAccess(*Texels, kCompute, kWrite)});

  const ReadArgs Args = {.extent = size};
  list.cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, Pipeline);
  list.bindResources(Cmd::kExecBuffer,
                     pLayout,
                     dakt::array{descriptorOf(View),
                                 descriptorOf(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
                                              Texels->getDescriptor(false))},
                     bytesOf(Args));
  list.cmdDispatch(Cmd::kExecBuffer, size.width, size.height, size.depth);

  return {dakt::move(buffer), size, Samples, Sampled != ScalarType::kF32};
}

/// @returns All samples of every aspect of an image
auto readAspects(Recorder& recorder, SwvkImage& image)
  -> dakt::vector<dakt::pair<VkImageAspectFlagBits, Pixels>> {
  dakt::vector<dakt::pair<VkImageAspectFlagBits, Pixels>> results;

  for (const VkImageAspectFlagBits Aspect :
       {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT}) {
    if ((image.formatInfo()->aspectMask & Aspect) != 0U) {
      results.emplace_back(Aspect, read(recorder, image, Aspect));
    }
  }

  return results;
}

/// @brief Compares every sample with a function of its position
/// @param expected Called with x, y, layer and sample. Returns the color.
/// @param channels Number of components to compare
template <typename Fn>
auto matches(const Pixels& pixels, float tolerance, uint32t channels, const Fn& expected) -> bool {
  const VkExtent3D Extent = pixels.extent();

  for (uint32t layer = 0U; layer < Extent.depth; layer++) {
    for (uint32t y = 0U; y < Extent.height; y++) {
      for (uint32t x = 0U; x < Extent.width; x++) {
        for (uint32t sample = 0U; sample < pixels.samples(); sample++) {
          const Color Found = pixels.at(x, y, layer, sample);
          const Color Right = expected(x, y, layer, sample);

          for (uint32t c = 0U; c < channels; c++) {
            if (!(dakt::abs(Found[c] - Right[c]) <= tolerance)) {
              dakt::cout
                << "  first difference at "
                << x
                << ", "
                << y
                << ", layer "
                << layer
                << ", sample "
                << sample
                << ", component "
                << c
                << ": "
                << Found[c]
                << " instead of "
                << Right[c]
                << '\n';
              return false;
            }
          }
        }
      }
    }
  }

  return true;
}

auto isInside(const VkRect2D& area, uint32t x, uint32t y) -> bool {
  return x
         - static_cast<uint32t>(area.offset.x)
         < area.extent.width
         && y
         - static_cast<uint32t>(area.offset.y)
         < area.extent.height;
}

/// An area that touches no edge of the images
constexpr VkRect2D kPart = {
 .offset = {      .x = 5,       .y = 3},
   .extent = {.width = 20U, .height = 9U}
};

auto offsetOf(const VkRect2D& area) -> VkOffset3D {
  return {.x = area.offset.x, .y = area.offset.y, .z = 0};
}

auto extentOf(const VkRect2D& area) -> VkExtent3D {
  return {.width = area.extent.width, .height = area.extent.height, .depth = 1U};
}

/// @returns The corner at the bottom right
auto cornerOf(const VkRect2D& area) -> VkOffset3D {
  return {.x = area.offset.x + static_cast<int32t>(area.extent.width),
          .y = area.offset.y + static_cast<int32t>(area.extent.height),
          .z = 1};
}

// Clears

/// @brief Clears a part of a storage image, as @c clearImageViewCs does
void checkComputeClear(test::Checker& checker, Recorder& recorder, const ImageDesc& desc) {
  constexpr Color      kValue = {0.2F, 0.4F, 0.6F, 0.8F};

  SwvkMetaClearObjects objects(&recorder.device());
  SwvkCommandList&     list  = recorder.list();
  const bool           bUint = desc.format == VK_FORMAT_R32_UINT;
  const Rc<SwvkImage>  Image = createImage(recorder.device(), desc);

  if (bUint) {
    const Rc<SwvkImageView> Target = createTarget(*Image);
    recorder.use(dakt::array{targetAccess(*Target)});
    beginPass(recorder,
              Target,
              wholeArea(desc.extent),
              {.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .clearValue = {}});
    list.cmdEndRendering(Cmd::kExecBuffer);
  } else {
    fill(recorder, *Image);
  }

  const Rc<SwvkImageView> View = createView(*Image, VK_IMAGE_USAGE_STORAGE_BIT);
  const SwvkMetaClear     Meta =
    objects.getPipeline({.viewType = View->info().viewType, .format = View->info().format});

  recorder.use(dakt::array{SwvkResourceAccess(*View, kCompute, kWrite, false)});

  SwvkMetaClear::Args args;
  args.offset = offsetOf(kPart);
  args.extent = extentOf(kPart);

  if (bUint) {
    constexpr dakt::array<uint32t, 4U> kInteger = {77U, 0U, 0U, 0U};
    args.clearValue                             = dakt::bit_cast<VkClearColorValue>(kInteger);
  } else {
    args.clearValue = dakt::bit_cast<VkClearColorValue>(kValue);
  }

  VkExtent3D groups = util::computeBlockCount(args.extent, Meta.workgroupSize);

  if (View->type() == VK_IMAGE_VIEW_TYPE_2D_ARRAY) {
    groups.depth = View->info().layerCount;
  }

  list.cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, Meta.pipeline);
  list.bindResources(
    Cmd::kExecBuffer,
    Meta.layout,
    dakt::array{descriptorOf(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, View->getDescriptor())},
    bytesOf(args));
  list.cmdDispatch(Cmd::kExecBuffer, groups.width, groups.height, groups.depth);

  const Pixels Result = read(recorder, *Image, VK_IMAGE_ASPECT_COLOR_BIT);
  recorder.run();

  // Only the first slice of the 3D image is cleared
  const bool bVolume = desc.type == VK_IMAGE_TYPE_3D;
  checker.check(matches(Result,
                        kRounding,
                        bUint ? 1U : 4U,
                        [&](uint32t x, uint32t y, uint32t layer, uint32t /*sample*/) -> Color {
                          const bool bCleared = isInside(kPart, x, y) && (!bVolume || layer == 0U);

                          if (bUint) {
                            constexpr float kInteger = 77.0F;
                            return {bCleared ? kInteger : 0.0F};
                          }

                          return bCleared ? kValue : colorAt(x, y, layer);
                        }),
                "a part of a storage image is cleared");
}

/// @brief Clears a part of an attachment with an empty render pass, as @c clearImageViewFb does
/// @param aspects The aspects to clear. The others have to stay.
void checkRenderPassClear(test::Checker&     checker,
                          Recorder&          recorder,
                          VkFormat           format,
                          VkImageAspectFlags aspects) {
  constexpr Color         kValue   = {0.2F, 0.4F, 0.6F, 0.8F};
  constexpr float         kDepth   = 0.75F;
  constexpr uint32t       kStencil = 0xA5U;

  const Rc<SwvkImage>     Image    = createFilled(recorder, {.format = format, .layers = 2U});
  const Rc<SwvkImageView> Target   = createTarget(*Image);

  const auto              LoadOp   = [aspects](VkImageAspectFlags aspect) -> VkAttachmentLoadOp {
    return (aspects & aspect) != 0U ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
  };

  PassOptions options;
  options.loadOp        = LoadOp(VK_IMAGE_ASPECT_COLOR_BIT | kDepthAspect);
  options.stencilLoadOp = LoadOp(kStencilAspect);

  if (isDepthFormat(format)) {
    const dakt::array<uint32t, 4U> Words = {dakt::bit_cast<uint32t>(kDepth), kStencil, 0U, 0U};
    options.clearValue                   = dakt::bit_cast<VkClearValue>(Words);
  } else {
    options.clearValue = dakt::bit_cast<VkClearValue>(kValue);
  }

  recorder.use(dakt::array{targetAccess(*Target)});
  beginPass(recorder, Target, kPart, options);
  recorder.list().cmdEndRendering(Cmd::kExecBuffer);

  const auto Results = readAspects(recorder, *Image);

  recorder.run();

  for (const auto& [aspect, pixels] : Results) {
    const bool    bStencil = aspect == VK_IMAGE_ASPECT_STENCIL_BIT;
    const uint32t Channels = aspect == VK_IMAGE_ASPECT_COLOR_BIT ? 4U : 1U;
    const bool    bWritten = (aspects & aspect) != 0U;

    checker.check(matches(pixels,
                          bStencil ? 0.0F : kRounding,
                          Channels,
                          [&](uint32t x, uint32t y, uint32t layer, uint32t /*sample*/) -> Color {
                            if (!bWritten || !isInside(kPart, x, y)) {
                              return bStencil ? Color{static_cast<float>(codeAt(x, y, layer))}
                                              : colorAt(x, y, layer);
                            }

                            if (Channels == 4U) {
                              return kValue;
                            }

                            return {bStencil ? static_cast<float>(kStencil) : kDepth};
                          }),
                  "a part of an attachment is cleared");
  }
}

// Blits

using Offsets = dakt::array<VkOffset3D, 2U>;

/// @brief Draws a blit, as @c blitImageFb does
void recordBlit(Recorder&                recorder,
                SwvkMetaBlitObjects&     objects,
                const Rc<SwvkImageView>& dst,
                Offsets                  dstOffsets,
                const Rc<SwvkImageView>& src,
                Offsets                  srcOffsets,
                VkFilter                 filter) {
  SwvkCommandList& list = recorder.list();

  // The viewport starts at its top left corner, so a mirrored blit swaps the source
  const auto Order      = [&](int32t VkOffset3D::* member) -> void {
    if (dstOffsets[0U].*member > dstOffsets[1U].*member) {
      dakt::swap(dstOffsets[0U].*member, dstOffsets[1U].*member);
      dakt::swap(srcOffsets[0U].*member, srcOffsets[1U].*member);
    }
  };

  const auto Size = [](const Offsets& offsets, int32t VkOffset3D::* member) -> int32t {
    return dakt::abs(offsets[1U].*member - offsets[0U].*member);
  };

  Order(&VkOffset3D::x);
  Order(&VkOffset3D::y);
  Order(&VkOffset3D::z);

  SwvkMetaBlit::Key key;
  key.srcViewType = src->info().viewType;
  key.dstFormat   = dst->info().format;
  key.dstSamples  = dst->image()->info().sampleCount;
  key.srcSamples  = src->image()->info().sampleCount;
  key.resolveMode = filter == VK_FILTER_NEAREST ? SwvkMetaBlitResolveMode::kFilterNearest
                                                : SwvkMetaBlitResolveMode::kFilterLinear;

  if (key.srcSamples
      != VK_SAMPLE_COUNT_1_BIT
      && Size(dstOffsets, &VkOffset3D::x)
      == Size(srcOffsets, &VkOffset3D::x)
      && Size(dstOffsets, &VkOffset3D::y)
      == Size(srcOffsets, &VkOffset3D::y)) {
    key.resolveMode = SwvkMetaBlitResolveMode::kResolveAverage;
  }

  const SwvkMetaBlit Meta = objects.getPipeline(key);

  SwvkSamplerKey     samplerKey;
  samplerKey.setFilter(filter, filter, VK_SAMPLER_MIPMAP_MODE_NEAREST);
  samplerKey.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                             VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                             VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  const Rc<SwvkSampler> Sampler = recorder.device().createSampler(samplerKey);

  recorder.use(dakt::array{targetAccess(*dst), SwvkResourceAccess(*src, kFragment, kRead, false)});

  const VkRect2D Area = {
   .offset = {.x = dstOffsets[0U].x, .y = dstOffsets[0U].y},
   .extent = {.width  = static_cast<uint32t>(Size(dstOffsets, &VkOffset3D::x)),
              .height = static_cast<uint32t>(Size(dstOffsets, &VkOffset3D::y))}
  };
  beginPass(recorder, dst, Area);

  SwvkMetaBlit::Args args;
  args.srcCoord0  = srcOffsets[0U];
  args.srcCoord1  = srcOffsets[1U];
  args.sampler    = Sampler->getDescriptor().samplerIndex;
  args.layerCount = dst->info().layerCount;

  list.cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Meta.pipeline);
  list.bindResources(Cmd::kExecBuffer, Meta.layout, dakt::array{descriptorOf(src)}, {});

  // 3D blits are instanced, layered blits need multiple draws
  const uint32t Instances = src->info().viewType == VK_IMAGE_VIEW_TYPE_3D ? args.layerCount : 1U;

  for (; args.layerIndex < args.layerCount; args.layerIndex += Instances) {
    list.bindResources(Cmd::kExecBuffer, Meta.layout, {}, bytesOf(args));
    list.cmdDraw(3U, Instances, 0U, 0U);
  }

  list.cmdEndRendering(Cmd::kExecBuffer);
  list.track(Sampler);
}

/// @returns Source coordinate for the center of a destination pixel
auto mapCoord(uint32t pixel, uint32t size, int32t src0, int32t src1) -> float {
  constexpr float kHalf     = 0.5F;
  const float     fPosition = (static_cast<float>(pixel) + kHalf) / static_cast<float>(size);
  return static_cast<float>(src0) + (fPosition * static_cast<float>(src1 - src0));
}

auto mix(const Color& a, const Color& b, float factor) -> Color {
  Color result = {};

  for (usize i = 0U; i < result.size(); i++) {
    result[i] = a[i] + ((b[i] - a[i]) * factor);
  }

  return result;
}

/// @returns What a sampler returns for the pattern
auto sampleImage(VkExtent3D size, uint32t layer, VkFilter filter, float x, float y) -> Color {
  constexpr float kHalf = 0.5F;

  const auto      Texel = [&](float s, float t) -> Color {
    return colorAt(static_cast<uint32t>(dakt::clamp(s, 0.0F, static_cast<float>(size.width - 1U))),
                   static_cast<uint32t>(dakt::clamp(t, 0.0F, static_cast<float>(size.height - 1U))),
                   layer);
  };

  if (filter == VK_FILTER_NEAREST) {
    return Texel(dakt::floor(x), dakt::floor(y));
  }

  const float fLeft = dakt::floor(x - kHalf);
  const float fTop  = dakt::floor(y - kHalf);
  const float fX    = x - kHalf - fLeft;
  const float fY    = y - kHalf - fTop;

  return mix(mix(Texel(fLeft, fTop), Texel(fLeft + 1.0F, fTop), fX),
             mix(Texel(fLeft, fTop + 1.0F), Texel(fLeft + 1.0F, fTop + 1.0F), fX),
             fY);
}

/// @brief Scales a part of an image with two layers to a part of another one
void checkBlit(test::Checker& checker, Recorder& recorder, VkFilter filter, bool isMirrored) {
  // Filter weights have at least 4 bits, usually 8, and the values go through 8 bits twice
  constexpr float      kTolerance = 2.5F / kMaxByte;
  constexpr VkExtent3D kTarget    = {.width = 48U, .height = 40U, .depth = 1U};
  // Even sizes, so that no pixel is exactly between two texels
  constexpr VkRect2D kArea        = {
   .offset = {      .x = 4,        .y = 6},
     .extent = {.width = 40U, .height = 27U}
  };

  SwvkMetaBlitObjects objects(&recorder.device());
  const Rc<SwvkImage> Src        = createFilled(recorder, {.layers = 2U});
  const Rc<SwvkImage> Dst        = createFilled(recorder, {.extent = kTarget, .layers = 2U});

  Offsets             dstOffsets = {offsetOf(kArea), cornerOf(kArea)};
  constexpr Offsets   kSource    = {
   VkOffset3D{ .x = 2,  .y = 1, .z = 0},
   VkOffset3D{.x = 32, .y = 14, .z = 1}
  };

  if (isMirrored) {
    dakt::swap(dstOffsets[0U].x, dstOffsets[1U].x);
  }

  recordBlit(recorder,
             objects,
             createTarget(*Dst),
             dstOffsets,
             createView(*Src, VK_IMAGE_USAGE_SAMPLED_BIT),
             kSource,
             filter);

  const Pixels Result = read(recorder, *Dst, VK_IMAGE_ASPECT_COLOR_BIT);
  recorder.run();

  checker.check(matches(Result,
                        kTolerance,
                        4U,
                        [&](uint32t x, uint32t y, uint32t layer, uint32t /*sample*/) -> Color {
                          if (!isInside(kArea, x, y)) {
                            return colorAt(x, y, layer);
                          }

                          const uint32t Left = isMirrored ? 1U : 0U;
                          const float   fX   = mapCoord(x - static_cast<uint32t>(kArea.offset.x),
                                                        kArea.extent.width,
                                                        kSource[Left].x,
                                                        kSource[1U - Left].x);
                          const float   fY   = mapCoord(y - static_cast<uint32t>(kArea.offset.y),
                                                        kArea.extent.height,
                                                        kSource[0U].y,
                                                        kSource[1U].y);
                          return sampleImage(Src->info().extent, layer, filter, fX, fY);
                        }),
                filter == VK_FILTER_NEAREST ? "a blit with a nearest filter"
                                            : "a blit with a linear filter");
}

constexpr usize kMaxGridSize = 8U;

/// @brief The grid that the samples of a pixel form for the filters of multisampled blits
struct SampleGrid {
    VkSampleCountFlagBits              samples = VK_SAMPLE_COUNT_1_BIT;
    uint32t                            scaleX  = 1U;
    uint32t                            scaleY  = 1U;
    dakt::array<uint32t, kMaxGridSize> order   = {};
};

constexpr auto kGrids = dakt::to_array<SampleGrid>({
 {.samples = VK_SAMPLE_COUNT_2_BIT,.scaleX = 2U,.scaleY = 1U,.order = {1U, 0U}                                                               },
 {.samples = VK_SAMPLE_COUNT_4_BIT, .scaleX = 2U, .scaleY = 2U,      .order = {0U, 1U, 2U, 3U}},
 {.samples = VK_SAMPLE_COUNT_8_BIT,
  .scaleX  = 4U,
  .scaleY  = 2U,
  .order   = {5U, 3U, 0U, 7U, 4U, 1U, 6U, 2U}                                                 },
});

/// @brief Scales a multisampled image, whose samples are looked at as pixels of a larger one
void checkMultisampledBlit(test::Checker&    checker,
                           Recorder&         recorder,
                           const SampleGrid& grid,
                           VkFilter          filter) {
  constexpr float      kTolerance = 2.0F / kMaxByte;
  constexpr VkExtent3D kTarget    = {.width = 40U, .height = 24U, .depth = 1U};
  // Leaves out the last pixels: the linear filter reads beyond the source rectangle
  constexpr Offsets kSource       = {
   VkOffset3D{ .x = 0,  .y = 0, .z = 0},
   VkOffset3D{.x = 30, .y = 14, .z = 1}
  };

  SwvkMetaBlitObjects objects(&recorder.device());
  const Rc<SwvkImage> Src = createFilled(recorder, {.samples = grid.samples});
  const Rc<SwvkImage> Dst = createFilled(recorder, {.extent = kTarget});

  SwvkImageViewKey    key = createView(*Src, VK_IMAGE_USAGE_SAMPLED_BIT)->info();
  // As the frontend does it. The array path is invalid SPIR-V, as upstream.
  key.viewType            = VK_IMAGE_VIEW_TYPE_2D;

  recordBlit(recorder,
             objects,
             createTarget(*Dst),
             {VkOffset3D{}, cornerOf(wholeArea(kTarget))},
             Src->createView(key),
             kSource,
             filter);

  const Pixels Result = read(recorder, *Dst, VK_IMAGE_ASPECT_COLOR_BIT);
  recorder.run();

  const auto Cell = [&grid](uint32t x, uint32t y) -> Color {
    const uint32t Index = ((y % grid.scaleY) * grid.scaleX) + (x % grid.scaleX);
    return colorAt(x / grid.scaleX, y / grid.scaleY, 0U, grid.order[Index]);
  };

  checker.check(matches(Result,
                        kTolerance,
                        4U,
                        [&](uint32t x, uint32t y, uint32t /*layer*/, uint32t /*sample*/) -> Color {
                          const float fX = mapCoord(x, kTarget.width, kSource[0U].x, kSource[1U].x)
                                           * static_cast<float>(grid.scaleX);
                          const float fY = mapCoord(y, kTarget.height, kSource[0U].y, kSource[1U].y)
                                           * static_cast<float>(grid.scaleY);
                          const auto  CellX = static_cast<uint32t>(fX);
                          const auto  CellY = static_cast<uint32t>(fY);

                          if (filter == VK_FILTER_NEAREST) {
                            return Cell(CellX, CellY);
                          }

                          const float fFractionX = fX - dakt::floor(fX);
                          const float fFractionY = fY - dakt::floor(fY);
                          return mix(
                            mix(Cell(CellX, CellY), Cell(CellX + 1U, CellY), fFractionX),
                            mix(Cell(CellX, CellY + 1U), Cell(CellX + 1U, CellY + 1U), fFractionX),
                            fFractionY);
                        }),
                "a scaled multisampled image");
}

/// @returns Average color of some samples of a pixel
auto averageColor(uint32t x, uint32t y, uint32t layer, uint32t first, uint32t count) -> Color {
  Color result = {};

  for (uint32t i = 0U; i < count; i++) {
    const Color Sample = colorAt(x, y, layer, first + i);

    for (usize c = 0U; c < result.size(); c++) {
      result[c] += Sample[c] / static_cast<float>(count);
    }
  }

  return result;
}

/// @brief Resolves with a blit of the same size, also to fewer samples or to more
void checkResolvingBlit(test::Checker&        checker,
                        Recorder&             recorder,
                        VkSampleCountFlagBits srcSamples,
                        VkSampleCountFlagBits dstSamples) {
  constexpr float     kTolerance = 1.1F / kMaxByte;

  SwvkMetaBlitObjects objects(&recorder.device());
  const Rc<SwvkImage> Src  = createFilled(recorder, {.samples = srcSamples});
  const Rc<SwvkImage> Dst  = createFilled(recorder, {.samples = dstSamples});

  SwvkImageViewKey    key  = createView(*Src, VK_IMAGE_USAGE_SAMPLED_BIT)->info();
  key.viewType             = VK_IMAGE_VIEW_TYPE_2D;

  constexpr Offsets kWhole = {
   VkOffset3D{},
   {.x = kWidth, .y = kHeight, .z = 1}
  };
  recordBlit(
    recorder, objects, createTarget(*Dst), kWhole, Src->createView(key), kWhole, VK_FILTER_NEAREST);

  const Pixels Result = read(recorder, *Dst, VK_IMAGE_ASPECT_COLOR_BIT);
  recorder.run();

  const auto    SrcCount = static_cast<uint32t>(srcSamples);
  const auto    DstCount = static_cast<uint32t>(dstSamples);
  const uint32t Share    = dakt::max(1U, SrcCount / DstCount);

  checker.check(matches(Result,
                        kTolerance,
                        4U,
                        [&](uint32t x, uint32t y, uint32t layer, uint32t sample) -> Color {
                          return averageColor(x, y, layer, sample * SrcCount / DstCount, Share);
                        }),
                "a blit between sample counts");
}

// Mip maps

/// @brief Checks that each level is the average of the one above
void checkLevels(test::Checker&           checker,
                 dakt::span<const Pixels> levels,
                 bool                     isVolume,
                 dakt::string_view        what) {
  // Rounding of both levels. The compute shader keeps more precision between levels.
  constexpr float kTolerance = 1.6F / kMaxByte;

  for (usize i = 1U; i < levels.size(); i++) {
    const Pixels&    above = levels[i - 1U];
    const VkExtent3D Above = above.extent();
    const VkExtent3D Below = levels[i].extent();

    checker.check(matches(levels[i],
                          kTolerance,
                          4U,
                          [&](uint32t x, uint32t y, uint32t layer, uint32t /*sample*/) -> Color {
                            // All sizes are powers of two, and 1 stays 1
                            const uint32t StepX = Above.width / Below.width;
                            const uint32t StepY = Above.height / Below.height;
                            const uint32t StepZ = isVolume ? Above.depth / Below.depth : 1U;
                            Color         sum   = {};

                            for (uint32t j = 0U; j < StepX * StepY * StepZ; j++) {
                              const Color Texel = above.at((x * StepX) + (j % StepX),
                                                           (y * StepY) + (j / StepX % StepY),
                                                           (layer * StepZ) + (j / (StepX * StepY)));

                              for (usize c = 0U; c < sum.size(); c++) {
                                sum[c] += Texel[c] / static_cast<float>(StepX * StepY * StepZ);
                              }
                            }

                            return sum;
                          }),
                  what);
  }
}

auto readLevels(Recorder& recorder, SwvkImage& image) -> dakt::vector<Pixels> {
  dakt::vector<Pixels> levels;
  levels.reserve(image.info().mipLevels);

  for (uint32t mip = 0U; mip < image.info().mipLevels; mip++) {
    levels.push_back(read(recorder, image, VK_IMAGE_ASPECT_COLOR_BIT, mip));
  }

  return levels;
}

auto createChainView(SwvkImage& image) -> Rc<SwvkImageView> {
  SwvkImageViewKey key = createView(image, VK_IMAGE_USAGE_SAMPLED_BIT)->info();
  key.mipCount         = static_cast<uint8t>(image.info().mipLevels);
  return image.createView(key);
}

/// @brief Generates mip maps with one blit per level, as @c generateMipmapsFb does
void checkDrawnMipMaps(test::Checker& checker, Recorder& recorder, const ImageDesc& desc) {
  SwvkMetaBlitObjects       objects(&recorder.device());
  const Rc<SwvkImage>       Image = createFilled(recorder, desc);
  const SwvkMetaMipGenViews Views(createChainView(*Image), VK_PIPELINE_BIND_POINT_GRAPHICS);

  for (uint32t pass = 0U; pass < Views.getPassCount(); pass++) {
    const auto Corner = [](VkExtent3D extent) -> VkOffset3D {
      return {.x = static_cast<int32t>(extent.width),
              .y = static_cast<int32t>(extent.height),
              .z = static_cast<int32t>(extent.depth)};
    };

    recordBlit(recorder,
               objects,
               Views.getDstView(pass),
               {VkOffset3D{}, Corner(Views.computePassExtent(pass))},
               Views.getSrcView(pass),
               {VkOffset3D{}, Corner(Views.getSrcView(pass)->mipLevelExtent(0U))},
               VK_FILTER_LINEAR);
  }

  const dakt::vector<Pixels> Levels = readLevels(recorder, *Image);
  recorder.run();
  checkLevels(checker, Levels, desc.type == VK_IMAGE_TYPE_3D, "a mip level that was drawn");
}

/// @brief Generates mip maps with the compute shader, as @c generateMipmapsCs does
void checkComputedMipMaps(test::Checker& checker, Recorder& recorder, ImageDesc desc) {
  constexpr uint32t     kMipCount          = SwvkMetaMipGenObjects::kMipCount;
  constexpr usize       kDescriptors       = (2U * kMipCount) + 1U;
  constexpr uint32t     kMaxSinglePassSize = (2U << (2U * kMipCount)) - 1U;

  SwvkDevice&           device             = recorder.device();
  SwvkCommandList&      list               = recorder.list();

  SwvkMetaMipGenObjects objects(&device);

  if (!objects.checkFormatSupport(desc.format)) {
    dakt::cout << "  the device does not generate mip maps with the compute shader\n";
    return;
  }

  desc.usage                      = VK_IMAGE_USAGE_STORAGE_BIT;
  const Rc<SwvkImage>       Image = createFilled(recorder, desc);
  const Rc<SwvkImageView>   Chain = createChainView(*Image);
  const SwvkMetaMipGenViews Views(Chain, VK_PIPELINE_BIND_POINT_COMPUTE);
  const uint32t             Layers = Chain->info().layerCount;

  SwvkSamplerKey            samplerKey;
  samplerKey.setFilter(VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST);
  samplerKey.setAddressModes(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                             VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                             VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  const Rc<SwvkSampler> Sampler    = device.createSampler(samplerKey);

  const bool            bTwoPasses = dakt::max(desc.extent.width, desc.extent.height)
                                     > kMaxSinglePassSize
                                     && Views.getPassCount()
                                     > kMipCount;

  // One counter per layer and pass
  const Rc<SwvkBuffer> Counters =
    createBuffer(device,
                 sizeof(uint32t) * 2U * Layers,
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
  dakt::ranges::fill(contents<uint32t>(*Counters), 0U);

  const SwvkMetaMipGenPipeline Meta = objects.getPipeline(desc.format);

  SwvkMetaMipGenPushConstants  args;
  args.atomicCounterVa = Counters->getSliceInfo().gpuAddress;
  args.samplerIndex    = Sampler->getDescriptor().samplerIndex;

  for (uint32t base = 0U; base < Views.getPassCount(); base += args.mipCount) {
    args.mipCount = bTwoPasses && base == 0U ? kMipCount : Views.getPassCount() - base;

    dakt::vector<SwvkResourceAccess> accesses = {
     SwvkResourceAccess(*Views.getSrcView(base), kCompute, kRead, false),
     SwvkResourceAccess(*Counters, 0U, Counters->info().size, kCompute, kRead | kWrite),
    };

    dakt::array<SwvkDescriptorWrite, kDescriptors> descriptors;
    descriptors.fill(descriptorOf(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, nullptr));
    descriptors[0U] = descriptorOf(Views.getSrcView(base));

    for (uint32t i = 0U; i < args.mipCount; i++) {
      const Rc<SwvkImageView>& target = Views.getDstView(base + i);
      descriptors[i + 1U].descriptor  = target->getDescriptor();
      accesses.emplace_back(*target, kCompute, kRead | kWrite, false);
    }

    recorder.use(accesses);

    // The number of workgroups is always that of the last level of a step
    const VkExtent3D Groups = Chain->mipLevelExtent(base + kMipCount);
    list.cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, Meta.pipeline);
    list.bindResources(Cmd::kExecBuffer, Meta.layout, descriptors, bytesOf(args));
    list.cmdDispatch(Cmd::kExecBuffer, Groups.width, Groups.height, Layers);

    args.atomicCounterVa += Layers * sizeof(uint32t);
  }

  list.track(Sampler);

  const dakt::vector<Pixels> Levels = readLevels(recorder, *Image);
  recorder.run();
  checkLevels(checker, Levels, false, "a mip level of the compute shader");
}

// Copies

/// @brief Draws a copy or a resolve. Stencil goes bit by bit where shaders cannot export it.
/// @param getMeta Returns the pipeline for some aspects, and whether stencil is bitwise
/// @param args Shader arguments
/// @param layer The argument that selects the layer
template <typename Args, typename GetMeta>
void drawAspects(const Recorder&                       recorder,
                 VkImageAspectFlags                    aspects,
                 dakt::span<const SwvkDescriptorWrite> descriptors,
                 Args                                  args,
                 uint32t Args::* layer,
                 uint32t         layerCount,
                 uint32t         instances,
                 const GetMeta&  getMeta) {
  SwvkCommandList& list     = recorder.list();
  const bool       bBitwise = recorder.device().features().extShaderStencilExport == VK_FALSE;

  const auto       Draw     = [&](VkImageAspectFlags drawn, bool bitwise) -> void {
    const auto Meta = getMeta(drawn, bitwise ? VK_TRUE : VK_FALSE);
    list.cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Meta.pipeline);
    list.bindResources(Cmd::kExecBuffer, Meta.layout, descriptors, {});

    for (args.*layer = 0U; args.*layer < layerCount; args.*layer += 1U) {
      for (uint32t bit = 1U; bit < (bitwise ? kStencilBits : 2U); bit <<= 1U) {
        args.stencilBit = bit;
        list.bindResources(Cmd::kExecBuffer, Meta.layout, {}, bytesOf(args));

        if (bitwise) {
          list.cmdSetStencilWriteMask(VK_STENCIL_FACE_FRONT_AND_BACK, bit);
        }

        list.cmdDraw(3U, instances, 0U, 0U);
      }
    }
  };

  const VkImageAspectFlags First = bBitwise ? aspects & ~kStencilAspect : aspects;

  if (First != 0U) {
    Draw(First, false);
  }

  if (bBitwise && (aspects & kStencilAspect) != 0U) {
    Draw(kStencilAspect, true);
  }
}

/// @returns How an attachment is loaded before some of its aspects are written. Stencil has to be
///          0 before it is written bit by bit.
auto loadFor(VkImageAspectFlags aspects) -> PassOptions {
  return {.stencilLoadOp = (aspects & kStencilAspect) != 0U ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                            : VK_ATTACHMENT_LOAD_OP_LOAD,
          .clearValue    = {}};
}

auto layersOf(const SwvkImage& image, VkImageAspectFlags aspects) -> VkImageSubresourceLayers {
  return {.aspectMask     = aspects,
          .mipLevel       = 0U,
          .baseArrayLayer = 0U,
          .layerCount     = image.info().numLayers};
}

/// Position of the source of partial copies and resolves
constexpr VkOffset2D kSourceOffset = {.x = 9, .y = 6};

/// @returns The pixel that a partial copy or resolve reads for a pixel in @ref kPart
auto sourceX(uint32t x) -> uint32t {
  return x + static_cast<uint32t>(kSourceOffset.x - kPart.offset.x);
}

auto sourceY(uint32t y) -> uint32t {
  return y + static_cast<uint32t>(kSourceOffset.y - kPart.offset.y);
}

/// @brief Checks the pattern in an image, of which a part comes from somewhere else
/// @param part Called with x, y, layer and sample within @ref kPart, returns the code. The code
///             is a float, so that it can be an average.
template <typename Fn>
void checkPart(test::Checker&        checker,
               const Pixels&         pixels,
               VkImageAspectFlagBits aspect,
               float                 tolerance,
               dakt::string_view     what,
               const Fn&             part) {
  const float fScale = aspect == VK_IMAGE_ASPECT_STENCIL_BIT ? 1.0F : 1.0F / kMaxByte;

  checker.check(matches(pixels,
                        tolerance,
                        1U,
                        [&](uint32t x, uint32t y, uint32t layer, uint32t sample) -> Color {
                          const float fCode = isInside(kPart, x, y)
                                                ? part(x, y, layer, sample)
                                                : static_cast<float>(codeAt(x, y, layer, sample));
                          return {fCode * fScale};
                        }),
                what);
}

/// @brief Copies a part of an image to another one, as @c copyImageFb does
void checkImageCopy(test::Checker&        checker,
                    Recorder&             recorder,
                    VkFormat              dstFormat,
                    VkFormat              srcFormat,
                    VkImageAspectFlags    aspects,
                    VkSampleCountFlagBits samples) {
  constexpr float           kTolerance = 1.0e-4F;
  constexpr uint32t         kLayers    = 2U;

  SwvkMetaCopyObjects       objects(&recorder.device());
  const VkImageAspectFlags  DstAspects = isDepthFormat(dstFormat) ? aspects : aspectsOf(dstFormat);
  const VkImageAspectFlags  SrcAspects = isDepthFormat(srcFormat) ? aspects : aspectsOf(srcFormat);
  const SwvkMetaCopyFormats Formats =
    SwvkMetaCopyObjects::getCopyImageFormats(dstFormat, DstAspects, srcFormat, SrcAspects);

  const Rc<SwvkImage> Src =
    createFilled(recorder, {.format = srcFormat, .layers = kLayers, .samples = samples});
  const Rc<SwvkImage> Dst =
    createFilled(recorder, {.format = dstFormat, .layers = kLayers, .samples = samples});

  const SwvkMetaResolveViews Views(*Dst,
                                   layersOf(*Dst, DstAspects),
                                   Formats.dstFormat,
                                   *Src,
                                   layersOf(*Src, SrcAspects),
                                   Formats.srcFormat,
                                   VK_SHADER_STAGE_FRAGMENT_BIT);

  // The render pass has all aspects of the image
  const Rc<SwvkImageView> Target = createTarget(*Dst);
  recorder.use(dakt::array{targetAccess(*Target),
                           SwvkResourceAccess(*Views.srcView, kFragment, kRead, false)});
  beginPass(recorder, Target, kPart, loadFor(DstAspects));

  SwvkMetaImageCopy::Args args;
  args.srcOffset = {.x = kSourceOffset.x, .y = kSourceOffset.y, .z = 0};
  args.srcExtent = extentOf(kPart);

  drawAspects(recorder,
              DstAspects,
              dakt::array{descriptorOf(Views.srcView), descriptorOf(Views.srcStencilView)},
              args,
              &SwvkMetaImageCopy::Args::layerIndex,
              kLayers,
              1U,
              [&](VkImageAspectFlags drawn, VkBool32 bitwise) -> SwvkMetaImageCopy {
                return objects.getPipeline(
                  SwvkMetaImageCopy::Key{.srcViewType    = Views.srcView->info().viewType,
                                         .dstFormat      = Formats.dstFormat,
                                         .dstAspects     = drawn,
                                         .samples        = samples,
                                         .bitwiseStencil = bitwise});
              });
  recorder.list().cmdEndRendering(Cmd::kExecBuffer);

  const auto Results = readAspects(recorder, *Dst);

  recorder.run();

  for (const auto& [aspect, pixels] : Results) {
    const bool bCopied = (DstAspects & aspect) != 0U;
    checkPart(checker,
              pixels,
              aspect,
              kTolerance,
              "a copy between images",
              [&](uint32t x, uint32t y, uint32t layer, uint32t sample) -> float {
                return static_cast<float>(bCopied ? codeAt(sourceX(x), sourceY(y), layer, sample)
                                                  : codeAt(x, y, layer, sample));
              });
  }
}

/// @brief A format of depth-stencil data in a buffer, and an image to go with it
struct PackedCase {
    VkFormat packed = VK_FORMAT_UNDEFINED;
    VkFormat texel  = VK_FORMAT_UNDEFINED;
    VkFormat image  = VK_FORMAT_UNDEFINED;
    /// Bytes per texel
    uint32t size    = 0U;
};

constexpr auto    kPackedCases = dakt::to_array<PackedCase>({
 {          .packed = VK_FORMAT_D16_UNORM,
  .texel  = VK_FORMAT_R16_UINT,
  .image  = VK_FORMAT_D16_UNORM,
  .size   = 2U},
 {.packed = VK_FORMAT_X8_D24_UNORM_PACK32,
  .texel  = VK_FORMAT_R32_UINT,
  .image  = VK_FORMAT_D24_UNORM_S8_UINT,
  .size   = 4U},
 {  .packed = VK_FORMAT_D24_UNORM_S8_UINT,
  .texel  = VK_FORMAT_R32_UINT,
  .image  = VK_FORMAT_D24_UNORM_S8_UINT,
  .size   = 4U},
 {  .packed = VK_FORMAT_D24_UNORM_S8_UINT,
  .texel  = VK_FORMAT_R32_UINT,
  .image  = VK_FORMAT_D32_SFLOAT_S8_UINT,
  .size   = 4U},
 {         .packed = VK_FORMAT_D32_SFLOAT,
  .texel  = VK_FORMAT_R32_UINT,
  .image  = VK_FORMAT_D32_SFLOAT,
  .size   = 4U},
 { .packed = VK_FORMAT_D32_SFLOAT_S8_UINT,
  .texel  = VK_FORMAT_R32G32_UINT,
  .image  = VK_FORMAT_D32_SFLOAT_S8_UINT,
  .size   = 8U},
});

constexpr uint32t kDepth24Bits = 24U;
constexpr uint32t kMaxUnorm24  = (1U << kDepth24Bits) - 1U;
constexpr uint32t kMaxUnorm16  = 65'535U;

/// @returns A texel in the buffer for a depth and a stencil value, as one or two words
auto packTexel(VkFormat format, uint32t code) -> dakt::array<uint32t, 2U> {
  const float fDepth = static_cast<float>(code) / kMaxByte;

  switch (format) {
    case VK_FORMAT_D16_UNORM          : return {code * (kMaxUnorm16 / kCodeMask), 0U};
    case VK_FORMAT_X8_D24_UNORM_PACK32: return {code * (kMaxUnorm24 / kCodeMask), 0U};
    case VK_FORMAT_D24_UNORM_S8_UINT:
      return {(code * (kMaxUnorm24 / kCodeMask)) | (code << kDepth24Bits), 0U};
    case VK_FORMAT_D32_SFLOAT: return {dakt::bit_cast<uint32t>(fDepth), 0U};
    default                  : return {dakt::bit_cast<uint32t>(fDepth), code};
  }
}

/// Row length and number of rows of images in buffers, larger than what is copied
constexpr VkExtent2D kBufferLayout = {.width = 24U, .height = 11U};
constexpr uint32t    kCopyLayers   = 2U;

auto                 texelIndex(uint32t x, uint32t y, uint32t layer) -> usize {
  return (((usize{layer} * kBufferLayout.height) + y) * kBufferLayout.width) + x;
}

/// @brief Uploads packed depth-stencil data, as @c copyBufferToImageFb does
void checkBufferToImage(test::Checker&        checker,
                        Recorder&             recorder,
                        const PackedCase&     format,
                        VkSampleCountFlagBits samples) {
  constexpr float      kTolerance = 1.0e-4F;
  constexpr uint32t    kShift     = 7U;

  SwvkMetaCopyObjects  objects(&recorder.device());
  const VkDeviceSize   Size = format.size * texelIndex(0U, 0U, kCopyLayers);
  const Rc<SwvkBuffer> Buffer =
    createBuffer(recorder.device(), Size, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);

  // The pattern, moved by some pixels
  for (uint32t layer = 0U; layer < kCopyLayers; layer++) {
    for (uint32t y = 0U; y < kBufferLayout.height; y++) {
      for (uint32t x = 0U; x < kBufferLayout.width; x++) {
        const auto Words = packTexel(format.packed, codeAt(x + kShift, y, layer));
        dakt::memcpy(&contents<dakt::byte>(*Buffer)[texelIndex(x, y, layer) * format.size],
                     Words.data(),
                     format.size);
      }
    }
  }

  const Rc<SwvkBufferView> Texels =
    Buffer->createView({.format = format.texel,
                        .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
                        .offset = 0U,
                        .size   = Size});
  const Rc<SwvkImage> Image =
    createFilled(recorder, {.format = format.image, .layers = kCopyLayers, .samples = samples});
  const Rc<SwvkImageView>  Target  = createTarget(*Image);
  const VkImageAspectFlags Aspects = aspectsOf(format.packed);

  recorder.use(dakt::array{targetAccess(*Target), SwvkResourceAccess(*Texels, kFragment, kRead)});
  beginPass(recorder, Target, kPart, loadFor(Aspects));

  SwvkMetaBufferToImageCopy::Args args;
  args.srcExtent = kBufferLayout;
  args.dstExtent = extentOf(kPart);

  drawAspects(recorder,
              Aspects,
              dakt::array{
               descriptorOf(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, Texels->getDescriptor(false))},
              args,
              &SwvkMetaBufferToImageCopy::Args::layerIndex,
              kCopyLayers,
              1U,
              [&](VkImageAspectFlags drawn, VkBool32 bitwise) -> SwvkMetaBufferToImageCopy {
                return objects.getPipeline(
                  SwvkMetaBufferToImageCopy::Key{.dstViewType    = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                                 .srcFormat      = format.packed,
                                                 .dstFormat      = format.image,
                                                 .bufferFormat   = format.texel,
                                                 .dstAspects     = drawn,
                                                 .samples        = samples,
                                                 .bitwiseStencil = bitwise});
              });
  recorder.list().cmdEndRendering(Cmd::kExecBuffer);

  const auto Results = readAspects(recorder, *Image);

  recorder.run();

  for (const auto& [aspect, pixels] : Results) {
    const bool bCopied = (Aspects & aspect) != 0U;
    checkPart(checker,
              pixels,
              aspect,
              kTolerance,
              "packed data in an image",
              [&](uint32t x, uint32t y, uint32t layer, uint32t sample) -> float {
                const VkOffset2D& offset = kPart.offset;
                return static_cast<float>(bCopied
                                            ? codeAt(x - static_cast<uint32t>(offset.x) + kShift,
                                                     y - static_cast<uint32t>(offset.y),
                                                     layer)
                                            : codeAt(x, y, layer, sample));
              });
  }
}

/// @brief Uploads colors to a multisampled image, the other use of @c copyBufferToImageFb
void checkColorUpload(test::Checker& checker, Recorder& recorder) {
  constexpr VkSampleCountFlagBits kSamples = VK_SAMPLE_COUNT_4_BIT;
  constexpr VkFormat              kPacked  = VK_FORMAT_B8G8R8A8_UNORM;

  SwvkMetaCopyObjects             objects(&recorder.device());
  const VkDeviceSize              Size = VkDeviceSize{kWidth} * kHeight * sizeof(uint32t);
  const Rc<SwvkBuffer>            Buffer =
    createBuffer(recorder.device(), Size, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);

  for (uint32t i = 0U; i < kWidth * kHeight; i++) {
    const auto Code = static_cast<uint8t>(codeAt(i % kWidth, i / kWidth));
    contents<dakt::array<uint8t, 4U>>(*Buffer)[i] = {
     0U, static_cast<uint8t>(kCodeMask - Code), Code, static_cast<uint8t>(kCodeMask)};
  }

  const Rc<SwvkBufferView> Texels =
    Buffer->createView({.format = kColor,
                        .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
                        .offset = 0U,
                        .size   = Size});
  const Rc<SwvkImage> Image =
    createImage(recorder.device(), {.format = kPacked, .samples = kSamples});
  const Rc<SwvkImageView> Target = createTarget(*Image);

  recorder.use(dakt::array{targetAccess(*Target), SwvkResourceAccess(*Texels, kFragment, kRead)});
  beginPass(recorder,
            Target,
            wholeArea(Image->info().extent),
            {.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .clearValue = {}});

  SwvkMetaBufferToImageCopy::Args args;
  args.srcExtent = {.width = kWidth, .height = kHeight};
  args.dstExtent = Image->info().extent;

  drawAspects(recorder,
              VK_IMAGE_ASPECT_COLOR_BIT,
              dakt::array{
               descriptorOf(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, Texels->getDescriptor(false))},
              args,
              &SwvkMetaBufferToImageCopy::Args::layerIndex,
              1U,
              1U,
              [&](VkImageAspectFlags drawn, VkBool32 bitwise) -> SwvkMetaBufferToImageCopy {
                return objects.getPipeline(
                  SwvkMetaBufferToImageCopy::Key{.dstViewType    = VK_IMAGE_VIEW_TYPE_2D,
                                                 .srcFormat      = kPacked,
                                                 .dstFormat      = kPacked,
                                                 .bufferFormat   = kColor,
                                                 .dstAspects     = drawn,
                                                 .samples        = kSamples,
                                                 .bitwiseStencil = bitwise});
              });
  recorder.list().cmdEndRendering(Cmd::kExecBuffer);

  const Pixels Result = read(recorder, *Image, VK_IMAGE_ASPECT_COLOR_BIT);
  recorder.run();

  checker.check(matches(Result,
                        kRounding,
                        4U,
                        [](uint32t x, uint32t y, uint32t /*layer*/, uint32t /*sample*/) -> Color {
                          const Color Pattern = colorAt(x, y);
                          return {Pattern[0U], Pattern[1U], 0.0F, 1.0F};
                        }),
                "colors in a multisampled image");
}

/// @returns What a texel of the buffer is after @ref kPart of an image was copied to it
auto expectedTexel(VkFormat format, uint32t x, uint32t y, uint32t layer)
  -> dakt::array<uint32t, 2U> {
  if (x >= kPart.extent.width || y >= kPart.extent.height) {
    return {};
  }

  return packTexel(format,
                   codeAt(x + static_cast<uint32t>(kPart.offset.x),
                          y + static_cast<uint32t>(kPart.offset.y),
                          layer));
}

/// @brief Compares two packed texels
auto isTexel(VkFormat format, dakt::array<uint32t, 2U> found, dakt::array<uint32t, 2U> right)
  -> bool {
  // In units of the last bit of the depth. Texels that are not written stay 0.
  const uint32t Tolerance = right[0U] != 0U ? 2U : 0U;
  const uint32t DepthMask = format == VK_FORMAT_D24_UNORM_S8_UINT ? kMaxUnorm24 : ~uint32t{0U};
  const uint32t Found     = found[0U] & DepthMask;
  const uint32t Right     = right[0U] & DepthMask;

  return dakt::max(Found, Right)
         - dakt::min(Found, Right)
         <= Tolerance
         && (found[0U] & ~DepthMask)
         == (right[0U] & ~DepthMask)
         && found[1U]
         == right[1U];
}

/// @brief Writes depth-stencil data to a buffer, as @c copyImageToBufferCs does
void checkImageToBuffer(test::Checker& checker, Recorder& recorder, const PackedCase& format) {
  SwvkMetaCopyObjects  objects(&recorder.device());
  SwvkCommandList&     list = recorder.list();

  const VkDeviceSize   Size = format.size * texelIndex(0U, 0U, kCopyLayers);
  const Rc<SwvkBuffer> Buffer =
    createBuffer(recorder.device(), Size, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT);
  dakt::ranges::fill(contents<uint8t>(*Buffer), uint8t{0U});

  const Rc<SwvkBufferView> Texels =
    Buffer->createView({.format = format.texel,
                        .usage  = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
                        .offset = 0U,
                        .size   = Size});
  const Rc<SwvkImage> Image =
    createFilled(recorder, {.format = format.image, .layers = kCopyLayers});
  const VkImageAspectFlags Aspects = aspectsOf(format.packed);
  const Rc<SwvkImageView>  Depth = createView(*Image, VK_IMAGE_USAGE_SAMPLED_BIT, 0U, kDepthAspect);
  const Rc<SwvkImageView>  Stencil =
    (Aspects & kStencilAspect) != 0U
      ? createView(*Image, VK_IMAGE_USAGE_SAMPLED_BIT, 0U, kStencilAspect)
      : Rc<SwvkImageView>();

  const SwvkMetaImageToBufferCopy Meta = objects.getPipeline(SwvkMetaImageToBufferCopy::Key{
   .srcViewType = Depth->info().viewType, .srcFormat = format.packed, .dstFormat = format.texel});

  SwvkMetaImageToBufferCopy::Args args;
  args.dstExtent    = kBufferLayout;
  args.srcOffset    = offsetOf(kPart);
  args.srcExtent    = extentOf(kPart);

  VkExtent3D groups = util::computeBlockCount(args.srcExtent, Meta.workgroupSize);
  groups.depth      = groups.depth * kCopyLayers;

  recorder.use(dakt::array{SwvkResourceAccess(*Depth, kCompute, kRead, false),
                           SwvkResourceAccess(*Texels, kCompute, kWrite)});
  list.cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, Meta.pipeline);
  list.bindResources(
    Cmd::kExecBuffer,
    Meta.layout,
    dakt::array{descriptorOf(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, Texels->getDescriptor(false)),
                descriptorOf(Depth),
                descriptorOf(Stencil)},
    bytesOf(args));
  list.cmdDispatch(Cmd::kExecBuffer, groups.width, groups.height, groups.depth);
  recorder.run();

  usize wrong   = 0U;
  usize inexact = 0U;

  for (uint32t layer = 0U; layer < kCopyLayers; layer++) {
    for (uint32t y = 0U; y < kBufferLayout.height; y++) {
      for (uint32t x = 0U; x < kBufferLayout.width; x++) {
        const auto               Right = expectedTexel(format.packed, x, y, layer);

        dakt::array<uint32t, 2U> found = {};
        dakt::memcpy(found.data(),
                     &contents<dakt::byte>(*Buffer)[texelIndex(x, y, layer) * format.size],
                     format.size);

        // The shader of the test divides, and the shader of the copy multiplies and does not round
        inexact += found != Right ? 1U : 0U;
        wrong   += isTexel(format.packed, found, Right) ? 0U : 1U;
      }
    }
  }

  checker.check(wrong == 0U, "packed data in a buffer");

  if (inexact != 0U) {
    dakt::cout
      << "  depth of format "
      << static_cast<uint32t>(format.packed)
      << " is not exact for "
      << inexact
      << " texels\n";
  }
}

/// @brief Copies from a render target within its render pass, as @c copyImageInline does
void checkInputAttachment(test::Checker& checker, Recorder& recorder, VkFormat srcFormat) {
  constexpr float  kTolerance = 2.0F / kMaxByte;

  SwvkDevice&      device     = recorder.device();
  SwvkCommandList& list       = recorder.list();

  if (device.features().khrDynamicRenderingLocalRead.dynamicRenderingLocalRead
      == VK_FALSE
      || device.features().khrMaintenance10.maintenance10
      == VK_FALSE) {
    dakt::cout << "  the device cannot read render targets within a render pass\n";
    return;
  }

  SwvkMetaCopyObjects objects(&device);
  const Rc<SwvkImage> Src =
    createImage(device, {.format = srcFormat, .usage = VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT});
  const Rc<SwvkImage> Dst = createFilled(recorder, {.usage = VK_IMAGE_USAGE_STORAGE_BIT});

  if (!Src->hasUnifiedLayout() || !Dst->hasUnifiedLayout()) {
    dakt::cout << "  the device has no unified image layouts\n";
    return;
  }

  SwvkImageViewKey key                     = createTarget(*Src)->info();
  key.viewType                             = VK_IMAGE_VIEW_TYPE_2D;
  const Rc<SwvkImageView> From             = Src->createView(key);

  key                                      = createView(*Dst, VK_IMAGE_USAGE_STORAGE_BIT)->info();
  key.viewType                             = VK_IMAGE_VIEW_TYPE_2D;
  const Rc<SwvkImageView>               To = Dst->createView(key);

  SwvkMetaInputAttachmentImageCopy::Key metaKey;
  metaKey.srcViewType                         = VK_IMAGE_VIEW_TYPE_2D;
  metaKey.dstViewType                         = VK_IMAGE_VIEW_TYPE_2D;
  metaKey.dstFormat                           = kColor;
  metaKey.colorFormats[0U]                    = srcFormat;
  const SwvkMetaInputAttachmentImageCopy Meta = objects.getPipeline(metaKey);

  const SwvkPipelineLayout*              pFill =
    device.createBuiltInPipelineLayout({}, kGraphics, sizeof(FillArgs), {});
  VkPipeline Fill = createFill(device, pFill, Src->info(), VK_IMAGE_ASPECT_COLOR_BIT);
  recorder.keep(Fill);

  recorder.use(dakt::array{targetAccess(*From), SwvkResourceAccess(*To, kFragment, kWrite, false)});
  beginPass(recorder,
            From,
            wholeArea(Src->info().extent),
            {.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .clearValue = {}});

  const FillArgs Args;
  list.cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Fill);
  list.bindResources(Cmd::kExecBuffer, pFill, {}, bytesOf(Args));
  list.cmdDraw(3U, 1U, 0U, 0U);

  auto barrier         = structOf<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
  barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  barrier.srcAccessMask =
    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
  barrier.dstStageMask       = kFragment;
  barrier.dstAccessMask      = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
  barrier.oldLayout          = From->getLayout();
  barrier.newLayout          = From->getLayout();
  barrier.image              = Src->handle();
  barrier.subresourceRange   = From->imageSubresources();

  auto dependency            = structOf<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  dependency.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
  dependency.imageMemoryBarrierCount = 1U;
  dependency.pImageMemoryBarriers    = &barrier;
  list.cmdPipelineBarrier(Cmd::kExecBuffer, dependency);

  const VkRect2D Source = {.offset = kSourceOffset, .extent = kPart.extent};
  list.cmdSetViewport(dakt::array{
   VkViewport{.x        = static_cast<float>(Source.offset.x),
              .y        = static_cast<float>(Source.offset.y),
              .width    = static_cast<float>(Source.extent.width),
              .height   = static_cast<float>(Source.extent.height),
              .minDepth = 0.0F,
              .maxDepth = 1.0F}
  });
  list.cmdSetScissor(dakt::array{Source});

  SwvkMetaInputAttachmentImageCopy::Args copyArgs;
  copyArgs.srcOffset = kSourceOffset;
  copyArgs.dstOffset = kPart.offset;

  list.cmdBindPipeline(Cmd::kExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, Meta.pipeline);
  list.bindResources(
    Cmd::kExecBuffer,
    Meta.layout,
    dakt::array{descriptorOf(VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, From->getDescriptor()),
                descriptorOf(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, To->getDescriptor())},
    {});
  list.bindResources(Cmd::kExecBuffer, Meta.layout, {}, bytesOf(copyArgs));
  list.cmdDraw(3U, 1U, 0U, 1U);

  dakt::swap(barrier.srcStageMask, barrier.dstStageMask);
  dakt::swap(barrier.srcAccessMask, barrier.dstAccessMask);
  list.cmdPipelineBarrier(Cmd::kExecBuffer, dependency);
  list.cmdEndRendering(Cmd::kExecBuffer);

  const Pixels Result = read(recorder, *Dst, VK_IMAGE_ASPECT_COLOR_BIT);
  recorder.run();

  // The bits are copied, so an sRGB image gives what its encoded values are
  const auto Encode = [srcFormat](float value) -> float {
    constexpr float kLimit    = 0.0031308F;
    constexpr float kFactor   = 12.92F;
    constexpr float kScale    = 1.055F;
    constexpr float kOffset   = 0.055F;
    constexpr float kExponent = 2.4F;

    if (srcFormat != VK_FORMAT_R8G8B8A8_SRGB) {
      return value;
    }

    return value <= kLimit ? value * kFactor
                           : (kScale * dakt::pow(value, 1.0F / kExponent)) - kOffset;
  };

  checker.check(matches(Result,
                        kTolerance,
                        4U,
                        [&](uint32t x, uint32t y, uint32t /*layer*/, uint32t /*sample*/) -> Color {
                          if (!isInside(kPart, x, y)) {
                            return colorAt(x, y);
                          }

                          const Color Value = colorAt(sourceX(x), sourceY(y));
                          return {
                           Encode(Value[0U]), Encode(Value[1U]), Encode(Value[2U]), Value[3U]};
                        }),
                "a copy out of a render pass");
}

// Resolves

/// @returns What a resolve mode makes of the samples of a pixel
auto resolveCode(VkResolveModeFlagBits mode, uint32t x, uint32t y, uint32t layer, uint32t samples)
  -> float {
  dakt::vector<uint32t> codes(samples);

  for (uint32t i = 0U; i < samples; i++) {
    codes[i] = codeAt(x, y, layer, i);
  }

  switch (mode) {
    case VK_RESOLVE_MODE_MIN_BIT: return static_cast<float>(dakt::ranges::min(codes));
    case VK_RESOLVE_MODE_MAX_BIT: return static_cast<float>(dakt::ranges::max(codes));
    case VK_RESOLVE_MODE_AVERAGE_BIT:
      return static_cast<float>(dakt::accumulate(codes.begin(), codes.end(), 0U))
             / static_cast<float>(samples);
    default: return static_cast<float>(codes[0U]);
  }
}

/// @brief Resolves a part of an image to another place, as @c resolveImageFb does
void checkResolve(test::Checker&        checker,
                  Recorder&             recorder,
                  VkFormat              format,
                  VkSampleCountFlagBits samples,
                  VkResolveModeFlagBits mode,
                  VkResolveModeFlagBits modeStencil) {
  constexpr uint32t        kLayers = 2U;

  SwvkMetaResolveObjects   objects(&recorder.device());
  const VkImageAspectFlags All = aspectsOf(format);

  const Rc<SwvkImage>      Src =
    createFilled(recorder, {.format = format, .layers = kLayers, .samples = samples});
  const Rc<SwvkImage>        Dst = createFilled(recorder, {.format = format, .layers = kLayers});

  const SwvkMetaResolveViews Views(*Dst,
                                   layersOf(*Dst, All),
                                   format,
                                   *Src,
                                   layersOf(*Src, All),
                                   format,
                                   VK_SHADER_STAGE_FRAGMENT_BIT);

  VkImageAspectFlags         written  = 0U;
  written                            |= mode != VK_RESOLVE_MODE_NONE ? All & ~kStencilAspect : 0U;
  written                            |= modeStencil != VK_RESOLVE_MODE_NONE ? kStencilAspect : 0U;

  recorder.use(dakt::array{targetAccess(*Views.dstView),
                           SwvkResourceAccess(*Views.srcView, kFragment, kRead, false)});
  beginPass(recorder, Views.dstView, kPart, loadFor(written));

  SwvkMetaResolve::Args args;
  args.srcOffset = kSourceOffset;
  args.extent    = kPart.extent;

  drawAspects(recorder,
              written,
              dakt::array{descriptorOf(Views.srcView), descriptorOf(Views.srcStencilView)},
              args,
              &SwvkMetaResolve::Args::layer,
              kLayers,
              1U,
              [&](VkImageAspectFlags drawn, VkBool32 bitwise) -> SwvkMetaResolve {
                const bool bMain    = (drawn & ~kStencilAspect) != 0U;
                const bool bStencil = (drawn & kStencilAspect) != 0U;
                return objects.getPipeline(
                  {.viewType       = Views.dstView->info().viewType,
                   .format         = format,
                   .samples        = samples,
                   .mode           = bMain ? mode : VK_RESOLVE_MODE_NONE,
                   .modeStencil    = bStencil ? modeStencil : VK_RESOLVE_MODE_NONE,
                   .bitwiseStencil = bitwise});
              });
  recorder.list().cmdEndRendering(Cmd::kExecBuffer);

  const auto Results = readAspects(recorder, *Dst);

  recorder.run();

  for (const auto& [aspect, pixels] : Results) {
    const bool                  bStencil = aspect == VK_IMAGE_ASPECT_STENCIL_BIT;
    const VkResolveModeFlagBits Used     = bStencil ? modeStencil : mode;

    checkPart(checker,
              pixels,
              aspect,
              bStencil ? 0.0F : kRounding,
              "a resolved image",
              [&](uint32t x, uint32t y, uint32t layer, uint32t /*sample*/) -> float {
                return Used == VK_RESOLVE_MODE_NONE
                         ? static_cast<float>(codeAt(x, y, layer))
                         : resolveCode(
                             Used, sourceX(x), sourceY(y), layer, static_cast<uint32t>(samples));
              });
  }
}

// Everything together

constexpr auto kSampleCounts = dakt::to_array<VkSampleCountFlagBits>(
  {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_2_BIT, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_8_BIT});

constexpr auto kTargetFormats = dakt::to_array<VkFormat>({
 VK_FORMAT_R8G8B8A8_UNORM,
 VK_FORMAT_B8G8R8A8_UNORM,
 VK_FORMAT_B8G8R8A8_SRGB,
 VK_FORMAT_A2R10G10B10_UNORM_PACK32,
 VK_FORMAT_R16_SFLOAT,
 VK_FORMAT_R16G16B16A16_SFLOAT,
 VK_FORMAT_R32_SFLOAT,
 VK_FORMAT_D16_UNORM,
 VK_FORMAT_D32_SFLOAT,
 VK_FORMAT_D24_UNORM_S8_UINT,
 VK_FORMAT_D32_SFLOAT_S8_UINT,
});

constexpr auto kResolveModes  = dakt::to_array<VkResolveModeFlagBits>({
 VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
 VK_RESOLVE_MODE_MIN_BIT,
 VK_RESOLVE_MODE_MAX_BIT,
 VK_RESOLVE_MODE_AVERAGE_BIT,
});

/// @brief Creates pipelines for keys that nothing is drawn with
void checkPipelines(test::Checker& checker, SwvkDevice& device) {
  SwvkMetaClearObjects   clear(&device);
  SwvkMetaBlitObjects    blit(&device);
  SwvkMetaCopyObjects    copy(&device);
  SwvkMetaResolveObjects resolve(&device);

  const VkBool32         Bitwise =
    device.features().extShaderStencilExport != VK_FALSE ? VK_FALSE : VK_TRUE;
  uint32t    count   = 0U;
  bool       isValid = true;

  const auto Add     = [&](const auto& meta) -> void {
    isValid  = isValid && meta.pipeline != VK_NULL_HANDLE && meta.layout != nullptr;
    count   += 1U;
  };

  for (const VkFormat Format : kTargetFormats) {
    const VkImageAspectFlags Aspects = aspectsOf(Format);

    for (const VkImageViewType View : {VK_IMAGE_VIEW_TYPE_1D,
                                       VK_IMAGE_VIEW_TYPE_1D_ARRAY,
                                       VK_IMAGE_VIEW_TYPE_2D,
                                       VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                       VK_IMAGE_VIEW_TYPE_3D}) {
      if (!isDepthFormat(Format)) {
        Add(clear.getPipeline({.viewType = View, .format = Format}));
      }

      for (const VkSampleCountFlagBits Samples : kSampleCounts) {
        Add(blit.getPipeline({.srcViewType = View, .dstFormat = Format, .dstSamples = Samples}));
      }

      const bool bStencil = (Aspects & kStencilAspect) != 0U;
      Add(
        copy.getPipeline(SwvkMetaImageCopy::Key{.srcViewType = View,
                                                .dstFormat   = Format,
                                                .dstAspects  = bStencil ? kStencilAspect : Aspects,
                                                .bitwiseStencil = bStencil ? Bitwise : VK_FALSE}));
    }

    for (const VkSampleCountFlagBits Samples : dakt::span(kSampleCounts).subspan(1U)) {
      for (const auto Mode : {SwvkMetaBlitResolveMode::kFilterNearest,
                              SwvkMetaBlitResolveMode::kFilterLinear,
                              SwvkMetaBlitResolveMode::kResolveAverage}) {
        Add(blit.getPipeline({.srcViewType = VK_IMAGE_VIEW_TYPE_2D,
                              .dstFormat   = Format,
                              .srcSamples  = Samples,
                              .resolveMode = Mode}));
      }

      for (const VkResolveModeFlagBits Mode : kResolveModes) {
        Add(resolve.getPipeline(
          {.viewType = VK_IMAGE_VIEW_TYPE_2D, .format = Format, .samples = Samples, .mode = Mode}));
      }
    }
  }

  checker.check(isValid, "pipelines for all formats, view types and sample counts");
  dakt::cout << "  " << count << " pipelines\n";
}

void checkClears(test::Checker& checker, Recorder& recorder) {
  constexpr VkImageUsageFlags kStorage = VK_IMAGE_USAGE_STORAGE_BIT;
  constexpr VkExtent3D        kVolume  = {.width = kWidth, .height = kHeight, .depth = 5U};

  checkComputeClear(checker, recorder, {.layers = 3U, .usage = kStorage});
  checkComputeClear(checker, recorder, {.format = VK_FORMAT_R32_UINT, .usage = kStorage});
  checkComputeClear(
    checker, recorder, {.extent = kVolume, .type = VK_IMAGE_TYPE_3D, .usage = kStorage});

  checkRenderPassClear(checker, recorder, kColor, VK_IMAGE_ASPECT_COLOR_BIT);

  for (const VkImageAspectFlags Aspects : {kDepthAspect, kStencilAspect, kDepthStencil}) {
    checkRenderPassClear(checker, recorder, VK_FORMAT_D24_UNORM_S8_UINT, Aspects);
    checkRenderPassClear(checker, recorder, VK_FORMAT_D32_SFLOAT_S8_UINT, Aspects);
  }
}

void checkBlits(test::Checker& checker, Recorder& recorder) {
  for (const VkFilter Filter : {VK_FILTER_NEAREST, VK_FILTER_LINEAR}) {
    checkBlit(checker, recorder, Filter, false);
    checkBlit(checker, recorder, Filter, true);

    for (const SampleGrid& grid : kGrids) {
      checkMultisampledBlit(checker, recorder, grid, Filter);
    }
  }

  checkResolvingBlit(checker, recorder, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_1_BIT);
  checkResolvingBlit(checker, recorder, VK_SAMPLE_COUNT_8_BIT, VK_SAMPLE_COUNT_2_BIT);
  checkResolvingBlit(checker, recorder, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_4_BIT);
  checkResolvingBlit(checker, recorder, VK_SAMPLE_COUNT_2_BIT, VK_SAMPLE_COUNT_8_BIT);
}

void checkMipMaps(test::Checker& checker, Recorder& recorder) {
  constexpr VkExtent3D kSquare = {.width = 128U, .height = 128U, .depth = 1U};
  constexpr VkExtent3D kVolume = {.width = 32U, .height = 16U, .depth = 8U};
  // Too large for one dispatch
  constexpr VkExtent3D kLong   = {.width = 8'192U, .height = 16U, .depth = 1U};

  checkDrawnMipMaps(checker,
                    recorder,
                    {.extent = kSquare, .layers = 2U, .mips = util::computeMipLevelCount(kSquare)});
  checkDrawnMipMaps(
    checker,
    recorder,
    {.extent = kVolume, .mips = util::computeMipLevelCount(kVolume), .type = VK_IMAGE_TYPE_3D});

  checkComputedMipMaps(
    checker,
    recorder,
    {.extent = kSquare, .layers = 2U, .mips = util::computeMipLevelCount(kSquare)});
  checkComputedMipMaps(checker, recorder, {.extent = kSquare, .layers = 1U, .mips = 4U});
  checkComputedMipMaps(
    checker, recorder, {.extent = kLong, .layers = 1U, .mips = util::computeMipLevelCount(kLong)});
}

void checkCopies(test::Checker& checker, Recorder& recorder) {
  constexpr VkFormat kD16   = VK_FORMAT_D16_UNORM;
  constexpr VkFormat kD32   = VK_FORMAT_D32_SFLOAT;
  constexpr VkFormat kD24S8 = VK_FORMAT_D24_UNORM_S8_UINT;
  constexpr VkFormat kD32S8 = VK_FORMAT_D32_SFLOAT_S8_UINT;

  for (const VkSampleCountFlagBits Samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
    checkImageCopy(checker, recorder, VK_FORMAT_R32_SFLOAT, kD32, kDepthAspect, Samples);
    checkImageCopy(checker, recorder, kD32, VK_FORMAT_R32_SFLOAT, kDepthAspect, Samples);
    checkImageCopy(checker, recorder, VK_FORMAT_R16_UNORM, kD16, kDepthAspect, Samples);
    checkImageCopy(checker, recorder, kD16, VK_FORMAT_R16_UNORM, kDepthAspect, Samples);

    for (const VkImageAspectFlags Aspects : {kDepthAspect, kStencilAspect, kDepthStencil}) {
      checkImageCopy(checker, recorder, kD24S8, kD24S8, Aspects, Samples);
      checkImageCopy(checker, recorder, kD32S8, kD32S8, Aspects, Samples);
    }

    for (const PackedCase& format : kPackedCases) {
      checkBufferToImage(checker, recorder, format, Samples);
    }
  }

  for (const PackedCase& format : kPackedCases) {
    checkImageToBuffer(checker, recorder, format);
  }

  checkColorUpload(checker, recorder);
  checkInputAttachment(checker, recorder, kColor);
  checkInputAttachment(checker, recorder, VK_FORMAT_R8G8B8A8_SRGB);
}

void checkResolves(test::Checker& checker, Recorder& recorder) {
  constexpr VkFormat kDepth = VK_FORMAT_D32_SFLOAT_S8_UINT;

  for (const VkResolveModeFlagBits Mode : kResolveModes) {
    for (const VkSampleCountFlagBits Samples : dakt::span(kSampleCounts).subspan(1U)) {
      checkResolve(checker, recorder, kColor, Samples, Mode, VK_RESOLVE_MODE_NONE);
    }

    checkResolve(checker, recorder, kDepth, VK_SAMPLE_COUNT_4_BIT, Mode, VK_RESOLVE_MODE_NONE);

    if (Mode != VK_RESOLVE_MODE_AVERAGE_BIT) {
      checkResolve(checker, recorder, kDepth, VK_SAMPLE_COUNT_4_BIT, Mode, Mode);
      checkResolve(checker, recorder, kDepth, VK_SAMPLE_COUNT_4_BIT, VK_RESOLVE_MODE_NONE, Mode);
    }
  }
}

void checkAll(test::Checker& checker, const RealDevice& real) {
  Recorder recorder(real.device());
  checkClears(checker, recorder);
  checkBlits(checker, recorder);
  checkMipMaps(checker, recorder);
  checkCopies(checker, recorder);
  checkResolves(checker, recorder);
}

/// @brief Leaves out a barrier on purpose
/// @returns Whether the validation layer noticed, or nothing if there is no layer
auto detectsHazards(test::Checker& checker) -> dakt::optional<bool> {
  constexpr VkDeviceSize kSize = 1'024U;

  RealDevice             real(checker);
  bool                   found = false;

  {
    Recorder             recorder(real.device());
    const Rc<SwvkBuffer> Buffer = createBuffer(*real.device(), kSize, 0U);

    for (uint32t i = 0U; i < 2U; i++) {
      recorder.list().cmdFillBuffer(
        Cmd::kExecBuffer, Buffer->getSliceInfo().buffer, Buffer->getSliceInfo().offset, kSize, i);
    }

    recorder.run();

    for (const dakt::string& message : real.takeMessages()) {
      found = found || message.contains("SYNC-HAZARD-WRITE-AFTER-WRITE");
    }
  }

  const bool bValidated = real.isValidated();
  real.finish();
  return bValidated ? dakt::optional<bool>(found) : dakt::nullopt;
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    checkPipelines(checker, *real.device());
  });

  // Every access is checked against the barriers
  ::SetEnvironmentVariableA("VK_LAYER_VALIDATE_SYNC", "1");

  if (const auto Detected = detectsHazards(checker); Detected.has_value()) {
    checker.check(*Detected, "synchronization validation finds a missing barrier");
    dakt::cout << "synchronization validation is " << (*Detected ? "on\n" : "NOT on\n");
  }

  test::real::forEachModel(checker,
                           [&checker](const RealDevice& real) -> void { checkAll(checker, real); });
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
