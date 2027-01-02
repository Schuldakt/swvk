/// @file context_motion.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Methods of the context for DLAA: motion vectors, and images in files
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <array>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/barrier.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/context_helpers.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_motion.hxx>
#include <swtor-vk/motion_vectors.hxx>
#include <swtor-vk/object_motion.hxx>
#include <swtor-vk/objects.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// First bytes of a file with an image
constexpr dakt::string_view kDumpMagic = "SWVKIMG1";

/// @brief What follows the magic
struct DumpHeader {
    uint32t  width     = 0U;
    uint32t  height    = 0U;
    VkFormat format    = VK_FORMAT_UNDEFINED;
    uint32t  texelSize = 0U;
};

static_assert(dakt::endian::native == dakt::endian::little);

// How far the depth of a pixel can be from that of the object that it shows. Both come from the
// same numbers, but not in the same order, and the depth buffer rounds.

/// Eight steps of a depth buffer with 24 bits
constexpr float kDepthTolerance = 8.0F / 16'777'215.0F;
/// Part of a pixel by which the vertices can be off
constexpr float kSlopeTolerance = 0.05F;

/// @returns Whether an image has the size of the scene at least, and one sample per pixel
auto isSceneImage(const SwvkImageView& view, const dakt::array<uint32t, 2U>& extent) -> bool {
  const VkExtent3D Extent = view.mipLevelExtent(0U);

  return view.image()->info().sampleCount
         == VK_SAMPLE_COUNT_1_BIT
         && Extent.width
         >= extent[0U]
         && Extent.height
         >= extent[1U];
}

/// @returns A view of the first level and layer with one aspect
auto createLevelView(const SwvkImageView& view,
                     VkImageAspectFlags   aspect,
                     VkImageUsageFlagBits usage) -> Rc<SwvkImageView> {
  SwvkImageViewKey key = view.info();
  key.viewType         = VK_IMAGE_VIEW_TYPE_2D;
  key.usage            = usage;
  // The one that fits the usage
  key.layout           = VK_IMAGE_LAYOUT_UNDEFINED;
  key.aspects          = aspect;
  key.mipCount         = 1U;
  key.layerCount       = 1U;
  return view.image()->createView(key);
}

/// @returns Bytes per texel in a copy of one aspect, or 0 if that is not a format for files
auto getDumpTexelSize(VkFormat format) noexcept -> uint32t {
  constexpr VkExtent3D  kTexel     = {.width = 1U, .height = 1U, .depth = 1U};

  const SwvkFormatInfo& formatInfo = *lookupFormatInfo(format);

  if (formatInfo.flags.test(SwvkFormatFlag::kMultiPlane) || formatInfo.blockSize != kTexel) {
    return 0U;
  }

  switch (format) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D16_UNORM_S8_UINT  : return sizeof(uint16t);

    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D24_UNORM_S8_UINT  :
    case VK_FORMAT_D32_SFLOAT         :
    case VK_FORMAT_D32_SFLOAT_S8_UINT : return sizeof(uint32t);

    default                           : return static_cast<uint32t>(formatInfo.elementSize);
  }
}

/// @brief Clears the bits that Vulkan leaves undefined
void clearUnusedBits(VkFormat format, dakt::span<char> texels) {
  constexpr usize kUnusedByte = 3U;

  if (format != VK_FORMAT_D24_UNORM_S8_UINT && format != VK_FORMAT_X8_D24_UNORM_PACK32) {
    return;
  }

  for (usize i = kUnusedByte; i < texels.size(); i += sizeof(uint32t)) {
    texels[i] = '\0';
  }
}

