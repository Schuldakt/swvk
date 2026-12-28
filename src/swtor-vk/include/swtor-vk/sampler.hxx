/// @file sampler.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Samplers, their descriptors and the pool that creates and recycles them
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_SAMPLER_HXX
#define SWVK_SWTOR_VK_SAMPLER_HXX

#include <core/config>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <optional>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include <rc/rc_ptr.hxx>
#include <swtor-vk/buffer.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/descriptor_heap.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/memory.hxx>
#include <util/bit.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
class SwvkSamplerPool;

/// @brief Packed sampler properties
///
/// Four 32-bit words without padding. The members hold the values of the Vulkan enums, or
/// fixed-point numbers. Set them through @ref SwvkSamplerKey.
struct SwvkSamplerProperties {
    uint32t minFilter     : 1  = 0U;
    uint32t magFilter     : 1  = 0U;
    uint32t mipMode       : 1  = 0U;
    uint32t anisotropy    : 5  = 0U;

    uint32t addressU      : 3  = 0U;
    uint32t addressV      : 3  = 0U;
    uint32t addressW      : 3  = 0U;
    uint32t hasBorder     : 1  = 0U;

    /// Signed, with 8 fractional bits
    uint32t lodBias       : 14 = 0U;

    /// With 8 fractional bits
    uint32t minLod        : 12 = 0U;
    uint32t maxLod        : 12 = 0U;

    uint32t compareEnable : 1  = 0U;
    uint32t compareOp     : 3  = 0U;
    uint32t reduction     : 2  = 0U;
    uint32t pixelCoord    : 1  = 0U;
    uint32t legacyCube    : 1  = 0U;

    uint32t viewSwizzleR  : 4  = 0U;
    uint32t viewSwizzleG  : 4  = 0U;
    uint32t viewSwizzleB  : 4  = 0U;
    uint32t viewSwizzleA  : 4  = 0U;
    uint32t reserved0     : 16 = 0U;

    uint32t viewFormat         = 0U;
};

/// @brief Sampler key
///
/// Stores packed sampler properties in a way that can be reasonably efficiently used with a hash
/// map.
struct SwvkSamplerKey {
    /// Fixed-point format of the level of detail limits and bias
    static constexpr int32t kLodIntBits     = 4;
    static constexpr int32t kLodBiasIntBits = 6;
    static constexpr int32t kLodFracBits    = 8;

    SwvkSamplerProperties   properties;

    /// Only relevant if an address mode uses the border color
    VkClearColorValue borderColor = {};

    void              setFilter(VkFilter min, VkFilter mag, VkSamplerMipmapMode mip) noexcept {
      properties.minFilter = static_cast<uint32t>(min);
      properties.magFilter = static_cast<uint32t>(mag);
      properties.mipMode   = static_cast<uint32t>(mip);
    }

    /// @param anisotropy Maximum anisotropy, clamped to 16. 0 turns anisotropic filtering off.
    void setAniso(uint32t anisotropy) noexcept {
      constexpr uint32t kMaxAnisotropy = 16U;
      properties.anisotropy            = dakt::min(anisotropy, kMaxAnisotropy);
    }

    void setDepthCompare(bool enable, VkCompareOp op) noexcept {
      properties.compareEnable = enable ? 1U : 0U;
      properties.compareOp     = enable ? static_cast<uint32t>(op) : 0U;
    }

    void setReduction(VkSamplerReductionMode reduction) noexcept {
      properties.reduction = static_cast<uint32t>(reduction);
    }

    void setUsePixelCoordinates(bool enable) noexcept { properties.pixelCoord = enable ? 1U : 0U; }

    /// @param enable Whether to filter the faces of a cube map separately
    void setLegacyCubeFilter(bool enable) noexcept { properties.legacyCube = enable ? 1U : 0U; }

    void setAddressModes(VkSamplerAddressMode modeU,
                         VkSamplerAddressMode modeV,
                         VkSamplerAddressMode modeW) noexcept {
      const bool bBorder   = modeU
                             == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER
                             || modeV
                             == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER
                             || modeW
                             == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;

      properties.addressU  = static_cast<uint32t>(modeU);
      properties.addressV  = static_cast<uint32t>(modeV);
      properties.addressW  = static_cast<uint32t>(modeW);
      properties.hasBorder = bBorder ? 1U : 0U;
    }

