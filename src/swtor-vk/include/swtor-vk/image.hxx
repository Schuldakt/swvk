/// @file image.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Images, their views, and the tracking of image layouts
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_IMAGE_HXX
#define SWVK_SWTOR_VK_IMAGE_HXX

#include <core/config>

#include <array>
#include <bit>
#include <cstddef>
#include <iterator>
#include <span>
#include <string>
#include <unordered_map>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/memory.hxx>
#include <swtor-vk/paged_resource.hxx>
#include <swtor-vk/util.hxx>
#include <util/bit.hxx>
#include <util/small_vector.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
class SwvkImage;

/// @brief Image create info
///
/// The properties of an image that are passed to @c SwvkDevice::createImage
struct SwvkImageCreateInfo {
    /// Image dimension
    VkImageType type                  = VK_IMAGE_TYPE_2D;
    /// Pixel format
    VkFormat format                   = VK_FORMAT_UNDEFINED;
    /// Flags. Sparse binding is not supported.
    VkImageCreateFlags flags          = 0U;
    /// Sample count for MSAA. Has to be set.
    VkSampleCountFlagBits sampleCount = VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM;
    /// Image size, in texels
    VkExtent3D extent                 = {};
    /// Number of image array layers
    uint32t numLayers                 = 0U;
    /// Number of mip levels
    uint32t mipLevels                 = 0U;
    /// Image usage flags
    VkImageUsageFlags usage           = 0U;
    /// Pipeline stages that can access the contents of the image
    VkPipelineStageFlags stages       = 0U;
    /// Allowed access pattern
    VkAccessFlags access              = 0U;
    /// Image tiling mode
    VkImageTiling tiling              = VK_IMAGE_TILING_OPTIMAL;
    /// Common image layout
    VkImageLayout layout              = VK_IMAGE_LAYOUT_UNDEFINED;
    /// Initial image layout
    VkImageLayout initialLayout       = VK_IMAGE_LAYOUT_UNDEFINED;
    /// Color space to interpret image data with. This is only meaningful for swap chain back
    /// buffers.
    VkColorSpaceKHR colorSpace        = VK_COLOR_SPACE_MAX_ENUM_KHR;
    /// Image is used by multiple contexts so it needs to be in its default layout after each
    /// submission
    VkBool32 shared                   = VK_FALSE;
    /// Image is likely to have a short lifetime
    VkBool32 transient                = VK_FALSE;
    /// Image view formats that can be used with this image
    dakt::span<const VkFormat> viewFormats;
    /// Debug name
    const char* debugName = nullptr;
};

/// @brief Extra image usage info
///
/// Useful when recreating an image with different usage flags.
struct SwvkImageUsageInfo {
    /// New image flags to add.
    VkImageCreateFlags flags    = 0U;
    /// Usage flags to add to the image
    VkImageUsageFlags usage     = 0U;
    /// Stage flags to add to the image
    VkPipelineStageFlags stages = 0U;
    /// Access flags to add to the image
    VkAccessFlags access        = 0U;
    /// New image layout. If undefined, the default layout will not be changed.
    VkImageLayout layout        = VK_IMAGE_LAYOUT_UNDEFINED;
    /// Color space to interpret the image in
    VkColorSpaceKHR colorSpace  = VK_COLOR_SPACE_MAX_ENUM_KHR;
    /// View formats to add to the compatibility list
    dakt::span<const VkFormat> viewFormats;
    /// Requires the image to not be relocated in the future
    VkBool32 stableGpuAddress = VK_FALSE;
};

/// @brief Image properties stored in the view
///
/// Used to reduce some pointer chasing.
struct SwvkImageViewImageProperties {
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM;
    VkAccessFlags         access  = 0U;
};

/// @brief Virtual image view
///
/// Stores views for a number of different view types that the defined view is compatible with.
///
/// Owned by the image it was created from. A reference to a view is a reference to its image.
class SwvkImageView {

  public:
    SwvkImageView(SwvkImage* image, const SwvkImageViewKey& key) noexcept;

    ~SwvkImageView()                                       = default;

