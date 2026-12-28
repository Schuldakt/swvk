/// @file meta_mipgen.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Views and compute pipelines for mip map generation
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <mutex>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/device_info.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/meta_mipgen.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shaders/mipgen_comp.hxx>
#include <swtor-vk/util.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Spec constants for mip gen pipeline
struct SpecConstants {
    VkFormat format       = VK_FORMAT_UNDEFINED;
    uint32t  formatDwords = 0U;
};

/// Formats that the shader understands
constexpr auto kShaderFormats = dakt::to_array<VkFormat>({
 VK_FORMAT_R8_UNORM,
 VK_FORMAT_R8_SNORM,
 VK_FORMAT_R8G8_UNORM,
 VK_FORMAT_R8G8_SNORM,
 VK_FORMAT_R16_SFLOAT,
 VK_FORMAT_R16G16_SFLOAT,
 VK_FORMAT_R8G8B8A8_UNORM,
 VK_FORMAT_B8G8R8A8_UNORM,
 VK_FORMAT_A8B8G8R8_UNORM_PACK32,
 VK_FORMAT_R8G8B8A8_SNORM,
 VK_FORMAT_B8G8R8A8_SNORM,
 VK_FORMAT_A8B8G8R8_SNORM_PACK32,
 VK_FORMAT_A2R10G10B10_UNORM_PACK32,
 VK_FORMAT_A2B10G10R10_UNORM_PACK32,
 VK_FORMAT_A2R10G10B10_SNORM_PACK32,
 VK_FORMAT_A2B10G10R10_SNORM_PACK32,
 VK_FORMAT_B10G11R11_UFLOAT_PACK32,
 VK_FORMAT_R16G16B16A16_SFLOAT,
 VK_FORMAT_R16_UNORM,
 VK_FORMAT_R16_SNORM,
 VK_FORMAT_R32_SFLOAT,
 VK_FORMAT_R16G16_UNORM,
 VK_FORMAT_R16G16_SNORM,
 VK_FORMAT_R32G32_SFLOAT,
 VK_FORMAT_R16G16B16A16_UNORM,
 VK_FORMAT_R16G16B16A16_SNORM,
 VK_FORMAT_R32G32B32A32_SFLOAT,
});

/// @returns Size of a texel in the shared memory of the shader
auto getFormatDwords(VkFormat format) -> uint32t {
  return dakt::max(1U,
                   static_cast<uint32t>(lookupFormatInfo(format)->elementSize / sizeof(uint32t)));
}

} // namespace

SwvkMetaMipGenViews::SwvkMetaMipGenViews(Rc<SwvkImageView> view, VkPipelineBindPoint bindPoint)
    : m_view(dakt::move(view)) {
  switch (m_view->image()->info().type) {
    case VK_IMAGE_TYPE_1D: m_src_view_type = VK_IMAGE_VIEW_TYPE_1D_ARRAY; break;
    case VK_IMAGE_TYPE_3D: m_src_view_type = VK_IMAGE_VIEW_TYPE_3D; break;
    default              : m_src_view_type = VK_IMAGE_VIEW_TYPE_2D_ARRAY; break;
  }

  assert(m_view->info().mipCount != 0U);

  for (uint32t i = 1U; i < m_view->info().mipCount; i++) {
    m_passes.push_back(createViews(i - 1U, bindPoint));
  }
}

auto SwvkMetaMipGenViews::computePassExtent(uint32t pass) const noexcept -> VkExtent3D {
  VkExtent3D extent = m_view->mipLevelExtent(pass + 1U);

  if (m_view->image()->info().type != VK_IMAGE_TYPE_3D) {
    extent.depth = m_view->info().layerCount;
  }

  return extent;
}

auto SwvkMetaMipGenViews::createViews(uint32t pass, VkPipelineBindPoint bindPoint) const
  -> PassViews {
  const SwvkImageViewKey& info  = m_view->info();
  SwvkImage&              image = *m_view->image();

  PassViews               result;

  // Source image view
  SwvkImageViewKey srcInfo;
  srcInfo.viewType         = m_src_view_type;
  srcInfo.format           = info.format;
  srcInfo.usage            = VK_IMAGE_USAGE_SAMPLED_BIT;
  srcInfo.aspects          = info.aspects;
  srcInfo.mipIndex         = static_cast<uint8t>(info.mipIndex + pass);
  srcInfo.mipCount         = 1U;
  srcInfo.layerIndex       = info.layerIndex;
  srcInfo.layerCount       = info.layerCount;

  result.src               = image.createView(srcInfo);

  // Create destination image view, which points to the mip level we're going to render to
  SwvkImageViewKey dstInfo = srcInfo;
  dstInfo.usage            = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  dstInfo.mipIndex         = static_cast<uint8t>(srcInfo.mipIndex + 1U);

  if (image.info().type == VK_IMAGE_TYPE_3D) {
    dstInfo.viewType   = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    dstInfo.layerIndex = 0U;
    dstInfo.layerCount = static_cast<uint16t>(m_view->mipLevelExtent(pass + 1U).depth);
  }

  if (bindPoint == VK_PIPELINE_BIND_POINT_COMPUTE) {
    dstInfo.usage  = VK_IMAGE_USAGE_STORAGE_BIT;
    dstInfo.layout = VK_IMAGE_LAYOUT_GENERAL;
  }

  result.dst = image.createView(dstInfo);
  return result;
}

