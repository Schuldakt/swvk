/// @file common_texture.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief The part that 2D, cube and volume textures and plain surfaces have in common
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_D3D9_COMMON_TEXTURE_HXX
#define SWVK_D3D9_COMMON_TEXTURE_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <limits>
#include <span>
#include <utility>

#include <com/include.hxx>
#include <d3d9/caps.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/util.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/format.hxx>
#include <swtor-vk/image.hxx>
#include <swtor-vk/util.hxx>
#include <util/math.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class D3D9DeviceEx;

/// @brief Image memory mapping mode
///
/// Determines how exactly @c LockBox will behave when mapping an image.
enum class D3D9CommonTextureMapMode : uint8t {
  kNone,      ///< No mapping available
  kBacked,    ///< Mapped image through buffer
  kSystemMem, ///< Only a buffer, no image
};

/// @brief Common texture description
///
/// Contains all members that can be defined for 2D, cube and 3D textures.
struct D3D9CommonTextureDesc {
    UINT                width              = 0U;
    UINT                height             = 0U;
    UINT                depth              = 0U;
    UINT                arraySize          = 0U;
    UINT                mipLevels          = 0U;
    DWORD               usage              = 0U;
    D3D9Format          format             = D3D9Format::kUnknown;
    D3DPOOL             pool               = D3DPOOL_DEFAULT;
    D3DMULTISAMPLE_TYPE multiSample        = D3DMULTISAMPLE_NONE;
    DWORD               multisampleQuality = 0U;
    bool                discard            = false;
    bool                isBackBuffer       = false;
    bool                isAttachmentOnly   = false;
    bool                isLockable         = false;
};

/// @brief The views of an image with and without sRGB conversion
struct D3D9ColorView {
    Rc<SwvkImageView>  color;
    Rc<SwvkImageView>  srgb;

    [[nodiscard]] auto pick(bool isSrgb) noexcept -> Rc<SwvkImageView>& {
      return isSrgb ? srgb : color;
    }

    [[nodiscard]] auto pick(bool isSrgb) const noexcept -> const Rc<SwvkImageView>& {
      return isSrgb ? srgb : color;
    }
};

template <typename T> using D3D9SubresourceArray = dakt::array<T, caps::kMaxSubresources>;

using D3D9SubresourceBitset                      = dakt::bitset<caps::kMaxSubresources>;

/// @brief Image, mapping buffer and state of a texture or surface
class D3D9CommonTexture {

  public:
    /// Stands for all layers of a texture where a single one can be given
    static constexpr UINT kAllLayers = dakt::numeric_limits<UINT>::max();

    /// @param device The device
    /// @param desc Texture description, normalized by @ref normalizeTextureProperties
    /// @param resourceType Resource type
    /// @param importedPointer Memory of the application that a texture in system memory uses
    ///                        instead of its own, or @c nullptr
    /// @throws SwvkError if the image cannot be created
    D3D9CommonTexture(D3D9DeviceEx*                device,
                      const D3D9CommonTextureDesc& desc,
                      D3DRESOURCETYPE              resourceType,
                      void*                        importedPointer);

    /// @brief Destroys the texture
    ///
    /// Tells the device that a resource in @c D3DPOOL_DEFAULT is gone. Whoever creates one has to
    /// call @c D3D9DeviceEx::incrementLosableCounter.
    ~D3D9CommonTexture();

    D3D9CommonTexture(const D3D9CommonTexture&)                    = delete;
    D3D9CommonTexture(D3D9CommonTexture&&)                         = delete;
    auto operator=(const D3D9CommonTexture&) -> D3D9CommonTexture& = delete;
    auto operator=(D3D9CommonTexture&&) -> D3D9CommonTexture&      = delete;

    /// @returns The parent device
    [[nodiscard]] auto device() const noexcept -> D3D9DeviceEx* { return m_device; }

    /// @returns Texture properties
    [[nodiscard]] auto desc() const noexcept -> const D3D9CommonTextureDesc& { return m_desc; }

    /// @returns Number of samples that the texture really has
    ///
    /// The description has the number that the application asked for, which differs if there is DLAA.
    /// Whatever the application is told or refused depends on the description, and
    /// whatever is drawn or copied on this.
    [[nodiscard]] auto getSampleCount() const noexcept -> VkSampleCountFlagBits {
      return m_sample_count;
    }

    /// @returns The Vulkan format of the resource
    [[nodiscard]] auto getFormatMapping() const noexcept -> const D3D9VkFormatMapping& {
      return m_mapping;
    }