    SwvkImageView(const SwvkImageView&)                    = delete;
    SwvkImageView(SwvkImageView&&)                         = delete;
    auto operator=(const SwvkImageView&) -> SwvkImageView& = delete;
    auto operator=(SwvkImageView&&) -> SwvkImageView&      = delete;

    void incRef() noexcept;
    void decRef();

    /// @brief Image view descriptor for the default type
    ///
    /// The default view type is guaranteed to be supported by the image view, and should be
    /// preferred over picking a different type.
    /// @returns Image view descriptor
    [[nodiscard]] auto getDescriptor() -> const SwvkDescriptor* {
      return getDescriptor(m_key.viewType);
    }

    /// @brief Image view descriptor for a given view type
    /// @param viewType The requested view type. @c VK_IMAGE_VIEW_TYPE_MAX_ENUM stands for the
    ///                 default type.
    /// @returns The descriptor, or null if the view does not support the requested type
    [[nodiscard]] auto getDescriptor(VkImageViewType viewType) -> const SwvkDescriptor*;

    /// @brief Image view handle for the default type
    ///
    /// The default view type is guaranteed to be supported by the image view, and should be
    /// preferred over picking a different type.
    /// @returns Image view handle
    [[nodiscard]] auto handle() -> VkImageView { return handle(m_key.viewType); }

    /// @brief Image view handle for a given view type
    /// @param viewType The requested view type
    /// @returns The image view handle, or @c VK_NULL_HANDLE if the view does not support the
    ///          requested type
    [[nodiscard]] auto handle(VkImageViewType viewType) -> VkImageView {
      const SwvkDescriptor* pDescriptor = getDescriptor(viewType);

      if (pDescriptor == nullptr) [[unlikely]] {
        return VK_NULL_HANDLE;
      }

      return pDescriptor->legacy.image().imageView;
    }

    /// @brief Image view type
    ///
    /// Convenience method to query the view type in order to check for resource compatibility.
    /// @returns Image view type
    [[nodiscard]] auto type() const noexcept -> VkImageViewType { return m_key.viewType; }

    /// @brief Image view properties
    /// @returns Image view properties
    [[nodiscard]] auto info() const noexcept -> const SwvkImageViewKey& { return m_key; }

    /// @brief Image object
    /// @returns Image object
    [[nodiscard]] auto image() const noexcept -> SwvkImage* { return m_image; }

    /// @brief View format info
    /// @returns View format info
    [[nodiscard]] auto formatInfo() const noexcept -> const SwvkFormatInfo* {
      return lookupFormatInfo(m_key.format);
    }

    /// @brief Mip level size
    ///
    /// Computes the mip level size relative to the first mip level that the view includes.
    /// @param level Mip level
    /// @returns Size of that level
    [[nodiscard]] auto mipLevelExtent(uint32t level) const noexcept -> VkExtent3D;

    /// @brief View subresource range
    ///
    /// Returns the subresource range from the image description. For 2D views of 3D images, this
    /// will return the viewed 3D slices.
    /// @returns View subresource range
    [[nodiscard]] auto subresources() const noexcept -> VkImageSubresourceRange {
      return VkImageSubresourceRange{
       .aspectMask     = m_key.aspects,
       .baseMipLevel   = m_key.mipIndex,
       .levelCount     = m_key.mipCount,
       .baseArrayLayer = m_key.layerIndex,
       .layerCount     = m_key.layerCount,
      };
    }

    /// @brief Actual image subresource range
    ///
    /// Handles 3D images correctly in that it only returns one single array layer. Use this for
    /// barriers.
    /// @returns Image subresource range
    [[nodiscard]] auto imageSubresources() const noexcept -> VkImageSubresourceRange;

    /// @brief Checks whether this view matches another
    /// @param view The other view to check
    /// @returns @c true if the two views have the same subresources
    [[nodiscard]] auto matchesView(const Rc<SwvkImageView>& view) const noexcept -> bool {
      if (this == view.ptr()) {
        return true;
      }

      return m_image
             == view->m_image
             && subresources()
             == view->subresources()
             && m_key.viewType
             == view->m_key.viewType
             && m_key.format
             == view->m_key.format;
    }

