/// @file implicit_resolve.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Resolves multisampled images that a shader samples as if they were not
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/implicit_resolve.hxx>
#include <swtor-vk/memory.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns ID of the last command list that used the resolve image
auto getLastUse(const SwvkImplicitResolveView& view) noexcept -> uint64t {
  return view.resolveView->image()->getTrackId();
}

auto getMemorySize(const SwvkImplicitResolveView& view) noexcept -> VkDeviceSize {
  return view.resolveView->image()->getMemoryInfo().size;
}

} // namespace

SwvkImplicitResolveTracker::SwvkImplicitResolveTracker(Rc<SwvkDevice> device) noexcept
    : m_device(dakt::move(device)) {
}

SwvkImplicitResolveTracker::~SwvkImplicitResolveTracker() = default;

auto SwvkImplicitResolveTracker::getResolveView(SwvkImageView& view, uint64t trackingId)
  -> Rc<SwvkImageView> {
  // We generally only expect to have one or two views at most in games that hit this path at all,
  // so iterating over the array is fine
  for (SwvkImplicitResolveView& entry : m_resolve_views) {
    if (entry.inputView == &view) {
      addResolveOp(entry);
      return entry.resolveView;
    }
  }

  const Rc<SwvkImage> Image = createResolveImage(view);

  cleanup(Image->getMemoryInfo().size, trackingId);

  SwvkImageViewKey viewKey = view.info();
  viewKey.usage            = VK_IMAGE_USAGE_SAMPLED_BIT;
  viewKey.layerIndex       = 0U;

  SwvkImplicitResolveView& entry =
    m_resolve_views.emplace_back(Rc<SwvkImageView>(&view), Image->createView(viewKey));

  addResolveOp(entry);

  return entry.resolveView;
}

auto SwvkImplicitResolveTracker::extractResolve(SwvkImplicitResolveOp& resolve) -> bool {
  if (m_resolve_ops.empty()) {
    resolve = SwvkImplicitResolveOp();
    return false;
  }

  resolve = dakt::move(m_resolve_ops.back());
  m_resolve_ops.pop_back();
  return true;
}

void SwvkImplicitResolveTracker::invalidate(const SwvkImage&               image,
                                            const VkImageSubresourceRange& subresources) noexcept {
  for (SwvkImplicitResolveView& entry : m_resolve_views) {
    if (entry.resolveDone && entry.inputView->image() == &image) {
      const VkImageSubresourceRange ViewSubresources = entry.inputView->imageSubresources();

      if ((subresources.aspectMask & ViewSubresources.aspectMask)
          != 0U
          && vk::checkSubresourceRangeOverlap(ViewSubresources, subresources)) {
        entry.resolveDone = false;
      }
    }
  }
}

void SwvkImplicitResolveTracker::cleanup(uint64t trackingId) {
  cleanup(0U, trackingId);
}

auto SwvkImplicitResolveTracker::createResolveImage(const SwvkImageView& view) const
  -> Rc<SwvkImage> {
  constexpr VkImageAspectFlags kDepthStencilAspects =
    VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

  const SwvkImageCreateInfo& imageInfo = view.image()->info();

  // Create a new resolve image with only the array layers covered by the input view. We expect
  // resolve images to be somewhat short-lived.
  SwvkImageCreateInfo resolveInfo;
  resolveInfo.type        = imageInfo.type;
  resolveInfo.format      = view.info().format;
  resolveInfo.sampleCount = VK_SAMPLE_COUNT_1_BIT;
  resolveInfo.extent      = imageInfo.extent;
  resolveInfo.numLayers   = view.info().layerCount;
  resolveInfo.mipLevels   = 1U;
  resolveInfo.usage       = VK_IMAGE_USAGE_SAMPLED_BIT;
  resolveInfo.stages      = m_device->getShaderPipelineStages();
  resolveInfo.access      = VK_ACCESS_SHADER_READ_BIT;
  resolveInfo.tiling      = VK_IMAGE_TILING_OPTIMAL;
  resolveInfo.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  resolveInfo.transient   = VK_TRUE;
  resolveInfo.debugName   = "Resolve image";

  if ((view.info().aspects & kDepthStencilAspects) != 0U) {
    resolveInfo.usage  |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    resolveInfo.stages |= VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    resolveInfo.access |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  } else {
    resolveInfo.usage  |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    resolveInfo.stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    resolveInfo.access |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  }

  return m_device->createImage(resolveInfo, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

void SwvkImplicitResolveTracker::addResolveOp(SwvkImplicitResolveView& view) {
  if (view.resolveDone) {
    return;
  }

  // Determine resolve parameters based on the view format rather than the image format, since this
  // will more likely represent what the app is trying to do
  const VkImageAspectFlags Aspects = view.inputView->formatInfo()->aspectMask;

  SwvkImplicitResolveOp&   op      = m_resolve_ops.emplace_back();
  op.inputImage                    = Rc<SwvkImage>(view.inputView->image());
  op.resolveImage                  = Rc<SwvkImage>(view.resolveView->image());
  op.resolveFormat                 = view.inputView->info().format;

  VkImageResolve& region           = op.resolveRegion;
  region.srcSubresource = vk::pickSubresourceLayers(view.inputView->imageSubresources(), 0U);
  region.srcSubresource.aspectMask = Aspects;
  region.dstSubresource = vk::pickSubresourceLayers(view.resolveView->imageSubresources(), 0U);
  region.dstSubresource.aspectMask     = Aspects;
  region.dstSubresource.baseArrayLayer = 0U;
  region.extent                        = view.resolveView->mipLevelExtent(0U);

  view.resolveDone                     = true;
}

void SwvkImplicitResolveTracker::cleanup(VkDeviceSize allocationSize, uint64t trackingId) {
  constexpr VkDeviceSize kMaxMemory   = VkDeviceSize{64U} << 20U;

  constexpr uint64t      kMaxLifetime = 256U;
  constexpr uint64t      kMinLifetime = 16U;

  // Eliminate images that haven't been used in a long time
  dakt::erase_if(m_resolve_views, [trackingId](const SwvkImplicitResolveView& view) -> bool {
    return getLastUse(view) + kMaxLifetime < trackingId;
  });

  for (const SwvkImplicitResolveView& view : m_resolve_views) {
    allocationSize += getMemorySize(view);
  }

  // If we're using a large amount of memory for resolve images, eliminate the least recently used
  // resolve images until we drop below the size threshold again.
  while (allocationSize > kMaxMemory) {
    auto oldest = m_resolve_views.end();

    for (auto iter = m_resolve_views.begin(); iter != m_resolve_views.end(); ++iter) {
      if (getLastUse(*iter)
          + kMinLifetime
          < trackingId
          && (oldest == m_resolve_views.end() || getLastUse(*oldest) > getLastUse(*iter))) {
        oldest = iter;
      }
    }

    if (oldest == m_resolve_views.end()) {
      break;
    }

    allocationSize -= getMemorySize(*oldest);
    m_resolve_views.erase(oldest);
  }
}

DAKTLIB_END_NAMESPACE_SWVK