/// @returns Whether everything was written
auto writeDump(const dakt::string& path, const DumpHeader& header, dakt::span<const char> texels)
  -> bool {
  const dakt::filesystem::path Path(str::toPath(path));

  if (Path.has_parent_path()) {
    // If this fails, so does the file
    dakt::error_code error;
    dakt::filesystem::create_directories(Path.parent_path(), error);
  }

  const auto     Header = dakt::bit_cast<dakt::array<char, sizeof(DumpHeader)>>(header);

  dakt::ofstream file(Path, dakt::ios::binary | dakt::ios::trunc);
  file.write(kDumpMagic.data(), static_cast<dakt::streamsize>(kDumpMagic.size()));
  file.write(Header.data(), static_cast<dakt::streamsize>(Header.size()));
  file.write(texels.data(), static_cast<dakt::streamsize>(texels.size()));
  file.close();
  return !file.fail();
}

} // namespace

void SwvkContext::computeMotionVectors(const Rc<SwvkImageView>&    motion,
                                       const Rc<SwvkImageView>&    depth,
                                       const SwvkMotionVectorInfo& info) {
  if (!isSceneImage(*motion, info.extent) || !isSceneImage(*depth, info.extent)) {
    Logger::error("SwvkContext: computeMotionVectors: Images do not have the size of the scene");
    return;
  }

  endRenderPass(true);
  unbindGraphicsPipeline();

  const Rc<SwvkImage> MotionImage(motion->image());
  const Rc<SwvkImage> DepthImage(depth->image());

  // The images keep their contents and their layout between commands
  SwvkImageUsageInfo motionUsage;
  motionUsage.usage  = VK_IMAGE_USAGE_STORAGE_BIT;
  motionUsage.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  motionUsage.access = VK_ACCESS_SHADER_WRITE_BIT;

  SwvkImageUsageInfo depthUsage;
  depthUsage.usage  = VK_IMAGE_USAGE_SAMPLED_BIT;
  depthUsage.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  depthUsage.access = VK_ACCESS_SHADER_READ_BIT;

  if (!ensureImageCompatibility(MotionImage, motionUsage)
      || !ensureImageCompatibility(DepthImage, depthUsage)) {
    Logger::error("SwvkContext: computeMotionVectors: Images not supported");
    return;
  }

  const Rc<SwvkImageView> MotionView =
    createLevelView(*motion, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_USAGE_STORAGE_BIT);
  const Rc<SwvkImageView> DepthView =
    createLevelView(*depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_USAGE_SAMPLED_BIT);

  // Depth and stencil change their layout together
  VkImageSubresourceRange depthRange = DepthView->imageSubresources();
  depthRange.aspectMask              = DepthImage->formatInfo()->aspectMask;

  const VkExtent3D MotionExtent      = MotionView->mipLevelExtent(0U);
  const bool       bWritesAll =
    MotionExtent.width == info.extent[0U] && MotionExtent.height == info.extent[1U];

  const dakt::array Batch = {
   SwvkResourceAccess(
     *MotionView, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, bWritesAll),
   SwvkResourceAccess(*DepthImage,
                      depthRange,
                      DepthView->getLayout(),
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_READ_BIT,
                      false),
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

  SharedHelpers::beginLabel(*this,
                            kMetaOpLabelColor,
                            "Motion vectors",
                            {MotionImage->info().debugName, DepthImage->info().debugName});

  dakt::array<SwvkDescriptorWrite, 2U> descriptors;
  descriptors[0U].descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  descriptors[0U].descriptor         = MotionView->getDescriptor();
  descriptors[1U].descriptorType     = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  descriptors[1U].descriptor         = DepthView->getDescriptor();

  const SwvkMetaMotionObjects& meta  = m_common->metaMotion();
  constexpr uint32t            kSize = SwvkMetaMotionObjects::kGroupSize;

  m_cmd->cmdBindPipeline(
    SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, meta.pipeline());
  m_cmd->bindResources(
    SwvkCmdBuffer::kExecBuffer, meta.layout(), descriptors, dakt::as_bytes(dakt::span(&info, 1U)));
  m_cmd->cmdDispatch(SwvkCmdBuffer::kExecBuffer,
                     (info.extent[0U] + kSize - 1U) / kSize,
                     (info.extent[1U] + kSize - 1U) / kSize,
                     1U);

  SharedHelpers::endLabel(*this);
}

void SwvkContext::prepareObjectMotion() const {
  m_common->metaMotion().prepareObjects();
}

void SwvkContext::drawObjectMotion(const Rc<SwvkImageView>&    motion,
                                   const Rc<SwvkImageView>&    depth,
                                   const SwvkObjectMotionInfo& info) {
  if (info.draws.empty()
      || info.current
      == nullptr
      || info.previous
      == nullptr
      || !m_common->metaMotion().hasObjects()) {
    return;
  }

  const dakt::array Extent = {info.extent.width, info.extent.height};

  if (!isSceneImage(*motion, Extent)
      || !isSceneImage(*depth, Extent)
      || motion->image()->info().format
      != SwvkMetaMotionObjects::kObjectFormat) {
    Logger::error("SwvkContext: drawObjectMotion: Images do not fit");
    return;
  }

  endRenderPass(true);
  unbindGraphicsPipeline();

  const Rc<SwvkImage> MotionImage(motion->image());
  const Rc<SwvkImage> DepthImage(depth->image());

  SwvkImageUsageInfo  motionUsage;
  motionUsage.usage  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  motionUsage.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  motionUsage.access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

  SwvkImageUsageInfo depthUsage;
  depthUsage.usage  = VK_IMAGE_USAGE_SAMPLED_BIT;
  depthUsage.stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  depthUsage.access = VK_ACCESS_SHADER_READ_BIT;

  if (!ensureImageCompatibility(MotionImage, motionUsage)
      || !ensureImageCompatibility(DepthImage, depthUsage)) {
    Logger::error("SwvkContext: drawObjectMotion: Images not supported");
    return;
  }

  const Rc<SwvkImageView> MotionView =
    createLevelView(*motion, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  const Rc<SwvkImageView> DepthView =
    createLevelView(*depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_USAGE_SAMPLED_BIT);

  syncObjectMotion(*MotionView, *DepthView, info);

  SharedHelpers::beginLabel(*this,
                            kMetaOpLabelColor,
                            "Object motion",
                            {MotionImage->info().debugName, DepthImage->info().debugName});

  SwvkViewAttachments attachments = makeViewAttachments(*MotionView);
  attachments.main.loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;

  const VkRect2D Area             = {.offset = {}, .extent = info.extent};
  SharedHelpers::beginRendering(*this, *MotionView, Area, 1U, attachments);
  recordObjectMotion(*DepthView, info);
  m_cmd->cmdEndRendering(SwvkCmdBuffer::kExecBuffer);

  SharedHelpers::endLabel(*this);
}

void SwvkContext::syncObjectMotion(SwvkImageView&              motion,
                                   SwvkImageView&              depth,
                                   const SwvkObjectMotionInfo& info) {
  // Depth and stencil change their layout together
  VkImageSubresourceRange depthRange = depth.imageSubresources();
  depthRange.aspectMask              = depth.image()->formatInfo()->aspectMask;

  dakt::vector<SwvkResourceAccess> batch;
  // Two buffers for each object, and what all have in common
  batch.reserve((info.draws.size() * 2U) + 4U);
  batch.emplace_back(motion,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                     false);
  batch.emplace_back(*depth.image(),
                     depthRange,
                     depth.getLayout(),
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                     VK_ACCESS_2_SHADER_READ_BIT,
                     false);

  for (const Rc<SwvkBuffer>& rows : {info.current, info.previous}) {
    batch.emplace_back(*rows,
                       0U,
                       rows->info().size,
                       VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
                       VK_ACCESS_2_SHADER_READ_BIT);
  }

  for (const SwvkObjectMotionDraw& draw : info.draws) {
    batch.emplace_back(*draw.vertices,
                       0U,
                       draw.vertices->info().size,
                       VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT,
                       VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT);
    batch.emplace_back(*draw.indices,
                       0U,
                       draw.indices->info().size,
                       VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT,
                       VK_ACCESS_2_INDEX_READ_BIT);
  }

  syncResources(SwvkCmdBuffer::kExecBuffer, batch);
}

void SwvkContext::recordObjectMotion(SwvkImageView& depth, const SwvkObjectMotionInfo& info) const {
  // Direct3D 9 has the center of a pixel at a whole number
  constexpr float              kPixelCenter = 0.5F;
  constexpr float              kHalf        = 0.5F;

  const SwvkMetaMotionObjects& meta         = m_common->metaMotion();
  const auto                   Width        = static_cast<float>(info.extent.width);
  const auto                   Height       = static_cast<float>(info.extent.height);

  // As the scene was drawn: up is up, and the jitter moves it
  const VkViewport Viewport                 = {
   .x        = kPixelCenter + info.jitter[0U],
   .y        = Height + kPixelCenter + info.jitter[1U],
   .width    = Width,
   .height   = -Height,
   .minDepth = 0.0F,
   .maxDepth = 1.0F,
  };
  m_cmd->cmdSetViewport(dakt::span(&Viewport, 1U));

  dakt::array<SwvkDescriptorWrite, 3U> descriptors;
  descriptors[0U].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  descriptors[0U].buffer         = info.current->getSliceInfo();
  descriptors[1U].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  descriptors[1U].buffer         = info.previous->getSliceInfo();
  descriptors[2U].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  descriptors[2U].descriptor     = depth.getDescriptor();
  m_cmd->bindResources(SwvkCmdBuffer::kExecBuffer, meta.objectLayout(), descriptors, {});

  SwvkObjectMotionArgs args = {
   .rows           = {},
   .center         = {(Width * kHalf) + Viewport.x, (Height * -kHalf) + Viewport.y},
   .halfExtent     = {Width * kHalf, Height * kHalf},
   .tolerance      = kDepthTolerance,
   .slopeTolerance = kSlopeTolerance,
  };

  bool isBound   = false;
  bool isSkinned = false;

  for (const SwvkObjectMotionDraw& draw : info.draws) {
    if (!isBound || draw.isSkinned != isSkinned) {
      isBound   = true;
      isSkinned = draw.isSkinned;
      m_cmd->cmdBindPipeline(SwvkCmdBuffer::kExecBuffer,
                             VK_PIPELINE_BIND_POINT_GRAPHICS,
                             meta.objectPipeline(isSkinned));
    }

    const SwvkResourceBufferInfo Vertices = draw.vertices->getSliceInfo();
    const SwvkResourceBufferInfo Indices  = draw.indices->getSliceInfo();
    const VkDeviceSize           First    = Vertices.offset + draw.vertexOffset;
    const VkDeviceSize           Size     = Vertices.size - draw.vertexOffset;

    const dakt::array            Buffers  = {Vertices.buffer, Vertices.buffer, Vertices.buffer};
    const dakt::array Offsets = {First, First + draw.weightOffset, First + draw.boneOffset};
    const dakt::array Sizes   = {Size, Size - draw.weightOffset, Size - draw.boneOffset};
    const dakt::array Strides = {VkDeviceSize{draw.vertexStride},
                                 VkDeviceSize{draw.vertexStride},
                                 VkDeviceSize{draw.vertexStride}};
    const usize       Count   = draw.isSkinned ? Buffers.size() : 1U;

    m_cmd->cmdBindVertexBuffers(0U,
                                dakt::span(Buffers).first(Count),
                                dakt::span(Offsets).first(Count),
                                dakt::span(Sizes).first(Count),
                                dakt::span(Strides).first(Count));
    m_cmd->cmdBindIndexBuffer2(Indices.buffer, Indices.offset, Indices.size, VK_INDEX_TYPE_UINT16);
    m_cmd->cmdSetRasterizerState(draw.cullMode, VK_FRONT_FACE_CLOCKWISE);

    args.rows = draw.rows;
    m_cmd->bindResources(
      SwvkCmdBuffer::kExecBuffer, meta.objectLayout(), {}, dakt::as_bytes(dakt::span(&args, 1U)));
    m_cmd->cmdDrawIndexed(draw.indexCount, 1U, draw.firstIndex, draw.baseVertex, 0U);
  }
}

void SwvkContext::dumpImage(const Rc<SwvkImageView>& view, const dakt::string& path) {
  const Rc<SwvkImage> Image(view->image());
  const VkFormat      Format = Image->info().format;
  const VkExtent3D    Extent = view->mipLevelExtent(0U);

  const DumpHeader    Header = {
   .width     = Extent.width,
   .height    = Extent.height,
   .format    = Format,
   .texelSize = getDumpTexelSize(Format),
  };

  if (Header.texelSize == 0U || Image->info().sampleCount != VK_SAMPLE_COUNT_1_BIT) {
    Logger::error(str::format("SwvkContext: dumpImage: Cannot write an image of format ", Format));
    return;
  }

  endRenderPass(true);

  SwvkImageUsageInfo usage;
  usage.usage  = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  usage.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
  usage.access = VK_ACCESS_TRANSFER_READ_BIT;

  if (!ensureImageCompatibility(Image, usage)) {
    Logger::error("SwvkContext: dumpImage: Image not supported");
    return;
  }

  SwvkBufferCreateInfo bufferInfo;
  bufferInfo.size                  = VkDeviceSize{Extent.width} * Extent.height * Header.texelSize;
  bufferInfo.usage                 = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  bufferInfo.stages                = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT;
  bufferInfo.access                = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
  bufferInfo.debugName             = "Image for a file";

  const Rc<SwvkBuffer>     Buffer  = m_device->createBuffer(bufferInfo,
                                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                              | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                              | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);

  const VkImageAspectFlags Aspects = Image->formatInfo()->aspectMask;
  VkImageSubresourceLayers layers  = vk::pickSubresourceLayers(view->imageSubresources(), 0U);
  layers.layerCount                = 1U;
  layers.aspectMask =
    (Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U ? VK_IMAGE_ASPECT_DEPTH_BIT : Aspects;

  const VkImageLayout Layout = Image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

  const dakt::array   Batch  = {
   SwvkResourceAccess(*Buffer,
                      0U,
                      bufferInfo.size,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT),
   SwvkResourceAccess(*Image,
                      barrierRange(*Image, layers),
                      Layout,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_READ_BIT,
                      false),
  };
  syncResources(SwvkCmdBuffer::kExecBuffer, Batch);

  // Without a row length, rows have no gaps
  auto region         = vk::makeStruct<VkBufferImageCopy2>(VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2);
  region.bufferOffset = Buffer->getSliceInfo().offset;
  region.imageSubresource = layers;
  region.imageExtent      = {.width = Extent.width, .height = Extent.height, .depth = 1U};

  auto copyInfo =
    vk::makeStruct<VkCopyImageToBufferInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2);
  copyInfo.srcImage       = Image->handle();
  copyInfo.srcImageLayout = Layout;
  copyInfo.dstBuffer      = Buffer->getSliceInfo().buffer;
  copyInfo.regionCount    = 1U;
  copyInfo.pRegions       = &region;
  m_cmd->cmdCopyImageToBuffer(SwvkCmdBuffer::kExecBuffer, copyInfo);

  // The buffer is made available to the host at the end of the command list
  flushCommandList(nullptr, 0U);
  m_device->waitForResource(*Buffer, SwvkAccess::kWrite);

  if (m_device->getDeviceStatus() != VK_SUCCESS) {
    Logger::error("SwvkContext: dumpImage: The device is lost");
    return;
  }

  dakt::vector<char> texels(bufferInfo.size);
  dakt::memcpy(texels.data(), Buffer->mapPtr(0U), texels.size());
  clearUnusedBits(Format, texels);

  if (!writeDump(path, Header, texels)) {
    Logger::error(str::format("SwvkContext: dumpImage: Failed to write ", path));
  }
}

DAKTLIB_END_NAMESPACE_SWVK