    /// @brief Checks whether this view overlaps with another one
    ///
    /// Two views overlap if they were created for the same image and have at least one
    /// subresource in common.
    /// @param view The other view to check
    /// @returns @c true if the two views overlap
    [[nodiscard]] auto checkSubresourceOverlap(const Rc<SwvkImageView>& view) const noexcept
      -> bool {
      if (m_image != view->m_image) [[likely]] {
        return false;
      }

      return vk::checkSubresourceRangeOverlap(imageSubresources(), view->imageSubresources());
    }

    /// @brief Queries the view layout
    ///
    /// If no layout was explicitly specified for the view, this will return a suitable layout for
    /// the given usage.
    /// @returns Image view layout
    [[nodiscard]] auto getLayout() const noexcept -> VkImageLayout;

    /// @brief Checks whether the image is multisampled
    /// @returns @c true if the image is multisampled
    [[nodiscard]] auto isMultisampled() const noexcept -> bool {
      return m_properties.samples > VK_SAMPLE_COUNT_1_BIT;
    }

    /// @brief Checks whether the image has graphics stores
    ///
    /// This may include attachment access for render passes.
    /// @returns @c true if the image has graphics pipeline stores
    [[nodiscard]] auto hasGfxStores() const noexcept -> bool;

  private:
    static constexpr usize kViewCount = static_cast<usize>(VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) + 1U;

    SwvkImage*             m_image    = nullptr;
    SwvkImageViewKey       m_key;

    /// Version of the image storage that @ref m_views were created from
    uint32t                      m_version = 0U;

    SwvkImageViewImageProperties m_properties;

    /// Descriptors by view type, owned by the image storage. Created on demand.
    dakt::array<const SwvkDescriptor*, kViewCount> m_views = {};

    [[nodiscard]] auto createView(VkImageViewType type) const -> const SwvkDescriptor*;

    void               updateViews();

    void               updateProperties() noexcept;
};

/// @brief Virtual image resource
///
/// An image resource consisting of various subresources. Can be accessed by the host if allocated
/// on a suitable memory type and if created with the linear tiling option.
class SwvkImage final : public SwvkPagedResource {
    friend SwvkImageView;

  public:
    /// @brief Creates an image and its backing storage
    /// @throws SwvkError if the image cannot be created or if there is no memory for it
    SwvkImage(SwvkDevice*                device,
              const SwvkImageCreateInfo& createInfo,
              SwvkMemoryAllocator&       allocator,
              VkMemoryPropertyFlags      memFlags);

    /// @brief Creates image object from existing image
    ///
    /// This can be used to create an image object for an implementation-managed image. Make sure to
    /// provide the correct image properties, since otherwise some image operations may fail.
    SwvkImage(SwvkDevice*                device,
              const SwvkImageCreateInfo& createInfo,
              VkImage                    imageHandle,
              SwvkMemoryAllocator&       allocator,
              VkMemoryPropertyFlags      memFlags);

    /// @brief Destroys image
    ///
    /// If this is an implementation-managed image, this will not destroy the Vulkan image.
    ~SwvkImage() override;

    SwvkImage(const SwvkImage&)                    = delete;
    SwvkImage(SwvkImage&&)                         = delete;
    auto operator=(const SwvkImage&) -> SwvkImage& = delete;
    auto operator=(SwvkImage&&) -> SwvkImage&      = delete;

    /// @brief Image handle
    ///
    /// Internal use only.
    /// @returns Image handle
    [[nodiscard]] auto handle() const noexcept -> VkImage {
      m_storage->bindImage();
      return m_image_info.image;
    }

    /// @brief Image properties
    ///
    /// The image create info structure.
    /// @returns Image properties
    [[nodiscard]] auto info() const noexcept -> const SwvkImageCreateInfo& { return m_info; }

    /// @brief Memory type flags
    ///
    /// Use this to determine whether a buffer is mapped to host memory.
    /// @returns Vulkan memory flags
    [[nodiscard]] auto memFlags() const noexcept -> VkMemoryPropertyFlags { return m_memory_flags; }