SwvkMetaMipGenObjects::SwvkMetaMipGenObjects(SwvkDevice* device)
    : m_device(device)
    , m_layout(device->createBuiltInPipelineLayout(
        SwvkPipelineLayoutFlag::kUsesSamplerHeap,
        VK_SHADER_STAGE_COMPUTE_BIT,
        sizeof(SwvkMetaMipGenPushConstants),
        dakt::array{
         SwvkDescriptorSetLayoutBinding(
           VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT),
         SwvkDescriptorSetLayoutBinding(
           VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2U * kMipCount, VK_SHADER_STAGE_COMPUTE_BIT),
        })) {
}

SwvkMetaMipGenObjects::~SwvkMetaMipGenObjects() {
  const auto& vkd = m_device->vkd();

  for (const auto& [format, meta] : m_pipelines) {
    vkd->vkDestroyPipeline(vkd->device(), meta.pipeline, nullptr);
  }
}

auto SwvkMetaMipGenObjects::checkFormatSupport(VkFormat viewFormat) -> bool {
  const dakt::scoped_lock Lock(m_mutex);

  if (const auto Entry = m_format_support.find(viewFormat); Entry != m_format_support.end()) {
    return Entry->second;
  }

  return m_format_support.try_emplace(viewFormat, queryFormatSupport(viewFormat)).first->second;
}

auto SwvkMetaMipGenObjects::getPipeline(VkFormat viewFormat) -> SwvkMetaMipGenPipeline {
  const dakt::scoped_lock Lock(m_mutex);

  if (const auto Entry = m_pipelines.find(viewFormat); Entry != m_pipelines.end()) {
    return Entry->second;
  }

  return m_pipelines.try_emplace(viewFormat, createPipeline(viewFormat)).first->second;
}

auto SwvkMetaMipGenObjects::createPipeline(VkFormat format) const -> SwvkMetaMipGenPipeline {
  constexpr auto      kSpecMap  = dakt::to_array<VkSpecializationMapEntry>({
   {.constantID = 0U, .offset = offsetof(SpecConstants,       format), .size = sizeof(VkFormat)},
   {.constantID = 1U, .offset = offsetof(SpecConstants, formatDwords),  .size = sizeof(uint32t)},
  });

  const SpecConstants Constants = {
   .format       = format,
   .formatDwords = getFormatDwords(format),
  };

  const VkSpecializationInfo SpecInfo = {
   .mapEntryCount = static_cast<uint32t>(kSpecMap.size()),
   .pMapEntries   = kSpecMap.data(),
   .dataSize      = sizeof(Constants),
   .pData         = &Constants,
  };

  return {
   .layout   = m_layout,
   .pipeline = m_device->createBuiltInComputePipeline(
     m_layout, util::SwvkBuiltInShaderStage(shaders::kMipgenComp, &SpecInfo)),
   .mipsPerStep = kMipCount,
  };
}

auto SwvkMetaMipGenObjects::queryFormatSupport(VkFormat viewFormat) const -> bool {
  constexpr VkFormatFeatureFlags2 kRequired =
    VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT;

  if (!m_device->perfHints().preferComputeMipGen) {
    return false;
  }

  // Check whether the shader actually supports the format in question
  if (dakt::ranges::find(kShaderFormats, viewFormat) == kShaderFormats.end()) {
    return false;
  }

  // The shader has some feature requirements that aren't otherwise needed, make sure everything is
  // supported
  const SwvkDeviceFeatures& features = m_device->features();

  if (features.vk12.shaderFloat16
      == VK_FALSE
      || features.khrShaderSubgroupUniformControlFlow.shaderSubgroupUniformControlFlow
      == VK_FALSE) {
    return false;
  }

  // Ensure that the format can support the required usage patterns
  if ((m_device->getFormatFeatures(viewFormat).optimal & kRequired) != kRequired) {
    return false;
  }

  // Large formats may exceed available LDS size. Overestimate usage a little.
  const uint32t LdsSize = (1U << (2U * kMipCount)) * getFormatDwords(viewFormat);
  return LdsSize <= m_device->properties().core.properties.limits.maxComputeSharedMemorySize;
}

DAKTLIB_END_NAMESPACE_SWVK