    /// @returns Number of subresources
    [[nodiscard]] auto countSubresources() const noexcept -> UINT {
      return m_desc.arraySize * m_desc.mipLevels;
    }

    [[nodiscard]] auto getMapMode() const noexcept -> D3D9CommonTextureMapMode {
      return m_map_mode;
    }

    /// @returns The image, @c nullptr if the map mode is @c kSystemMem
    [[nodiscard]] auto getImage() const noexcept -> const Rc<SwvkImage>& { return m_image; }

    /// @brief Gets the memory that @c LockRect and @c LockBox hand out
    ///
    /// This works regardless of the map mode used by this texture.
    /// @param subresource Subresource index
    /// @returns The memory, or @c nullptr if there is none
    [[nodiscard]] auto getData(UINT subresource) -> void*;

    /// @brief Gets the memory of a subresource and of everything behind it
    /// @param subresource Subresource index
    /// @returns The memory, empty if there is none
    [[nodiscard]] auto getDataBytes(UINT subresource) -> dakt::span<dakt::byte>;

    [[nodiscard]] auto getBuffer() const noexcept -> const Rc<SwvkBuffer>& { return m_buffer; }

    /// @returns The part of the mapping buffer that belongs to a subresource
    [[nodiscard]] auto getBufferSlice(UINT subresource) -> SwvkBufferSlice;

    /// @brief Computes subresource from the subresource index
    ///
    /// Used by some functions that operate on only one subresource, such as @c UpdateSurface.
    /// @param aspect The image aspect
    /// @param subresource Subresource index
    [[nodiscard]] auto getSubresourceFromIndex(VkImageAspectFlags aspect,
                                               UINT               subresource) const noexcept
      -> VkImageSubresource;

    /// @brief Normalizes and validates texture description
    ///
    /// Fills in undefined values and validates the texture parameters. Any error returned by this
    /// method should be forwarded to the application.
    /// @param device The device
    /// @param resourceType Resource type
    /// @param [in,out] desc Texture description
    /// @returns @c D3D_OK if the parameters are valid
    [[nodiscard]] static auto normalizeTextureProperties(D3D9DeviceEx&          device,
                                                         D3DRESOURCETYPE        resourceType,
                                                         D3D9CommonTextureDesc& desc) -> HRESULT;

    /// @brief Validates the usage flags in the @c Create...Ex functions
    /// @param usage Usage flags passed to the create function
    /// @param hasSharedHandle Whether a shared handle was passed to the create function
    /// @returns Whether the flags are fine in combination with the handle
    [[nodiscard]] static constexpr auto validateExUsages(DWORD usage, bool hasSharedHandle) noexcept
      -> bool {
      constexpr DWORD kSharedUsages =
        D3DUSAGE_RESTRICT_SHARED_RESOURCE | D3DUSAGE_RESTRICT_SHARED_RESOURCE_DRIVER;

      // The new Create functions added in 9Ex only accept the new usage flags added with 9Ex.
      // Yes, it actually fails when explicitly passing D3DUSAGE_RENDERTARGET in
      // CreateRenderTargetEx and D3DUSAGE_DEPTHSTENCIL in CreateDepthStencilSurfaceEx.
      if ((usage & ~(D3DUSAGE_RESTRICTED_CONTENT | kSharedUsages)) != 0U) [[unlikely]] {
        return false;
      }

      // The shared flags only work if a shared handle is passed
      return (usage & kSharedUsages) == 0U || hasSharedHandle;
    }

    /// @returns Whether a texture with the given description has a Vulkan image
    [[nodiscard]] static constexpr auto usesImage(const D3D9CommonTextureDesc& desc) noexcept
      -> bool {
      return desc.pool
             != D3DPOOL_SYSTEMMEM
             && desc.pool
             != D3DPOOL_SCRATCH
             && desc.format
             != D3D9Format::kNullFormat;
    }

    /// @returns Whether the texture is to be depth compared
    [[nodiscard]] auto isShadow() const noexcept -> bool { return m_shadow; }

    /// @returns Whether the texture is a cube map
    [[nodiscard]] auto isCube() const noexcept -> bool { return m_type == D3DRTYPE_CUBETEXTURE; }

    [[nodiscard]] auto isVolume() const noexcept -> bool {
      return m_type == D3DRTYPE_VOLUMETEXTURE;
    }

    /// @returns Whether the texture emulates an UNORM format with D32f
    [[nodiscard]] auto isUpgradedToD32f() const noexcept -> bool { return m_upgraded_to_d32f; }