    /// @brief Queries shader stages that can access this image
    ///
    /// Derived from the pipeline stage mask passed in during creation.
    /// @returns Shader stages that may access this image
    [[nodiscard]] auto getShaderStages() const noexcept -> VkShaderStageFlags {
      return m_shader_stages;
    }

    /// @brief Map pointer
    ///
    /// If the image has been created on a host-visible memory type, its memory is mapped and can
    /// be accessed by the host.
    /// @param offset Byte offset into mapped region
    /// @returns Pointer to mapped memory region, or null if the image is not mapped
    [[nodiscard]] auto mapPtr(VkDeviceSize offset) const noexcept -> void* {
      return m_image_info.mapPtr != nullptr
               ? dakt::next(static_cast<dakt::byte*>(m_image_info.mapPtr),
                            static_cast<ptrdifft>(offset))
               : nullptr;
    }

    /// @brief Image format info
    /// @returns Image format info
    [[nodiscard]] auto formatInfo() const noexcept -> const SwvkFormatInfo* {
      return lookupFormatInfo(m_info.format);
    }

    /// @brief Size of a mipmap level
    /// @param level Mip level
    /// @returns Size of that level
    [[nodiscard]] auto mipLevelExtent(uint32t level) const noexcept -> VkExtent3D {
      return util::computeMipLevelExtent(m_info.extent, level);
    }

    /// @brief Size of a mipmap level of one aspect
    /// @param level Mip level
    /// @param aspect Aspect to consider. Planes of multi-planar formats may be smaller.
    /// @returns Size of that level
    [[nodiscard]] auto mipLevelExtent(uint32t level, VkImageAspectFlags aspect) const noexcept
      -> VkExtent3D {
      return util::computeMipLevelExtent(m_info.extent, level, m_info.format, aspect);
    }

    /// @brief Picks a compatible layout
    ///
    /// Under some circumstances, we have to return a different layout than the one requested.
    /// @param layout The image layout
    /// @returns A compatible image layout
    [[nodiscard]] auto pickLayout(VkImageLayout layout) const noexcept -> VkImageLayout {
      if (m_unified_layout_enabled) {
        return VK_IMAGE_LAYOUT_GENERAL;
      }

      if (m_info.layout
          == VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
          && layout
          != VK_IMAGE_LAYOUT_GENERAL
          && layout
          != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
          && layout
          != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) [[unlikely]] {
        return VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;
      }

      return m_info.tiling == VK_IMAGE_TILING_OPTIMAL ? layout : VK_IMAGE_LAYOUT_GENERAL;
    }

    /// @brief Changes image layout
    ///
    /// Has no effect if layout transitions are disabled for this image.
    /// @param layout New layout
    void setLayout(VkImageLayout layout) noexcept {
      if (!m_unified_layout_enabled) {
        m_info.layout = layout;
      }
    }

    /// @brief Checks whether layout transitions are disabled for this image
    /// @returns @c true if the image will always remain in @c GENERAL.
    [[nodiscard]] auto hasUnifiedLayout() const noexcept -> bool {
      return m_unified_layout_enabled;
    }

    /// @brief Checks whether a subresource is entirely covered
    ///
    /// This can be used to determine whether an image can or should be initialized with
    /// @c VK_IMAGE_LAYOUT_UNDEFINED.
    /// @param subresource The image subresource
    /// @param extent Image extent to check
    [[nodiscard]] auto isFullSubresource(const VkImageSubresourceLayers& subresource,
                                         VkExtent3D extent) const noexcept -> bool {
      return subresource.aspectMask
             == formatInfo()->aspectMask
             && extent
             == mipLevelExtent(subresource.mipLevel);
    }

    /// @brief Checks view format compatibility
    ///
    /// If this returns true, a view with the given format can be safely created for this image.
    /// @param format The format to check
    /// @returns @c true if the format is compatible
    [[nodiscard]] auto isViewCompatible(VkFormat format) const noexcept -> bool;

    /// @brief Memory object
    /// @returns Backing memory
    [[nodiscard]] auto getMemoryInfo() const noexcept -> SwvkResourceMemoryInfo {
      return m_storage->getMemoryInfo();
    }