    /// @param min Lowest level of detail, clamped to 0 to 16
    /// @param max Highest level of detail, at least @p min
    /// @param bias Added to the level of detail, clamped to -32 to 32
    void setLodRange(float min, float max, float bias) {
      properties.minLod = bit::encodeFixed<uint32t, kLodIntBits, kLodFracBits>(min);
      properties.maxLod = bit::encodeFixed<uint32t, kLodIntBits, kLodFracBits>(dakt::max(max, min));
      properties.lodBias =
        static_cast<uint32t>(bit::encodeFixed<int32t, kLodBiasIntBits, kLodFracBits>(bias));
    }

    void setBorderColor(VkClearColorValue color) noexcept { borderColor = color; }

    /// @brief Sets properties of the image view that the sampler is used with
    ///
    /// Needed on devices that apply them to the border color.
    void setViewProperties(const VkComponentMapping& mapping, VkFormat format) noexcept {
      properties.viewSwizzleR = static_cast<uint32t>(mapping.r);
      properties.viewSwizzleG = static_cast<uint32t>(mapping.g);
      properties.viewSwizzleB = static_cast<uint32t>(mapping.b);
      properties.viewSwizzleA = static_cast<uint32t>(mapping.a);
      properties.viewFormat   = static_cast<uint32t>(format);
    }

    /// @returns The packed properties
    [[nodiscard]] auto propertyWords() const noexcept -> dakt::array<uint32t, 4> {
      return dakt::bit_cast<dakt::array<uint32t, 4>>(properties);
    }

    /// @returns The bits of the border color
    [[nodiscard]] auto borderColorWords() const noexcept -> dakt::array<uint32t, 4> {
      return dakt::bit_cast<dakt::array<uint32t, 4>>(borderColor);
    }

    /// @brief Checks for equality. Ignores the border color if it is not used.
    [[nodiscard]] auto eq(const SwvkSamplerKey& other) const noexcept -> bool {
      return propertyWords()
             == other.propertyWords()
             && (properties.hasBorder == 0U || borderColorWords() == other.borderColorWords());
    }

    [[nodiscard]] auto hash() const noexcept -> usize {
      SwvkHashState state;

      for (const uint32t Word : propertyWords()) {
        state.add(Word);
      }

      if (properties.hasBorder != 0U) {
        for (const uint32t Word : borderColorWords()) {
          state.add(Word);
        }
      }

      return state.value();
    }
};

// Every bit is a part of a member, so that keys can be compared and hashed as words
static_assert(sizeof(SwvkSamplerProperties) == 4U * sizeof(uint32t));
static_assert(dakt::has_unique_object_representations_v<SwvkSamplerProperties>);
static_assert(sizeof(SwvkSamplerKey) == 2U * sizeof(SwvkSamplerProperties));

/// @brief Sampler
///
/// Manages a sampler object that can be bound to a pipeline. Sampler objects provide parameters for
/// texture lookups within a shader. Owned by its pool, which has to outlive all references.
class SwvkSampler {
    friend class SwvkSamplerPool;

  public:
    /// @param pool The pool that owns the sampler
    /// @param key Sampler properties
    /// @param index Index of the sampler in the pool
    /// @throws SwvkError if the Vulkan object cannot be created
    SwvkSampler(SwvkSamplerPool* pool, const SwvkSamplerKey& key, uint16t index);

    ~SwvkSampler();

    SwvkSampler(const SwvkSampler&)                    = delete;
    SwvkSampler(SwvkSampler&&)                         = delete;
    auto operator=(const SwvkSampler&) -> SwvkSampler& = delete;
    auto operator=(SwvkSampler&&) -> SwvkSampler&      = delete;

    /// @brief Increments reference count
    DAKTLIB_ALWAYS_INLINE void incRef() noexcept { m_ref_count.fetch_add(1U); }

    /// @brief Decrements reference count
    ///
    /// Recycles the sampler once the reference count reaches zero.
    DAKTLIB_ALWAYS_INLINE void decRef() {
      if (m_ref_count.fetch_sub(1U) == 1U) {
        release();
      }
    }

    /// @brief Updates tracking ID for sampler object
    ///
    /// Used when tracking submissions.
    /// @param trackingId Tracking ID
    /// @returns @c true if the tracking ID has been updated, @c false if the sampler was already
    ///          tracked with this ID
    [[nodiscard]] auto trackId(uint64t trackingId) noexcept -> bool {
      if (trackingId <= m_tracking_id) {
        return false;
      }

      m_tracking_id = trackingId;
      return true;
    }

    /// @brief Sampler handle
    /// @returns Sampler handle and index
    [[nodiscard]] auto getDescriptor() const noexcept -> SwvkSamplerDescriptor {
      return m_descriptor;
    }