    /// @returns Whether the format of the texture supports the FETCH4 hack
    [[nodiscard]] auto supportsFetch4() const noexcept -> bool { return m_supports_fetch4; }

    /// @returns Whether the texture has the format NULL, which has no contents
    [[nodiscard]] auto isNull() const noexcept -> bool {
      return m_desc.format == D3D9Format::kNullFormat;
    }

    /// @returns The subresource index of a given face and mip level
    [[nodiscard]] auto calcSubresource(UINT face, UINT mipLevel) const noexcept -> UINT {
      return (face * m_desc.mipLevels) + mipLevel;
    }

    /// @brief Destroys the mapping buffer
    void destroyBuffer() {
      m_buffer = nullptr;
      markAllNeedReadback();
    }

    [[nodiscard]] auto isDynamic() const noexcept -> bool {
      return (m_desc.usage & D3DUSAGE_DYNAMIC) != 0U;
    }

    /// @returns Whether the texture is in a managed pool
    [[nodiscard]] auto isManaged() const noexcept -> bool { return isPoolManaged(m_desc.pool); }

    [[nodiscard]] auto isRenderTarget() const noexcept -> bool {
      return (m_desc.usage & D3DUSAGE_RENDERTARGET) != 0U;
    }

    [[nodiscard]] auto isDepthStencil() const noexcept -> bool {
      return (m_desc.usage & D3DUSAGE_DEPTHSTENCIL) != 0U;
    }

    /// @returns Whether the texture is to have automatic mip generation
    [[nodiscard]] auto isAutomaticMip() const noexcept -> bool {
      return (m_desc.usage & D3DUSAGE_AUTOGENMIPMAP) != 0U;
    }

    /// @returns Whether sRGB views can be created
    [[nodiscard]] auto isSrgbCompatible() const noexcept -> bool {
      return m_mapping.formatSrgb() != VK_FORMAT_UNDEFINED;
    }

    /// @returns The format in which samples are averaged. Only for textures that have an image.
    ///
    /// Microsoft's runtime averages linear light in the 8-bit formats that have an sRGB variant,
    /// whatever the render states are, and stored values in all others. Upstream always does the
    /// latter.
    [[nodiscard]] auto getResolveFormat() const noexcept -> VkFormat {
      return isSrgbCompatible() ? m_mapping.formatSrgb() : m_image->info().format;
    }

    /// @brief Recreates the main view of the sampler with a specific LOD
    ///
    /// @c SetLOD only works on managed textures, so this is fine.
    void createSampleView(UINT lod);

    /// @returns The extent of the top-level mip
    [[nodiscard]] auto getExtent() const noexcept -> VkExtent3D {
      return {.width = m_desc.width, .height = m_desc.height, .depth = m_desc.depth};
    }

    /// @returns The extent of a subresource
    [[nodiscard]] auto getExtentMip(UINT subresource) const noexcept -> VkExtent3D {
      return util::computeMipLevelExtent(getExtent(), subresource % m_desc.mipLevels);
    }

    /// @returns Whether the texture had been marked before
    auto markTransitionedToHazardLayout() noexcept -> bool {
      return dakt::exchange(m_transitioned_to_hazard_layout, true);
    }

    [[nodiscard]] auto hasBeenTransitionedToHazardLayout() const noexcept -> bool {
      return m_transitioned_to_hazard_layout;
    }

    [[nodiscard]] auto getType() const noexcept -> D3DRESOURCETYPE { return m_type; }

    /// @returns Layout of the format in memory, also if there is no Vulkan format for it
    [[nodiscard]] auto getFormatInfo() const -> const SwvkFormatInfo&;

    [[nodiscard]] auto getPlaneCount() const -> uint32t;

    [[nodiscard]] auto getPool() const noexcept -> D3DPOOL { return m_desc.pool; }

    void               setLocked(UINT subresource, bool value) { m_locked[subresource] = value; }

    [[nodiscard]] auto isLocked(UINT subresource) const -> bool { return m_locked[subresource]; }

    [[nodiscard]] auto isAnySubresourceLocked() const noexcept -> bool { return m_locked.any(); }

    void setNeedsReadback(UINT subresource, bool value) { m_needs_readback[subresource] = value; }

    [[nodiscard]] auto needsReadback(UINT subresource) const -> bool {
      return m_needs_readback[subresource];
    }

    [[nodiscard]] auto needsAnyReadback() const noexcept -> bool { return m_needs_readback.any(); }

    void               markAllNeedReadback() noexcept { m_needs_readback.set(); }