    /// @brief Get full subresource range of the image
    /// @returns Resource range of the whole image
    [[nodiscard]] auto getAvailableSubresources() const noexcept -> VkImageSubresourceRange {
      return VkImageSubresourceRange{
       .aspectMask     = formatInfo()->aspectMask,
       .baseMipLevel   = 0U,
       .levelCount     = m_info.mipLevels,
       .baseArrayLayer = 0U,
       .layerCount     = m_info.numLayers,
      };
    }

    /// @brief Checks whether the image can be relocated
    ///
    /// Images that are imported from a different API, mapped to host address space, or that were
    /// required to have a stable GPU address cannot be relocated.
    /// @returns @c true if the image can be relocated
    [[nodiscard]] auto canRelocate() const noexcept -> bool {
      return m_image_info.mapPtr == nullptr && !m_stable_address;
    }

    /// @brief Allocates new backing storage with constraints
    /// @param mode Allocation mode flags
    /// @returns The new storage, or null if the image cannot be relocated or if there is no memory
    ///          that meets the constraints
    [[nodiscard]] auto relocateStorage(SwvkAllocationModes mode)
      -> Rc<SwvkResourceAllocation> override;

    /// @brief Creates image resource
    ///
    /// The returned image can be used as backing storage.
    /// @returns New underlying image resource
    [[nodiscard]] auto allocateStorage() -> Rc<SwvkResourceAllocation>;

    /// @brief Creates image resource with extra usage
    ///
    /// Creates new backing storage with additional usage flags enabled. Useful to expand on usage
    /// flags after creation.
    /// @param usageInfo Usage flags to add
    /// @param mode Allocation constraints
    /// @returns New underlying image resource
    [[nodiscard]] auto allocateStorageWithUsage(const SwvkImageUsageInfo& usageInfo,
                                                SwvkAllocationModes       mode)
      -> Rc<SwvkResourceAllocation>;

    /// @brief Assigns backing storage to the image
    ///
    /// Implicitly invalidates all image views.
    /// @param resource New backing storage, not null
    /// @returns Previous backing storage
    auto assignStorage(Rc<SwvkResourceAllocation>&& resource) -> Rc<SwvkResourceAllocation>;

    /// @brief Assigns backing storage to the image with extra usage
    ///
    /// Implicitly invalidates all image views, unless @p resource is the current storage and
    /// nothing that affects views is changed.
    /// @param resource New backing storage, not null
    /// @param usageInfo Added usage info
    /// @returns Previous backing storage
    auto assignStorageWithUsage(Rc<SwvkResourceAllocation>&& resource,
                                const SwvkImageUsageInfo& usageInfo) -> Rc<SwvkResourceAllocation>;

    /// @brief Retrieves current backing storage
    /// @returns Backing storage for this image
    [[nodiscard]] auto storage() const noexcept -> Rc<SwvkResourceAllocation> { return m_storage; }

    /// @brief Retrieves resource ID for barrier tracking
    /// @returns Unique resource ID
    [[nodiscard]] auto getResourceId() const noexcept -> bit::Uint48T {
      // The low bits of an aligned address carry no information
      return bit::Uint48T(dakt::bit_cast<uintptrt>(m_storage.ptr())
                          / alignof(SwvkResourceAllocation));
    }

    /// @brief Computes virtual offset of a subresource
    ///
    /// Used for hazard tracking. Ignores the aspect mask and only takes the mip level and array
    /// layer into account.
    /// @param mip Mip level index
    /// @param layer Array layer index
    [[nodiscard]] auto getSubresourceStartAddress(uint32t mip, uint32t layer) const noexcept
      -> uint64t {
      // Put layers within the same mip into a contiguous range. This works well for not only
      // transfer operations but also most image view use cases.
      return uint64t{(m_info.numLayers * mip) + layer} << kSubresourceAddressBits;
    }

    /// @brief Computes virtual offset of the end of a subresource
    /// @param mip Mip level index
    /// @param layer Array layer index
    [[nodiscard]] auto getSubresourceEndAddress(uint32t mip, uint32t layer) const noexcept
      -> uint64t {
      return getSubresourceStartAddress(mip, layer) + (uint64t{1U} << kSubresourceAddressBits) - 1U;
    }

