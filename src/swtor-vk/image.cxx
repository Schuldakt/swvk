/// @file image.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Images, their views, and the tracking of image layouts
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <mutex>
#include <span>
#include <string>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/instance.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/small_vector.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr VkImageAspectFlags kDepthStencilAspects =
  VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

/// @returns Whether an image in @p layout has contents
constexpr auto isInitializedLayout(VkImageLayout layout) noexcept -> bool {
  return layout != VK_IMAGE_LAYOUT_UNDEFINED && layout != VK_IMAGE_LAYOUT_PREINITIALIZED;
}

/// @brief Figures out a suitable layout for a view that does not define one
///
/// This will be good enough in most situations.
/// @param usage View usage
/// @param aspects Aspects of the image format
/// @returns The layout, or @c VK_IMAGE_LAYOUT_UNDEFINED if the view has more than one usage
constexpr auto getDefaultViewLayout(VkImageUsageFlags usage, VkImageAspectFlags aspects) noexcept
  -> VkImageLayout {
  switch (usage & ~VkImageUsageFlags{VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT}) {
    case VK_IMAGE_USAGE_SAMPLED_BIT:
      return (aspects & kDepthStencilAspects) != 0U
               ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
               : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    case VK_IMAGE_USAGE_STORAGE_BIT         : return VK_IMAGE_LAYOUT_GENERAL;

    case VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    case VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT:
      return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    default: return VK_IMAGE_LAYOUT_UNDEFINED;
  }
}

/// @brief Adjusts the layers of a view of a 2D image
/// @param key The view, with its actual type
/// @param imageFlags Flags of the image
/// @returns Whether the image supports the view type
constexpr auto legalize2DView(SwvkImageViewKey& key, VkImageCreateFlags imageFlags) noexcept
  -> bool {
  constexpr uint16t kCubeFaces = 6U;

  switch (key.viewType) {
    case VK_IMAGE_VIEW_TYPE_2D:
    case VK_IMAGE_VIEW_TYPE_2D_ARRAY: return true;

    case VK_IMAGE_VIEW_TYPE_CUBE:
    case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:
      // Ensure that the image is compatible with cube maps
      if (key.layerCount < kCubeFaces || (imageFlags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) == 0U) {
        return false;
      }

      // Adjust layer count to make sure it's a multiple of 6
      key.layerCount = key.viewType == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY
                         ? static_cast<uint16t>(key.layerCount - (key.layerCount % kCubeFaces))
                         : kCubeFaces;
      return true;

    default: return false;
  }
}

/// @brief Adjusts the layers of a view of a 3D image
/// @param key The view, with its actual type
/// @param nativeType The type the view was defined with
/// @param image The image
/// @returns Whether the image supports the view type
auto legalize3DView(SwvkImageViewKey& key,
                    VkImageViewType   nativeType,
                    const SwvkImage&  image) noexcept -> bool {
  if (key.viewType == VK_IMAGE_VIEW_TYPE_3D) {
    return true;
  }

  if (key.viewType != VK_IMAGE_VIEW_TYPE_2D && key.viewType != VK_IMAGE_VIEW_TYPE_2D_ARRAY) {
    return false;
  }

  // Ensure that the image is actually compatible with 2D views
  if ((image.info().flags & VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT) == 0U) {
    return false;
  }

  // In case the view's native type is 3D, we can only create 2D compat views if there is only one
  // mip and with the full set of array layers.
  if (nativeType == VK_IMAGE_VIEW_TYPE_3D) {
    if (key.mipCount != 1U) {
      return false;
    }

    key.layerIndex = 0U;
    key.layerCount = key.viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY
                       ? static_cast<uint16t>(image.mipLevelExtent(key.mipIndex).depth)
                       : uint16t{1U};
  }

  return true;
}

} // namespace

