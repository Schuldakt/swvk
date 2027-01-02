/// @file dlaa_pass.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A compute shader that writes to the picture of the scene
/// @version 0.1
/// @date 2026-12-27

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <span>
#include <utility>

#include <d3d9/dlaa_pass.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/access.hxx>
#include <swtor-vk/cmdlist.hxx>
#include <swtor-vk/context.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/util.hxx>
#include <util/error.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto createDlaaImageView(SwvkImage& image, VkImageUsageFlagBits usage) -> Rc<SwvkImageView> {
  const VkImageAspectFlags Aspects = image.formatInfo()->aspectMask;

  SwvkImageViewKey         info;
  info.viewType   = VK_IMAGE_VIEW_TYPE_2D;
  info.format     = image.info().format;
  info.usage      = usage;
  info.layout     = VK_IMAGE_LAYOUT_GENERAL;
  // Of depth and stencil, only the depth
  info.aspects    = (Aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U
                      ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT)
                      : Aspects;
  info.mipIndex   = 0U;
  info.mipCount   = 1U;
  info.layerIndex = 0U;
  info.layerCount = 1U;
  return image.createView(info);
}

auto prepareDlaaImage(SwvkContext&         context,
                      const Rc<SwvkImage>& image,
                      VkImageUsageFlagBits usage) -> bool {
  SwvkImageUsageInfo info;
  info.usage  = usage;
  info.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  info.access =
    usage == VK_IMAGE_USAGE_STORAGE_BIT ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
  info.layout = VK_IMAGE_LAYOUT_GENERAL;
  return context.ensureImageCompatibility(image, info);
}

DlaaPass::DlaaPass(Rc<SwvkDevice>            device,
                   dakt::span<const uint32t> code,
                   uint32t                   sourceCount,
                   uint32t                   argsSize) noexcept
    : m_device(dakt::move(device))
    , m_code(code)
    , m_source_count(sourceCount)
    , m_args_size(argsSize) {
  assert(sourceCount <= kMaxSources);
}

DlaaPass::~DlaaPass() {
  if (m_pipeline != VK_NULL_HANDLE) {
    m_device->vkd()->vkDestroyPipeline(m_device->handle(), m_pipeline, nullptr);
  }
}

auto DlaaPass::prepare() -> bool {
  if (m_pipeline != VK_NULL_HANDLE) [[likely]] {
    return true;
  }

  dakt::array<SwvkDescriptorSetLayoutBinding, kMaxSources + 1U> bindings;
  dakt::ranges::fill(bindings,
                     SwvkDescriptorSetLayoutBinding(
                       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT));
  bindings.front() = SwvkDescriptorSetLayoutBinding(
    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT);

  try {
    m_layout   = m_device->createBuiltInPipelineLayout({},
                                                       VK_SHADER_STAGE_COMPUTE_BIT,
                                                       m_args_size,
                                                       dakt::span(bindings).first(m_source_count + 1U));
    m_pipeline = m_device->createBuiltInComputePipeline(
      m_layout, util::SwvkBuiltInShaderStage(m_code, nullptr));
    return true;
  } catch (const SwvkError& error) {
    Logger::error(error.msg());
    return false;
  }
}

void DlaaPass::run(SwvkContext&                    context,
                   const Rc<SwvkImage>&            target,
                   dakt::span<const Rc<SwvkImage>> sources,
                   dakt::span<const dakt::byte>    args) const {
  /// Size of a workgroup in both dimensions
  constexpr uint32t kGroupSize = 8U;

  assert(sources.size() == m_source_count);

  if (m_pipeline
      == VK_NULL_HANDLE
      || !prepareDlaaImage(context, target, VK_IMAGE_USAGE_STORAGE_BIT)
      || !dakt::ranges::all_of(sources, [&context](const Rc<SwvkImage>& image) -> bool {
           return prepareDlaaImage(context, image, VK_IMAGE_USAGE_SAMPLED_BIT);
         })) {
    return;
  }

  dakt::array<SwvkDescriptorWrite, kMaxSources + 1U> descriptors;
  dakt::array<Rc<SwvkImageView>, kMaxSources + 1U>   views;

  views.front()                       = createDlaaImageView(*target, VK_IMAGE_USAGE_STORAGE_BIT);
  descriptors.front().descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  descriptors.front().descriptor      = views.front()->getDescriptor();

  for (usize i = 0U; i < sources.size(); i++) {
    views[i + 1U] = createDlaaImageView(*sources[i], VK_IMAGE_USAGE_SAMPLED_BIT);
    descriptors[i + 1U].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    descriptors[i + 1U].descriptor     = views[i + 1U]->getDescriptor();
  }

  // Everything before is complete and visible after this
  const Rc<SwvkCommandList> CommandList = context.beginExternalRendering();
  const VkExtent3D          Extent      = target->info().extent;

  CommandList->cmdBindPipeline(
    SwvkCmdBuffer::kExecBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
  CommandList->bindResources(SwvkCmdBuffer::kExecBuffer,
                             m_layout,
                             dakt::span(descriptors).first(sources.size() + 1U),
                             args);
  CommandList->cmdDispatch(SwvkCmdBuffer::kExecBuffer,
                           (Extent.width + kGroupSize - 1U) / kGroupSize,
                           (Extent.height + kGroupSize - 1U) / kGroupSize,
                           1U);

  auto barrier          = vk::makeStruct<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
  barrier.srcStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
  barrier.dstStageMask  = target->info().stages;
  barrier.dstAccessMask = target->info().access;

  // What was read may be written next
  for (const Rc<SwvkImage>& image : sources) {
    barrier.dstStageMask  |= image->info().stages;
    barrier.dstAccessMask |= image->info().access;
  }

  auto dependency = vk::makeStruct<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
  dependency.memoryBarrierCount = 1U;
  dependency.pMemoryBarriers    = &barrier;

  CommandList->cmdPipelineBarrier(SwvkCmdBuffer::kExecBuffer, dependency);
  CommandList->track(target.ptr(), SwvkAccess::kWrite);

  for (const Rc<SwvkImage>& image : sources) {
    CommandList->track(image.ptr(), SwvkAccess::kRead);
  }
}

DAKTLIB_END_NAMESPACE_SWVK