    /// @brief Computes virtual offset of a specific image region
    ///
    /// Used for more granular hazard tracking. This interleaves coordinate bits in order to
    /// compute a unique address for each pixel.
    /// @param mip Mip level index
    /// @param layer Array layer index
    /// @param coord Pixel coordinate within the subresource
    [[nodiscard]] auto
    getSubresourceAddressAt(uint32t mip, uint32t layer, VkOffset3D coord) const noexcept -> uint64t;

    /// @brief Creates or retrieves an image view
    /// @param info Image view create info
    /// @returns The view with these properties
    [[nodiscard]] auto createView(const SwvkImageViewKey& info) -> Rc<SwvkImageView>;

    /// @brief Checks whether an image subresource is initialized
    /// @param subresource The subresource to query
    /// @returns @c true if the given subresource is initialized
    [[nodiscard]] auto isInitialized(const VkImageSubresource& subresource) const noexcept -> bool;

    /// @brief Checks whether subresources are initialized
    /// @param subresources Subresource range
    /// @returns @c true if the subresources are initialized
    [[nodiscard]] auto isInitialized(const VkImageSubresourceRange& subresources) const noexcept
      -> bool;

    /// @brief Queries current layout of an image subresource
    /// @param subresource The subresource. Note that the aspect mask must not have multiple planes
    ///                    set for planar images.
    /// @returns Current layout of the given image subresource
    [[nodiscard]] auto queryLayout(const VkImageSubresource& subresource) const noexcept
      -> VkImageLayout {
      if (m_global_layout != VK_IMAGE_LAYOUT_MAX_ENUM) {
        return m_global_layout;
      }

      return m_local_layouts[computeSubresourceIndex(subresource)];
    }

    /// @brief Queries current layout of a subresource range
    ///
    /// If layouts diverge, this returns @c VK_IMAGE_LAYOUT_MAX_ENUM, and individual subresources
    /// must be queried manually.
    /// @param subresources Subresource range to query
    /// @returns Current layout of the subresource range
    [[nodiscard]] auto queryLayout(const VkImageSubresourceRange& subresources) const noexcept
      -> VkImageLayout;

    /// @brief Updates per-subresource layout tracking
    /// @param subresources Subresource range to transition
    /// @param layout New layout for the subresource range
    void trackLayout(const VkImageSubresourceRange& subresources, VkImageLayout layout);

    /// @brief Sets debug name for the backing resource
    ///
    /// Has no effect unless debug names are enabled.
    /// @param name New debug name
    void setDebugName(const char* name) override;

    /// @brief Retrieves debug name
    /// @returns Debug name
    [[nodiscard]] auto getDebugName() const -> const char* override { return m_debug_name.c_str(); }

  private:
    /// Size of the virtual address range of a subresource, as a power of two
    static constexpr uint32t kSubresourceAddressBits = 48U;

    static constexpr usize   kEmbeddedViewFormats    = 4U;
    static constexpr usize   kEmbeddedLayouts        = 16U;

    Rc<vk::DeviceFn>         m_vkd;
    VkMemoryPropertyFlags    m_memory_flags  = 0U;
    VkShaderStageFlags       m_shader_stages = 0U;

    /// The view formats point into @ref m_view_formats
    SwvkImageCreateInfo m_info;

    /// Incremented whenever existing views become invalid
    uint32t                                     m_version                  = 0U;

    bool                                        m_stable_address           = false;

    bool                                        m_unified_layout_enabled   = false;
    bool                                        m_unified_layout_available = false;

    SwvkResourceImageInfo                       m_image_info;

    Rc<SwvkResourceAllocation>                  m_storage;

    SmallVector<VkFormat, kEmbeddedViewFormats> m_view_formats;

    /// Layout of the whole image, or @c VK_IMAGE_LAYOUT_MAX_ENUM if subresources differ
    VkImageLayout m_global_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    /// Layout of each subresource. Only valid while there is no global layout.
    SmallVector<VkImageLayout, kEmbeddedLayouts>                           m_local_layouts;

    Mutex                                                                  m_view_mutex;
    dakt::unordered_map<SwvkImageViewKey, SwvkImageView, SwvkHash, SwvkEq> m_views;