SwvkImage::SwvkImage(SwvkDevice*                device,
                     const SwvkImageCreateInfo& createInfo,
                     SwvkMemoryAllocator&       allocator,
                     VkMemoryPropertyFlags      memFlags)
    : SwvkPagedResource(allocator)
    , m_vkd(device->vkd())
    , m_memory_flags(memFlags)
    , m_shader_stages(util::shaderStages(createInfo.stages))
    , m_info(createInfo)
    , m_unified_layout_available(device->features().khrUnifiedImageLayouts.unifiedImageLayouts
                                 != VK_FALSE)
    , m_global_layout(createInfo.initialLayout) {
  copyFormatList(createInfo.viewFormats);

  // Assign debug name to image
  if (device->debugFlags().test(SwvkDebugFlag::kCapture)) {
    m_debug_name     = createDebugName(createInfo.debugName);
    m_info.debugName = m_debug_name.c_str();
  } else {
    m_info.debugName = nullptr;
  }

  // Always enable depth-stencil attachment usage for depth-stencil formats since some internal
  // operations rely on it. Read-only versions of these make little sense to begin with.
  if ((formatInfo()->aspectMask & kDepthStencilAspects) != 0U) {
    m_info.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  }

  // Check whether the unified layout path can be used once we know all image properties
  m_unified_layout_enabled = canUseUnifiedLayout(*device);

  if (m_unified_layout_enabled) {
    m_info.layout = VK_IMAGE_LAYOUT_GENERAL;
  }

  // Every use of a new image goes through its handle or a view, and those bind it to its memory
  Rc<SwvkResourceAllocation> storage =
    createStorage(SwvkImageUsageInfo(), SwvkAllocationModes(), true);

  if (storage == nullptr) {
    throw SwvkError("SwvkImage: Failed to allocate memory for image");
  }

  assignStorage(dakt::move(storage));

  // Comes last: the destructor, which undoes it, does not run if anything above throws
  allocator.registerResource(this);
}

SwvkImage::SwvkImage(SwvkDevice*                device,
                     const SwvkImageCreateInfo& createInfo,
                     VkImage                    imageHandle,
                     SwvkMemoryAllocator&       allocator,
                     VkMemoryPropertyFlags      memFlags)
    : SwvkPagedResource(allocator)
    , m_vkd(device->vkd())
    , m_memory_flags(memFlags)
    , m_shader_stages(util::shaderStages(createInfo.stages))
    , m_info(createInfo)
    , m_stable_address(true)
    , m_global_layout(createInfo.initialLayout) {
  copyFormatList(createInfo.viewFormats);

  // Create backing storage for existing image resource
  SwvkAllocationInfo allocationInfo;
  allocationInfo.resourceCookie = cookie();

  assignStorage(allocator.importImageResource(
    getImageCreateInfo(SwvkImageUsageInfo()), allocationInfo, imageHandle));

  allocator.registerResource(this);
}

SwvkImage::~SwvkImage() {
  allocator()->unregisterResource(this);
}

auto SwvkImage::isViewCompatible(VkFormat format) const noexcept -> bool {
  return m_info.format == format || dakt::ranges::contains(m_view_formats, format);
}

auto SwvkImage::relocateStorage(SwvkAllocationModes mode) -> Rc<SwvkResourceAllocation> {
  if (!canRelocate()) {
    return nullptr;
  }

  return allocateStorageWithUsage(SwvkImageUsageInfo(), mode);
}

auto SwvkImage::getSubresourceAddressAt(uint32t mip, uint32t layer, VkOffset3D coord) const noexcept
  -> uint64t {
  constexpr uint32t kSliceShift = 32U;

  const uint64t     Base        = getSubresourceStartAddress(mip, layer);

  const auto        X           = static_cast<uint16t>(coord.x);
  const auto        Y           = static_cast<uint16t>(coord.y);

  // For 2D and 3D images, use morton codes to linearize the address ranges of pixel blocks. This
  // helps reduce false positives in common use cases where the application copies aligned
  // power-of-two blocks around.
  if (m_info.type == VK_IMAGE_TYPE_2D) [[likely]] {
    return Base + bit::interleave(X, Y);
  }

  // For 1D we can simply use the pixel coordinate as-is
  if (m_info.type == VK_IMAGE_TYPE_1D) {
    return Base + static_cast<uint64t>(coord.x);
  }

  // 3D is uncommon, but there are different use cases. Assume that if the format is
  // block-compressed, the app will access one layer at a time.
  if (formatInfo()->flags.test(SwvkFormatFlag::kBlockCompressed)) {
    return Base + bit::interleave(X, Y) + (static_cast<uint64t>(coord.z) << kSliceShift);
  }

  // Otherwise, it may want to copy actual 3D blocks around.
  return Base + bit::interleave(X, Y, static_cast<uint16t>(coord.z));
}

