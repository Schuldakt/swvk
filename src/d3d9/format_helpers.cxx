/// @file format_helpers.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Converts texture data that no Vulkan format can hold with compute shaders
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <span>
#include <utility>

#include <d3d9/format.hxx>
#include <d3d9/format_helpers.hxx>
#include <d3d9/shaders/convert_a2w10v10u10_comp.hxx>
#include <d3d9/shaders/convert_l6v5u5_comp.hxx>
#include <d3d9/shaders/convert_nv12_comp.hxx>
#include <d3d9/shaders/convert_w11v11u10_comp.hxx>
#include <d3d9/shaders/convert_x8l8v8u8_comp.hxx>
#include <d3d9/shaders/convert_yuy2_uyvy_comp.hxx>
#include <d3d9/shaders/convert_yv12_comp.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/util.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief How a shader reads its data
struct SourceLayout {
    /// Format of the texel buffer
    VkFormat format = VK_FORMAT_UNDEFINED;
    /// Number of pixels that one invocation writes
    uint32t pixels  = 1U;
};

/// @brief A shader and the value of its specialization constant
struct ConversionShader {
    dakt::span<const uint32t> code;
    uint32t                   specConstant = 0U;
    SourceLayout              source;
};

/// @returns The shader for a format, without code if there is none
auto getShader(D3D9ConversionFormat format) noexcept -> ConversionShader {
  constexpr SourceLayout kPairs32  = {.format = VK_FORMAT_R32_UINT, .pixels = 2U};
  constexpr SourceLayout kPairs16  = {.format = VK_FORMAT_R16_UINT, .pixels = 2U};
  constexpr SourceLayout kTexels32 = {.format = VK_FORMAT_R32_UINT, .pixels = 1U};
  constexpr SourceLayout kTexels16 = {.format = VK_FORMAT_R16_UINT, .pixels = 1U};
  constexpr SourceLayout kTexels8  = {.format = VK_FORMAT_R8_UINT, .pixels = 1U};

  switch (format) {
    case D3D9ConversionFormat::kYuy2:
      return {.code = shaders::kD3d9ConvertYuy2UyvyComp, .specConstant = 0U, .source = kPairs32};
    case D3D9ConversionFormat::kUyvy:
      return {.code = shaders::kD3d9ConvertYuy2UyvyComp, .specConstant = 1U, .source = kPairs32};
    case D3D9ConversionFormat::kNv12:
      return {.code = shaders::kD3d9ConvertNv12Comp, .source = kPairs16};
    case D3D9ConversionFormat::kYv12:
      return {.code = shaders::kD3d9ConvertYv12Comp, .source = kTexels8};
    case D3D9ConversionFormat::kL6V5U5:
      return {.code = shaders::kD3d9ConvertL6v5u5Comp, .source = kTexels16};
    case D3D9ConversionFormat::kX8L8V8U8:
      return {.code = shaders::kD3d9ConvertX8l8v8u8Comp, .source = kTexels32};
    case D3D9ConversionFormat::kA2W10V10U10:
      return {.code = shaders::kD3d9ConvertA2w10v10u10Comp, .source = kTexels32};
    case D3D9ConversionFormat::kW11V11U10:
      return {.code = shaders::kD3d9ConvertW11v11u10Comp, .source = kTexels32};
    default: return {};
  }
}

auto createLayout(SwvkDevice& device) -> const SwvkPipelineLayout* {
  const dakt::array<SwvkDescriptorSetLayoutBinding, 2U> Bindings = {
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT),
   SwvkDescriptorSetLayoutBinding(
     VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1U, VK_SHADER_STAGE_COMPUTE_BIT),
  };

  return device.createBuiltInPipelineLayout(
    {}, VK_SHADER_STAGE_COMPUTE_BIT, sizeof(VkExtent2D), Bindings);
}

auto createPipeline(SwvkDevice&               device,
                    const SwvkPipelineLayout* layout,
                    const ConversionShader&   shader) -> VkPipeline {
  const VkSpecializationMapEntry SpecEntry = {
   .constantID = 0U,
   .offset     = 0U,
   .size       = sizeof(shader.specConstant),
  };
  const VkSpecializationInfo SpecInfo = {
   .mapEntryCount = 1U,
   .pMapEntries   = &SpecEntry,
   .dataSize      = sizeof(shader.specConstant),
   .pData         = &shader.specConstant,
  };

  return device.createBuiltInComputePipeline(layout,
                                             util::SwvkBuiltInShaderStage(shader.code, &SpecInfo));
}

} // namespace

D3D9FormatHelper::D3D9FormatHelper(Rc<SwvkDevice> device) noexcept
    : m_device(dakt::move(device)) {
}