    dakt::string                                                           m_debug_name;

    /// @brief Creates backing storage
    /// @param usageInfo Usage flags to add
    /// @param mode Allocation constraints
    /// @param canDeferBind Whether the first use of the storage may bind the image to its memory
    [[nodiscard]] auto createStorage(const SwvkImageUsageInfo& usageInfo,
                                     SwvkAllocationModes       mode,
                                     bool canDeferBind) -> Rc<SwvkResourceAllocation>;

    void               updateDebugName();

    [[nodiscard]] auto createDebugName(const char* name) const -> dakt::string;

    [[nodiscard]] auto getImageCreateInfo(const SwvkImageUsageInfo& usageInfo) const noexcept
      -> VkImageCreateInfo;

    void               copyFormatList(dakt::span<const VkFormat> formats);

    [[nodiscard]] auto canUseUnifiedLayout(const SwvkDevice& device) const noexcept -> bool;

    /// @returns How well the current storage fits what was asked for
    [[nodiscard]] auto getStorageResidency() const noexcept -> SwvkResourceResidency;

    [[nodiscard]] auto computeSubresourceIndex(const VkImageSubresource& subresource) const noexcept
      -> uint32t {
      return subresource.arrayLayer
             + (m_info.numLayers
                * (subresource.mipLevel
                   + (m_info.mipLevels * vk::getPlaneIndex(subresource.aspectMask))));
    }

    [[nodiscard]] auto computeSubresourceCount() const noexcept -> uint32t {
      return m_info.numLayers * m_info.mipLevels * vk::getPlaneCount(formatInfo()->aspectMask);
    }

    /// @brief Goes through the entries of @ref m_local_layouts that belong to a range
    /// @param subresources Subresource range
    /// @param fn Called with the index of each subresource until it returns @c false
    /// @returns Whether every call returned @c true
    template <typename Fn>
    auto allOfSubresources(const VkImageSubresourceRange& subresources, const Fn& fn) const -> bool;
};

/// @brief Image relocation info
struct SwvkRelocateImageInfo {
    /// Image object. Stores metadata.
    Rc<SwvkImage> image;
    /// Backing storage to copy to
    Rc<SwvkResourceAllocation> storage;
    /// Additional image usage
    SwvkImageUsageInfo usageInfo;
};

DAKTLIB_ALWAYS_INLINE inline void SwvkImageView::incRef() noexcept {
  m_image->incRef();
}

DAKTLIB_ALWAYS_INLINE inline void SwvkImageView::decRef() {
  m_image->decRef();
}

inline auto SwvkImageView::imageSubresources() const noexcept -> VkImageSubresourceRange {
  VkImageSubresourceRange result = subresources();

  if (m_image->info().type == VK_IMAGE_TYPE_3D) [[unlikely]] {
    result.baseArrayLayer = 0U;
    result.layerCount     = 1U;
  }

  return result;
}

inline auto SwvkImageView::mipLevelExtent(uint32t level) const noexcept -> VkExtent3D {
  return m_image->mipLevelExtent(level + m_key.mipIndex, m_key.aspects);
}

inline auto SwvkImageView::getDescriptor(VkImageViewType viewType) -> const SwvkDescriptor* {
  viewType = viewType != VK_IMAGE_VIEW_TYPE_MAX_ENUM ? viewType : m_key.viewType;

  if (m_version < m_image->m_version) [[unlikely]] {
    updateViews();
  }

  const SwvkDescriptor*& view = m_views[static_cast<usize>(viewType)];

  if (view == nullptr) [[unlikely]] {
    view = createView(viewType);
  }

  return view;
}

inline auto SwvkImageView::getLayout() const noexcept -> VkImageLayout {
  return m_image->pickLayout(m_key.layout);
}

inline auto SwvkImageView::hasGfxStores() const noexcept -> bool {
  constexpr VkAccessFlags kStoreAccess = VK_ACCESS_SHADER_WRITE_BIT
                                         | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                         | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

  return (m_properties.access & kStoreAccess) != 0U && m_image->hasGfxStores();
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_IMAGE_HXX