    /// @brief Sampler key
    /// @returns Sampler properties
    [[nodiscard]] auto key() const noexcept -> const SwvkSamplerKey& { return m_key; }

  private:
    dakt::atomic<uint64t> m_ref_count   = {0U};
    uint64t               m_tracking_id = 0U;

    SwvkSamplerPool*      m_pool        = nullptr;
    SwvkSamplerKey        m_key;

    SwvkSamplerDescriptor m_descriptor;

    void                  release();

    [[nodiscard]] auto    createDescriptor(uint16t index) const -> SwvkSamplerDescriptor;

    [[nodiscard]] auto
    determineBorderColorType(const VkSamplerCustomBorderColorCreateInfoEXT& info) const
      -> VkBorderColor;
};

/// @brief Border color registration info
struct SwvkBorderColor {
    VkFormat          format   = VK_FORMAT_UNDEFINED;
    VkClearColorValue color    = {};
    uint32t           useCount = 0U;
};

/// @brief Global sampler set and layout
struct SwvkSamplerDescriptorSet {
    VkDescriptorSet       set    = VK_NULL_HANDLE;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
};

/// @brief Sampler descriptor pool
///
/// Manages a global descriptor pool and set for samplers.
class SwvkSamplerDescriptorHeap {

  public:
    /// @param device The device
    /// @param allocator Allocator to create the heap buffer with. Has to outlive this object.
    /// @param size Number of samplers
    /// @throws SwvkError if a Vulkan object cannot be created
    SwvkSamplerDescriptorHeap(SwvkDevice* device, SwvkMemoryAllocator& allocator, uint32t size);

    ~SwvkSamplerDescriptorHeap();

    SwvkSamplerDescriptorHeap(const SwvkSamplerDescriptorHeap&)                    = delete;
    SwvkSamplerDescriptorHeap(SwvkSamplerDescriptorHeap&&)                         = delete;
    auto operator=(const SwvkSamplerDescriptorHeap&) -> SwvkSamplerDescriptorHeap& = delete;
    auto operator=(SwvkSamplerDescriptorHeap&&) -> SwvkSamplerDescriptorHeap&      = delete;

    /// @brief Retrieves descriptor set and layout
    ///
    /// The set only exists in the legacy model, the layout also with descriptor buffers.
    /// @returns Descriptor set and layout handles
    [[nodiscard]] auto getDescriptorSetInfo() const noexcept -> SwvkSamplerDescriptorSet {
      return SwvkSamplerDescriptorSet{.set = m_legacy.set, .layout = m_legacy.setLayout};
    }

    /// @brief Retrieves descriptor heap info
    /// @returns Sampler heap address and size, empty in the legacy model
    [[nodiscard]] auto getDescriptorHeapInfo() const noexcept -> SwvkDescriptorHeapBindingInfo;

    /// @brief Writes sampler descriptor to pool
    /// @param index Sampler index
    /// @param createInfo Sampler create info
    /// @returns Sampler descriptor
    /// @throws SwvkError if the sampler cannot be created
    [[nodiscard]] auto createSampler(uint16t index, const VkSamplerCreateInfo& createInfo)
      -> SwvkSamplerDescriptor;

    /// @brief Frees a sampler
    /// @param sampler Sampler descriptor
    void freeSampler(SwvkSamplerDescriptor sampler) noexcept;

  private:
    static constexpr uint32t kInvalidBorderColor = ~0U;

    /// Used in the legacy model. Descriptor buffers need the layout as well.
    struct LegacyObjects {
        VkDescriptorPool      pool      = VK_NULL_HANDLE;
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkDescriptorSet       set       = VK_NULL_HANDLE;
    };

    /// Used with descriptor heaps and descriptor buffers
    struct HeapObjects {
        Rc<SwvkBuffer> buffer;

        VkDeviceSize   descriptorOffset = 0U;
        VkDeviceSize   descriptorSize   = 0U;

        VkDeviceSize   reservedSize     = 0U;
    };

    /// Used with descriptor heaps
    struct BorderColors {
        Mutex mutex;
        /// Index into @c infos for each sampler, or @ref kInvalidBorderColor
        dakt::vector<uint32t>         indexForSampler;
        dakt::vector<SwvkBorderColor> infos;
    };

    SwvkDevice*   m_device           = nullptr;
    uint32t       m_descriptor_count = 0U;

    LegacyObjects m_legacy;
    HeapObjects   m_heap;
    BorderColors  m_border_colors;

    void          initDescriptorLayout();

    void          initDescriptorPool();

    void          initDescriptorHeap(SwvkMemoryAllocator& allocator);