D3D9FormatHelper::~D3D9FormatHelper() {
  for (const VkPipeline Pipeline : m_pipelines) {
    if (Pipeline != VK_NULL_HANDLE) {
      m_device->vkd()->vkDestroyPipeline(m_device->handle(), Pipeline, nullptr);
    }
  }
}

auto D3D9FormatHelper::prepare(D3D9ConversionFormat format) -> bool {
  VkPipeline& pipeline = m_pipelines[static_cast<usize>(format)];

  if (pipeline != VK_NULL_HANDLE) [[likely]] {
    return true;
  }

  const ConversionShader Shader = getShader(format);

  if (Shader.code.empty()) [[unlikely]] {
    Logger::warn("Unimplemented format conversion");
    return false;
  }

  try {
    if (m_layout == nullptr) {
      m_layout = createLayout(*m_device);
    }

    pipeline = createPipeline(*m_device, m_layout, Shader);
    return true;
  } catch (const SwvkError& e) {
    Logger::error(e.msg());
    return false;
  }
}

void D3D9FormatHelper::convertFormat(SwvkCommandList&                cmdList,
                                     const D3D9ConversionFormatInfo& conversionFormat,
                                     const Rc<SwvkImage>&            dstImage,
                                     const VkImageSubresourceLayers& dstSubresource,
                                     const SwvkBufferSlice&          srcSlice) const {
  /// Size of a workgroup of the shaders in both dimensions
  constexpr uint32t  kGroupSize = 8U;

  const SourceLayout Source     = getShader(conversionFormat.formatType).source;

  SwvkImageViewKey   imageViewInfo;
  imageViewInfo.viewType              = VK_IMAGE_VIEW_TYPE_2D;
  imageViewInfo.format                = dstImage->info().format;
  imageViewInfo.usage                 = VK_IMAGE_USAGE_STORAGE_BIT;
  imageViewInfo.layout                = VK_IMAGE_LAYOUT_GENERAL;
  imageViewInfo.aspects               = dstSubresource.aspectMask;
  imageViewInfo.mipIndex              = static_cast<uint8t>(dstSubresource.mipLevel);
  imageViewInfo.mipCount              = 1U;
  imageViewInfo.layerIndex            = static_cast<uint16t>(dstSubresource.baseArrayLayer);
  imageViewInfo.layerCount            = static_cast<uint16t>(dstSubresource.layerCount);
  const Rc<SwvkImageView>  ImageView  = dstImage->createView(imageViewInfo);

  const Rc<SwvkBufferView> BufferView = srcSlice.buffer()->createView({
   .format = Source.format,
   .usage  = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
   .offset = srcSlice.offset(),
   .size   = srcSlice.length(),
  });

  const VkExtent3D         MipExtent  = dstImage->mipLevelExtent(dstSubresource.mipLevel);
  const VkExtent2D         Extent     = {
   .width  = MipExtent.width / Source.pixels,
   .height = MipExtent.height,
  };

  dakt::array<SwvkDescriptorWrite, 2U> descriptors;
  descriptors[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  descriptors[0].descriptor     = ImageView->getDescriptor();
  descriptors[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
  descriptors[1].descriptor     = BufferView->getDescriptor(false);

  cmdList.cmdBindPipeline(SwvkCmdBuffer::kExecBuffer,
                          VK_PIPELINE_BIND_POINT_COMPUTE,
                          m_pipelines[static_cast<usize>(conversionFormat.formatType)]);

  cmdList.bindResources(
    SwvkCmdBuffer::kExecBuffer, m_layout, descriptors, dakt::as_bytes(dakt::span(&Extent, 1U)));

  cmdList.cmdDispatch(SwvkCmdBuffer::kExecBuffer,
                      (Extent.width + kGroupSize - 1U) / kGroupSize,
                      (Extent.height + kGroupSize - 1U) / kGroupSize,
                      1U);

  // We can reasonably assume that the image is in GENERAL layout anyway
  auto memoryBarrier         = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  memoryBarrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
  memoryBarrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
  memoryBarrier.dstStageMask  = dstImage->info().stages | srcSlice.bufferInfo().stages;
  memoryBarrier.dstAccessMask = dstImage->info().access | srcSlice.bufferInfo().access;

  auto dependencyInfo         = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  dependencyInfo.memoryBarrierCount = 1U;
  dependencyInfo.pMemoryBarriers    = &memoryBarrier;

  cmdList.cmdPipelineBarrier(SwvkCmdBuffer::kExecBuffer, dependencyInfo);

  cmdList.track(ImageView->image(), SwvkAccess::kWrite);
  cmdList.track(BufferView->buffer(), SwvkAccess::kRead);
}

DAKTLIB_END_NAMESPACE_SWVK