auto SwvkImage::createView(const SwvkImageViewKey& info) -> Rc<SwvkImageView> {
  const dakt::scoped_lock Lock(m_view_mutex);
  return Rc<SwvkImageView>(&m_views.try_emplace(info, this, info).first->second);
}

auto SwvkImage::allocateStorage() -> Rc<SwvkResourceAllocation> {
  return allocateStorageWithUsage(SwvkImageUsageInfo(), SwvkAllocationModes());
}

auto SwvkImage::allocateStorageWithUsage(const SwvkImageUsageInfo& usageInfo,
                                         SwvkAllocationModes mode) -> Rc<SwvkResourceAllocation> {
  return createStorage(usageInfo, mode, false);
}

auto SwvkImage::createStorage(const SwvkImageUsageInfo& usageInfo,
                              SwvkAllocationModes       mode,
                              bool canDeferBind) -> Rc<SwvkResourceAllocation> {
  VkImageCreateInfo imageInfo = getImageCreateInfo(usageInfo);

  // Set up view format list so that drivers can better enable compression. Skip for planar formats
  // due to validation errors.
  SmallVector<VkFormat, kEmbeddedViewFormats> viewFormats;

  if ((formatInfo()->aspectMask & VK_IMAGE_ASPECT_PLANE_0_BIT) == 0U) {
    viewFormats = m_view_formats;

    for (const VkFormat Format : usageInfo.viewFormats) {
      if (!isViewCompatible(Format)) {
        viewFormats.push_back(Format);
      }
    }

    // Views may always use the format of the image, but Vulkan only allows it if it is in the list.
    // Upstream leaves it out if other formats were only added after the image was created.
    if (!viewFormats.empty() && !dakt::ranges::contains(viewFormats, m_info.format)) {
      viewFormats.push_back(m_info.format);
    }
  }

  auto formatList =
    vk::makeStruct<VkImageFormatListCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO);
  formatList.viewFormatCount = static_cast<uint32t>(viewFormats.size());
  formatList.pViewFormats    = viewFormats.data();

  if ((m_info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0U && !viewFormats.empty()) {
    formatList.pNext = dakt::exchange(imageInfo.pNext, &formatList);
  }

  SwvkAllocationInfo allocationInfo;
  allocationInfo.resourceCookie = cookie();
  allocationInfo.properties     = m_memory_flags;
  allocationInfo.mode           = mode;
  allocationInfo.canDeferBind   = canDeferBind;

  if (m_info.transient != VK_FALSE) {
    allocationInfo.mode.set(SwvkAllocationMode::kNoDedicated);
  }

  return allocator()->createImageResource(imageInfo, allocationInfo, nullptr);
}

auto SwvkImage::assignStorage(Rc<SwvkResourceAllocation>&& resource) -> Rc<SwvkResourceAllocation> {
  return assignStorageWithUsage(dakt::move(resource), SwvkImageUsageInfo());
}