    [[nodiscard]] auto getSampleView(bool isSrgb) const noexcept -> const Rc<SwvkImageView>& {
      return m_sample_view.pick(isSrgb && isSrgbCompatible());
    }

    /// @brief Creates an image view
    /// @param layer Array layer, or @ref kAllLayers
    /// @param lod First mip level
    /// @param usage What the view is used for
    /// @param layout Image layout the view is used with
    /// @param isSrgb Whether to use the sRGB format
    [[nodiscard]] auto
    createView(UINT layer, UINT lod, VkImageUsageFlags usage, VkImageLayout layout, bool isSrgb)
      -> Rc<SwvkImageView>;

    void setAllNeedUpload() {
      if (!isAutomaticMip()) [[likely]] {
        m_needs_upload.set();
        return;
      }

      for (UINT face = 0U; face < m_desc.arraySize; ++face) {
        for (UINT mipLevel = 0U; mipLevel < m_exposed_mip_levels; ++mipLevel) {
          setNeedsUpload(calcSubresource(face, mipLevel), true);
        }
      }
    }

    void setNeedsUpload(UINT subresource, bool value) { m_needs_upload[subresource] = value; }

    [[nodiscard]] auto needsUpload(UINT subresource) const -> bool {
      return m_needs_upload[subresource];
    }

    [[nodiscard]] auto needsAnyUpload() const noexcept -> bool { return m_needs_upload.any(); }

    void               setNeedsMipGen(bool value) noexcept { m_needs_mip_gen = value; }

    [[nodiscard]] auto needsMipGen() const noexcept -> bool { return m_needs_mip_gen; }

    /// @returns Bits that can be set in the stencil values of the texture. All others are clear.
    [[nodiscard]] auto getStencilBits() const noexcept -> uint32t { return m_stencil_bits; }

    /// @brief Takes note of a command that writes to a part of the stencil values
    void addStencilBits(uint32t bits) noexcept { m_stencil_bits |= bits; }

    /// @brief Takes note of a command that replaces all stencil values
    void setStencilBits(uint32t bits) noexcept { m_stencil_bits = bits; }

    /// @returns Number of mip levels the application can see: 1 if they are generated
    [[nodiscard]] auto exposedMipLevels() const noexcept -> DWORD { return m_exposed_mip_levels; }

    void               setMipFilter(D3DTEXTUREFILTERTYPE filter) noexcept { m_mip_filter = filter; }

    [[nodiscard]] auto getMipFilter() const noexcept -> D3DTEXTUREFILTERTYPE {
      return m_mip_filter;
    }

    /// @brief Uploads a managed texture
    void preLoadAll();

    /// @brief Uploads a subresource of a managed texture
    void preLoadSubresource(UINT subresource);

    /// @brief Extends the dirty box of a layer
    /// @param dirtyBox The box, which is ignored if it is empty, or @c nullptr for everything
    /// @param layer Array layer
    void addDirtyBox(const D3DBOX* dirtyBox, uint32t layer) noexcept {
      D3DBOX& current = m_dirty_boxes[layer];

      if (dirtyBox == nullptr) {
        current = {
         .Left   = 0U,
         .Top    = 0U,
         .Right  = m_desc.width,
         .Bottom = m_desc.height,
         .Front  = 0U,
         .Back   = m_desc.depth,
        };
        return;
      }

      D3DBOX box = *dirtyBox;

      if (box.Right <= box.Left || box.Bottom <= box.Top || box.Back <= box.Front) {
        return;
      }

      box.Right  = dakt::min(box.Right, m_desc.width);
      box.Bottom = dakt::min(box.Bottom, m_desc.height);
      box.Back   = dakt::min(box.Back, m_desc.depth);

      if (current.Left == current.Right) {
        current = box;
        return;
      }

      current.Left   = dakt::min(current.Left, box.Left);
      current.Right  = dakt::max(current.Right, box.Right);
      current.Top    = dakt::min(current.Top, box.Top);
      current.Bottom = dakt::max(current.Bottom, box.Bottom);
      current.Front  = dakt::min(current.Front, box.Front);
      current.Back   = dakt::max(current.Back, box.Back);
    }

    void               clearDirtyBoxes() noexcept { m_dirty_boxes.fill({}); }

    [[nodiscard]] auto getDirtyBox(uint32t layer) const noexcept -> const D3DBOX& {
      return m_dirty_boxes[layer];
    }

    [[nodiscard]] static auto getImageTypeFromResourceType(D3DRESOURCETYPE type) -> VkImageType;