    void          destroyLegacyObjects() noexcept;

    void          writeHeapDescriptor(uint16t index, const VkSamplerCreateInfo& createInfo);

    void          writeBufferDescriptor(uint16t index, VkSampler sampler);

    void          writeSetDescriptor(uint16t index, VkSampler sampler);

    [[nodiscard]] auto
    registerBorderColor(const VkSamplerCustomBorderColorCreateInfoEXT& borderColor) -> uint32t;

    [[nodiscard]] auto allocBorderColor(uint16t                                        sampler,
                                        const VkSamplerCustomBorderColorCreateInfoEXT& borderColor)
      -> uint32t;

    void freeBorderColor(uint16t sampler) noexcept;
};

/// @brief Sampler statistics
struct SwvkSamplerStats {
    /// Number of samplers currently in use
    uint32t liveCount = 0U;
};

/// @brief Sampler pool
///
/// Manages unique samplers within a device.
class SwvkSamplerPool {
    friend SwvkSampler;

  public:
    /// Lower limit for sampler counts in Vulkan.
    static constexpr uint32t kMaxSamplerCount = 2'048U;

    /// @param device The device
    /// @param allocator Allocator to create the sampler heap with. Has to outlive the pool.
    /// @throws SwvkError if a Vulkan object cannot be created
    SwvkSamplerPool(SwvkDevice* device, SwvkMemoryAllocator& allocator);

    ~SwvkSamplerPool()                                         = default;

    SwvkSamplerPool(const SwvkSamplerPool&)                    = delete;
    SwvkSamplerPool(SwvkSamplerPool&&)                         = delete;
    auto operator=(const SwvkSamplerPool&) -> SwvkSamplerPool& = delete;
    auto operator=(SwvkSamplerPool&&) -> SwvkSamplerPool&      = delete;

    /// @brief Creates sampler
    /// @param key Sampler key
    /// @returns Sampler object, or a default one if there are too many samplers in use
    /// @throws SwvkError if the sampler cannot be created
    [[nodiscard]] auto createSampler(const SwvkSamplerKey& key) -> Rc<SwvkSampler>;

    /// @brief Queries the global sampler descriptor set
    ///
    /// Required to bind the set, and for pipeline creation.
    /// @returns Global sampler descriptor set and layout
    [[nodiscard]] auto getDescriptorSetInfo() const noexcept -> SwvkSamplerDescriptorSet {
      return m_descriptor_heap.getDescriptorSetInfo();
    }

    /// @brief Retrieves descriptor heap info
    /// @returns Sampler heap address and size, empty in the legacy model
    [[nodiscard]] auto getDescriptorHeapInfo() const noexcept -> SwvkDescriptorHeapBindingInfo {
      return m_descriptor_heap.getDescriptorHeapInfo();
    }

    /// @brief Retrieves sampler statistics
    ///
    /// Note that these might be out of date immediately.
    /// @returns Sampler counts
    [[nodiscard]] auto getStats() const noexcept -> SwvkSamplerStats {
      return SwvkSamplerStats{.liveCount = m_samplers_live.load()};
    }

  private:
    struct SamplerEntry {
        int32t                      lruPrev = -1;
        int32t                      lruNext = -1;
        dakt::optional<SwvkSampler> object;
    };

    SwvkDevice*                                                   m_device = nullptr;

    SwvkSamplerDescriptorHeap                                     m_descriptor_heap;

    Mutex                                                         m_mutex;

    dakt::array<SamplerEntry, kMaxSamplerCount>                   m_samplers;

    dakt::unordered_map<SwvkSamplerKey, int32t, SwvkHash, SwvkEq> m_sampler_lut;

    // Samplers that are not in use, least recently used first
    int32t                m_lru_head      = -1;
    int32t                m_lru_tail      = -1;

    dakt::atomic<uint32t> m_samplers_live = {0U};

    // Released first, since that puts it into the list of unused samplers
    Rc<SwvkSampler>    m_default;

    [[nodiscard]] auto entryAt(int32t index) noexcept -> SamplerEntry& {
      return m_samplers[static_cast<usize>(index)];
    }

    void               releaseSampler(int32t index);

    void               appendLru(SamplerEntry& sampler, int32t index) noexcept;

    void               removeLru(SamplerEntry& sampler, int32t index) noexcept;

    [[nodiscard]] auto samplerIsInLruList(const SamplerEntry& sampler, int32t index) const noexcept
      -> bool {
      return sampler.lruPrev >= 0 || m_lru_head == index;
    }
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_SAMPLER_HXX