auto SwvkImage::assignStorageWithUsage(Rc<SwvkResourceAllocation>&& resource,
                                       const SwvkImageUsageInfo&    usageInfo)
  -> Rc<SwvkResourceAllocation> {
  Rc<SwvkResourceAllocation> old = dakt::exchange(m_storage, dakt::move(resource));
  m_storage->assignResource(cookie());

  // Self-assignment is possible here if we just update the image properties
  bool invalidateViews = false;

  if (m_storage != old) [[likely]] {
    m_image_info = m_storage->getImageInfo();

    if (old != nullptr) [[likely]] {
      old->assignResource(0U);
    }

    if (m_info.debugName != nullptr) [[unlikely]] {
      updateDebugName();
    }

    invalidateViews = true;
  }

  if ((m_info.access | usageInfo.access) != m_info.access) {
    invalidateViews = true;
  }

  m_info.flags  |= usageInfo.flags;
  m_info.usage  |= usageInfo.usage;
  m_info.stages |= usageInfo.stages;
  m_info.access |= usageInfo.access;

  if (usageInfo.colorSpace != VK_COLOR_SPACE_MAX_ENUM_KHR) {
    m_info.colorSpace = usageInfo.colorSpace;
  }

  for (const VkFormat Format : usageInfo.viewFormats) {
    if (!isViewCompatible(Format)) {
      m_view_formats.push_back(Format);
    }
  }

  m_info.viewFormats = dakt::span(m_view_formats.data(), m_view_formats.size());

  // If feedback loops are enabled and the unified layout extension is not natively supported, we
  // need to disable the unified layout path
  if ((m_info.usage & VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT) != 0U) {
    m_unified_layout_enabled = m_unified_layout_enabled && m_unified_layout_available;
  }

  if (usageInfo.layout != VK_IMAGE_LAYOUT_UNDEFINED && !m_unified_layout_enabled) {
    m_info.layout   = usageInfo.layout;
    invalidateViews = true;
  }

  m_stable_address = m_stable_address || usageInfo.stableGpuAddress != VK_FALSE;

  if (invalidateViews) {
    m_version += 1U;
  }

  if ((m_memory_flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0U) {
    updateResidencyStatus(getStorageResidency());
  }

  return old;
}

auto SwvkImage::getStorageResidency() const noexcept -> SwvkResourceResidency {
  if (!m_storage->flags().test(SwvkAllocationFlag::kFallback)) {
    return SwvkResourceResidency::kResident;
  }

  return (m_storage->getMemoryProperties() & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0U
           ? SwvkResourceResidency::kResidentSuboptimal
           : SwvkResourceResidency::kEvicted;
}

template <typename Fn>
auto SwvkImage::allOfSubresources(const VkImageSubresourceRange& subresources, const Fn& fn) const
  -> bool {
  VkImageAspectFlags aspects = subresources.aspectMask;

  while (aspects != 0U) {
    VkImageSubresource subresource = {
     .aspectMask = vk::getNextAspect(aspects),
     .mipLevel   = subresources.baseMipLevel,
     .arrayLayer = subresources.baseArrayLayer,
    };

    for (uint32t m = 0U; m < subresources.levelCount; m++) {
      const uint32t Index = computeSubresourceIndex(subresource);

      for (uint32t l = 0U; l < subresources.layerCount; l++) {
        if (!fn(Index + l)) {
          return false;
        }
      }

      subresource.mipLevel += 1U;
    }
  }

  return true;
}

auto SwvkImage::isInitialized(const VkImageSubresource& subresource) const noexcept -> bool {
  return isInitializedLayout(queryLayout(subresource));
}

auto SwvkImage::isInitialized(const VkImageSubresourceRange& subresources) const noexcept -> bool {
  if (m_global_layout != VK_IMAGE_LAYOUT_MAX_ENUM) {
    return isInitializedLayout(m_global_layout);
  }

  // Check each individual subresource layout
  return allOfSubresources(subresources, [this](uint32t index) noexcept -> bool {
    return isInitializedLayout(m_local_layouts[index]);
  });
}

auto SwvkImage::queryLayout(const VkImageSubresourceRange& subresources) const noexcept
  -> VkImageLayout {
  // Check whether the entire resource is in the same layout
  if (m_global_layout != VK_IMAGE_LAYOUT_MAX_ENUM) {
    return m_global_layout;
  }

  // Compare everything with the first subresource in the range
  VkImageAspectFlags  aspects    = subresources.aspectMask;
  const VkImageLayout BaseLayout = queryLayout(VkImageSubresource{
   .aspectMask = vk::getNextAspect(aspects),
   .mipLevel   = subresources.baseMipLevel,
   .arrayLayer = subresources.baseArrayLayer,
  });

  // If only one subresource is included in the range, return its layout
  constexpr VkImageAspectFlags kNonplanarAspects =
    VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

  if (subresources.levelCount
      == 1U
      && subresources.layerCount
      == 1U
      && (subresources.aspectMask & kNonplanarAspects)
      != 0U) {
    return BaseLayout;
  }

  // Otherwise, check whether all subresources have the same layout
  const bool bUniform =
    allOfSubresources(subresources, [this, BaseLayout](uint32t index) noexcept -> bool {
      return m_local_layouts[index] == BaseLayout;
    });

  return bUniform ? BaseLayout : VK_IMAGE_LAYOUT_MAX_ENUM;
}

void SwvkImage::trackLayout(const VkImageSubresourceRange& subresources, VkImageLayout layout) {
  // Nothing to do if the layout doesn't change
  if (m_global_layout == layout) {
    return;
  }

  if (subresources == getAvailableSubresources()) {
    // Entire resource is in the same layout
    m_global_layout = layout;
    return;
  }

  if (m_global_layout != VK_IMAGE_LAYOUT_MAX_ENUM) {
    // If previously the entire resource was in the same layout, we need to update all subresource
    // entries to that layout
    m_local_layouts.resize(computeSubresourceCount());
    dakt::ranges::fill(m_local_layouts, m_global_layout);

    m_global_layout = VK_IMAGE_LAYOUT_MAX_ENUM;
  }

  // Update entries contained in the subresource range
  allOfSubresources(subresources, [this, layout](uint32t index) noexcept -> bool {
    m_local_layouts[index] = layout;
    return true;
  });
}

void SwvkImage::setDebugName(const char* name) {
  if (m_info.debugName == nullptr) [[likely]] {
    return;
  }

  m_debug_name     = createDebugName(name);
  m_info.debugName = m_debug_name.c_str();

  updateDebugName();
}

void SwvkImage::updateDebugName() {
  if (!m_storage->flags().test(SwvkAllocationFlag::kOwnsImage)) {
    return;
  }

  auto nameInfo = vk::makeStruct<VkDebugUtilsObjectNameInfoEXT>(
    VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT);
  nameInfo.objectType   = VK_OBJECT_TYPE_IMAGE;
  nameInfo.objectHandle = vk::getObjectHandle(m_image_info.image);
  nameInfo.pObjectName  = m_info.debugName;

  m_vkd->vkSetDebugUtilsObjectNameEXT(m_vkd->device(), &nameInfo);
}

auto SwvkImage::createDebugName(const char* name) const -> dakt::string {
  return str::format(vk::isValidDebugName(name) ? name : "Image", " (", cookie(), ")");
}

auto SwvkImage::getImageCreateInfo(const SwvkImageUsageInfo& usageInfo) const noexcept
  -> VkImageCreateInfo {
  auto info          = vk::makeStruct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
  info.flags         = m_info.flags | usageInfo.flags;
  info.imageType     = m_info.type;
  info.format        = m_info.format;
  info.extent        = m_info.extent;
  info.mipLevels     = m_info.mipLevels;
  info.arrayLayers   = m_info.numLayers;
  info.samples       = m_info.sampleCount;
  info.tiling        = m_info.tiling;
  info.usage         = m_info.usage | usageInfo.usage;
  info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = m_info.initialLayout;
  return info;
}

void SwvkImage::copyFormatList(dakt::span<const VkFormat> formats) {
  m_view_formats.resize(formats.size());
  dakt::ranges::copy(formats, m_view_formats.begin());

  m_info.viewFormats = dakt::span(m_view_formats.data(), m_view_formats.size());
}

auto SwvkImage::canUseUnifiedLayout(const SwvkDevice& device) const noexcept -> bool {
  constexpr uint32t kRdnaSubgroupSize = 32U;

  if (m_unified_layout_available) {
    return true;
  }

  // Always respect the config option if the extension is not supported
  if (!device.config().enableUnifiedImageLayout) {
    return false;
  }

  // Feedback loops need their own layout without the extension
  if ((m_info.usage & VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT) != 0U) {
    return false;
  }

  // On RDNA1/2 we can enable the unified path for everything that doesn't involve feedback loops or
  // MSAA.
  return device.properties().vk12.driverID
         == VK_DRIVER_ID_MESA_RADV
         && device.properties().vk13.minSubgroupSize
         == kRdnaSubgroupSize
         && m_info.sampleCount
         == VK_SAMPLE_COUNT_1_BIT;
}

SwvkImageView::SwvkImageView(SwvkImage* image, const SwvkImageViewKey& key) noexcept
    : m_image(image)
    , m_key(key) {
  if (m_key.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
    m_key.layout = getDefaultViewLayout(m_key.usage, m_image->formatInfo()->aspectMask);
  }

  updateProperties();
}

auto SwvkImageView::createView(VkImageViewType type) const -> const SwvkDescriptor* {
  constexpr VkImageUsageFlags kAttachmentUsage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  constexpr VkImageUsageFlags kViewUsage         = kAttachmentUsage
                                                   | VK_IMAGE_USAGE_SAMPLED_BIT
                                                   | VK_IMAGE_USAGE_STORAGE_BIT
                                                   | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
  constexpr VkImageUsageFlags kFeedbackLoopUsage = VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;

  // If we're not allowed to reinterpret the view type, behave as-if no resource was bound at all
  if (m_key.allowTypeMismatch == VK_FALSE && type != m_key.viewType) {
    return nullptr;
  }

  // Legalize view usage. We allow creating transfer-only view objects so that some internal APIs
  // can be more consistent.
  if ((m_key.usage & kViewUsage) == 0U) {
    return nullptr;
  }

  const SwvkImageCreateInfo& imageInfo = m_image->info();

  SwvkImageViewKey           key       = m_key;
  key.viewType                         = type;
  key.layout                           = getLayout();
  key.allowTypeMismatch                = VK_FALSE;

  // If the image has feedback loops enabled, forward the required usage flags to the view as well.
  if ((key.usage & kAttachmentUsage) != 0U) {
    if ((imageInfo.usage & kFeedbackLoopUsage) != 0U) {
      key.usage |= kFeedbackLoopUsage | VK_IMAGE_USAGE_SAMPLED_BIT;
    }

    key.usage |= imageInfo.usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
  }

  // Only use one layer for non-arrayed view types
  if (type == VK_IMAGE_VIEW_TYPE_1D || type == VK_IMAGE_VIEW_TYPE_2D) {
    key.layerCount = 1U;
  }

  bool compatible = false;

  switch (imageInfo.type) {
    case VK_IMAGE_TYPE_1D:
      // Trivial, just validate that view types are compatible
      compatible = type == VK_IMAGE_VIEW_TYPE_1D || type == VK_IMAGE_VIEW_TYPE_1D_ARRAY;
      break;

    case VK_IMAGE_TYPE_2D: compatible = legalize2DView(key, imageInfo.flags); break;

    case VK_IMAGE_TYPE_3D: compatible = legalize3DView(key, m_key.viewType, *m_image); break;

    default              : break;
  }

  if (!compatible) {
    return nullptr;
  }

  // We need to expose RT and UAV swizzles to the backend, but cannot legally pass them down to
  // Vulkan
  if ((key.usage & ~kFeedbackLoopUsage) != VK_IMAGE_USAGE_SAMPLED_BIT) {
    key.packedSwizzle = 0U;
  }

  return m_image->m_storage->createImageView(key);
}

void SwvkImageView::updateViews() {
  // Latch updated image properties
  updateProperties();

  // Update all views that are not currently null
  for (usize i = 0U; i < m_views.size(); i++) {
    if (m_views[i] != nullptr) {
      m_views[i] = createView(static_cast<VkImageViewType>(i));
    }
  }

  m_version = m_image->m_version;
}

void SwvkImageView::updateProperties() noexcept {
  m_properties.samples = m_image->info().sampleCount;
  m_properties.access  = m_image->info().access;
}

DAKTLIB_END_NAMESPACE_SWVK