    /// @param type Resource type
    /// @param layer Array layer, or @ref kAllLayers
    [[nodiscard]] static auto getImageViewTypeFromResourceType(D3DRESOURCETYPE type, UINT layer)
      -> VkImageViewType;

    /// @brief Tracks sequence number for a given subresource
    ///
    /// Stores which CS chunk the resource was last used on.
    /// @param subresource Subresource index
    /// @param seq Sequence number
    void trackMappingBufferSequenceNumber(UINT subresource, uint64t seq) noexcept {
      if (subresource < m_seqs.size()) {
        m_seqs[subresource] = seq;
      }
    }

    /// @returns Which CS chunk the subresource was last used on
    [[nodiscard]] auto getMappingBufferSequenceNumber(UINT subresource) const noexcept -> uint64t {
      return subresource < m_seqs.size() ? m_seqs[subresource] : 0U;
    }

    /// @returns Size of packed subresource level in bytes
    [[nodiscard]] auto getSubresourceSize(UINT subresource) const -> VkDeviceSize;

    /// @returns Size of the mapping buffer in bytes
    [[nodiscard]] auto getTotalSize() const noexcept -> uint32t {
      // Add a tiny amount of padding at the end because some games read or write out of bounds.
      // Medieval: Total War 1 for example seems to have an off-by-one bug in copying data for a
      // managed texture.
      return align(m_total_size + 1U, kCacheLineSize);
    }

    /// @brief Creates the mapping buffer if necessary
    /// @param initialize Whether to copy over existing data, or clear if there is no data
    /// @returns The mapping buffer
    auto               ensureBufferExists(bool initialize = true) -> const Rc<SwvkBuffer>&;

    [[nodiscard]] auto getImportedPointer() const noexcept -> void* { return m_imported_pointer; }

    void               copyBufferToImportedPointer();

  private:
    /// Every face of a cube texture
    static constexpr usize        kMaxLayers = 6U;

    D3D9DeviceEx*                 m_device;
    D3D9CommonTextureDesc         m_desc;
    D3DRESOURCETYPE               m_type;

    Rc<SwvkImage>                 m_image;
    Rc<SwvkBuffer>                m_buffer;
    void*                         m_imported_pointer     = nullptr;

    D3D9SubresourceArray<uint64t> m_seqs                 = {};
    D3D9SubresourceArray<uint32t> m_memory_offset        = {};

    /// Size of the image, as reported to the device
    int64t                          m_size               = 0;
    uint32t                         m_total_size         = 0U;
    DWORD                           m_exposed_mip_levels = 0U;

    D3D9VkFormatMapping             m_mapping;
    D3D9ColorView                   m_sample_view;

    D3D9SubresourceBitset           m_locked;
    D3D9SubresourceBitset           m_needs_readback;
    D3D9SubresourceBitset           m_needs_upload;

    dakt::array<D3DBOX, kMaxLayers> m_dirty_boxes      = {};

    D3DTEXTUREFILTERTYPE            m_mip_filter       = D3DTEXF_LINEAR;
    D3D9CommonTextureMapMode        m_map_mode         = D3D9CommonTextureMapMode::kNone;

    VkSampleCountFlagBits           m_sample_count     = VK_SAMPLE_COUNT_1_BIT;

    bool                            m_shadow           = false;
    bool                            m_upgraded_to_d32f = false;
    bool                            m_supports_fetch4  = false;
    bool                            m_transitioned_to_hazard_layout = false;
    bool                            m_needs_mip_gen                 = false;
    /// New images are filled with zeroes
    uint32t m_stencil_bits                                          = 0U;

    /// @returns The image, or @c nullptr if the driver does not support it
    [[nodiscard]] auto        createPrimaryImage() const -> Rc<SwvkImage>;

    [[nodiscard]] auto        determineSampleCount() const noexcept -> VkSampleCountFlagBits;

    [[nodiscard]] auto        determineShadowState() const noexcept -> bool;

    [[nodiscard]] auto        determineFetch4Compatibility() const noexcept -> bool;

    [[nodiscard]] auto        checkImageSupport(const SwvkImageCreateInfo& imageInfo,
                                                VkImageTiling              tiling) const -> bool;

    [[nodiscard]] auto        determineMapMode() const noexcept -> D3D9CommonTextureMapMode;

    [[nodiscard]] static auto optimizeLayout(VkImageUsageFlags usage) noexcept -> VkImageLayout;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_D3D9_COMMON_TEXTURE_HXX
