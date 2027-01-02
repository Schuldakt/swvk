/// @file memory.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Device memory allocator and the resource allocations it hands out
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_MEMORY_HXX
#define SWVK_SWTOR_VK_MEMORY_HXX

#include <core/config>
#include <core/flags>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <exception>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rc/rc_ptr.hxx>

#include <swtor-vk/allocator.hxx>
#include <swtor-vk/descriptor.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/memory_report.hxx>
#include <util/math.hxx>
#include <util/thread.hxx>
#include <util/time.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkDevice;
class SwvkMemoryAllocator;
class SwvkSharedAllocationCache;
class SwvkResourceAllocation;
class SwvkPagedResource;

/// @brief Memory stats
///
/// Reports the amount of device memory allocated and used by the application.
struct SwvkMemoryStats {
    VkDeviceSize memoryAllocated = 0U;
    VkDeviceSize memoryUsed      = 0U;
    VkDeviceSize memoryBudget    = 0U;
};

/// @brief Device memory object
///
/// Stores a Vulkan memory object. If the object was allocated on host-visible memory, it will be
/// persistently mapped.
struct SwvkDeviceMemory {
    VkBuffer        buffer = VK_NULL_HANDLE;
    VkDeviceMemory  memory = VK_NULL_HANDLE;
    VkDeviceSize    size   = 0U;
    void*           mapPtr = nullptr;
    VkDeviceAddress gpuVa  = 0U;
    uint64t         cookie = 0U;
};

/// @brief Per-chunk resource allocation list
///
/// Unordered, intrusive list of the allocations that live in one memory chunk. The list does not
/// own them.
class SwvkResourceAllocationList {

  public:
    /// @brief Walks the list from its head
    class Iterator {

      public:
        // NOLINTBEGIN(readability-identifier-naming): the iterator requirements fix these names
        using iterator_category       = dakt::input_iterator_tag;
        using value_type              = SwvkResourceAllocation*;
        using difference_type         = ptrdifft;
        using pointer                 = SwvkResourceAllocation* const*;
        using reference               = SwvkResourceAllocation*;
        // NOLINTEND(readability-identifier-naming)

        constexpr Iterator() noexcept = default;

        constexpr explicit Iterator(SwvkResourceAllocation* entry) noexcept
            : m_entry(entry) {}

        auto                         operator++() noexcept -> Iterator&;
        auto                         operator++(int) noexcept -> Iterator;

        [[nodiscard]] constexpr auto operator*() const noexcept -> reference { return m_entry; }

        [[nodiscard]] constexpr auto operator==(const Iterator& other) const noexcept
          -> bool = default;

      private:
        SwvkResourceAllocation* m_entry = nullptr;
    };

    // NOLINTBEGIN(readability-identifier-naming): range-for looks these names up
    [[nodiscard]] constexpr auto begin() const noexcept -> Iterator { return Iterator(m_head); }
    [[nodiscard]] static constexpr auto end() noexcept -> Iterator { return Iterator(nullptr); }
    // NOLINTEND(readability-identifier-naming)

    /// @brief Adds allocation to list
    /// @param allocation Allocation to add
    void add(SwvkResourceAllocation* allocation) noexcept;

    /// @brief Removes allocation from list
    /// @param allocation Allocation to remove
    void remove(SwvkResourceAllocation* allocation) noexcept;

  private:
    SwvkResourceAllocation* m_head = nullptr;
};

/// @brief Memory chunk
///
/// Stores a device memory object with some metadata.
struct SwvkMemoryChunk {
    /// Backing storage for this chunk
    SwvkDeviceMemory memory;
    /// Time when the chunk has been marked as unused. Must be set to 0 when allocating memory
    /// from the chunk
    HighResolutionClock::time_point unusedTime;
    /// Unordered list of resources suballocated from this chunk.
    SwvkResourceAllocationList allocations;
    /// Whether defragmentation can be performed on this chunk. Only relevant for chunks in
    /// non-mappable device memory.
    VkBool32 canMove = VK_TRUE;
};

/// @brief Memory pool
///
/// Stores a list of memory chunks, as well as an allocator over the entire pool.
struct SwvkMemoryPool {
    /// 64 MiB, a quarter of upstream's size. The last chunk of a pool is only used in part, so what
    /// that wastes grows with the size of the chunks.
    static constexpr VkDeviceSize kMaxChunkSize = SwvkPageAllocator::kMaxChunkSize;
    static constexpr VkDeviceSize kMinChunkSize = kMaxChunkSize / 16U;

    /// Value of @ref nextDefragChunk and @ref nextEvictChunk when no chunk is selected
    static constexpr uint32t kNoChunk           = ~0U;

    /// Backing storage for allocated memory chunks
    dakt::vector<SwvkMemoryChunk> chunks;
    /// Memory allocator covering the entire memory pool
    SwvkPageAllocator pageAllocator;
    /// Pool allocator that sits on top of the page allocator
    SwvkPoolAllocator poolAllocator{pageAllocator};
    /// Minimum desired allocation size for the next chunk. Always a power of two.
    VkDeviceSize nextChunkSize = kMinChunkSize;
    /// Maximum chunk size for the memory pool. Hard limit.
    VkDeviceSize maxChunkSize  = kMaxChunkSize;
    /// Next chunk to relocate for defragmentation
    uint32t nextDefragChunk    = kNoChunk;
    /// Next chunk to evict resources from
    uint32t nextEvictChunk     = kNoChunk;

    /// @brief Allocates from the pool allocator or, for large sizes, from the page allocator
    /// @returns The address, or a negative number if there is no room
    [[nodiscard]] DAKTLIB_ALWAYS_INLINE auto alloc(uint64t size, uint64t alignment) -> int64t {
      if (size <= SwvkPoolAllocator::kMaxSize) {
        return poolAllocator.alloc(size);
      }

      return pageAllocator.alloc(size, alignment);
    }

    /// @brief Returns an address range to the allocator it came from
    /// @returns Whether the chunk that held it is now empty
    DAKTLIB_ALWAYS_INLINE auto free(uint64t address, uint64t size) -> bool {
      if (size <= SwvkPoolAllocator::kMaxSize) {
        return poolAllocator.free(address, size);
      }

      return pageAllocator.free(address, size);
    }
};

/// @brief Memory heap
///
/// Corresponds to a Vulkan memory heap and stores its properties as well as allocation
/// statistics.
struct SwvkMemoryHeap {
    uint32t      index         = 0U;
    uint32t      memoryTypes   = 0U;
    VkDeviceSize memoryBudget  = 0U;
    VkMemoryHeap properties    = {};
    bool         enforceBudget = false;
};

/// @brief Memory type statistics
struct SwvkMemoryTypeStats {
    /// Memory type properties
    VkMemoryType properties = {};
    /// Amount of memory allocated
    VkDeviceSize allocated  = 0U;
    /// Amount of memory used
    VkDeviceSize used       = 0U;
    /// First chunk in the array
    usize chunkIndex        = 0U;
    /// Number of chunks allocated
    usize chunkCount        = 0U;
};

/// @brief Chunk statistics
struct SwvkMemoryChunkStats {
    /// Chunk size, in bytes
    VkDeviceSize capacity  = 0U;
    /// Used memory, in bytes
    VkDeviceSize used      = 0U;
    /// Index of first page mask belonging to this chunk in the page mask array
    uint32t pageMaskOffset = 0U;
    /// Number of pages in this chunk.
    uint16t pageCount      = 0U;
    /// Whether this chunk is mapped
    bool mapped            = false;
    /// Whether this chunk is active
    bool active            = false;
    /// Chunk cookie
    uint32t cookie         = 0U;
};

/// @brief Detailed memory allocation statistics
struct SwvkMemoryAllocationStats {
    dakt::array<SwvkMemoryTypeStats, VK_MAX_MEMORY_TYPES> memoryTypes = {};
    dakt::vector<SwvkMemoryChunkStats>                    chunks;
    dakt::vector<uint32t>                                 pageMasks;
    SwvkMemoryKindTable                                   kinds = {};
};

/// @brief Sharing mode info
///
/// Stores available queue families and provides methods to fill in sharing mode infos for
/// resource creation.
struct SwvkSharingModeInfo {
    dakt::array<uint32t, 2>      queueFamilies = {};

    [[nodiscard]] constexpr auto sharingMode() const noexcept -> VkSharingMode {
      return queueFamilies[0] != queueFamilies[1] ? VK_SHARING_MODE_CONCURRENT
                                                  : VK_SHARING_MODE_EXCLUSIVE;
    }

    /// @brief Sets the sharing mode of a create info, and its queue families if they are needed
    /// @tparam CreateInfo @c VkBufferCreateInfo or @c VkImageCreateInfo. It points into this
    ///         object afterwards.
    template <typename CreateInfo> void fill(CreateInfo& info) const noexcept {
      info.sharingMode = sharingMode();

      if (info.sharingMode == VK_SHARING_MODE_CONCURRENT) {
        info.queueFamilyIndexCount = static_cast<uint32t>(queueFamilies.size());
        info.pQueueFamilyIndices   = queueFamilies.data();
      }
    }
};

/// @brief Buffer view key
///
/// Stores buffer view properties.
struct SwvkBufferViewKey {
    /// Buffer view format
    VkFormat format                   = VK_FORMAT_UNDEFINED;
    /// View usage. Must be one of the texel buffer bits for formatted views, or the storage
    /// buffer bit for raw views.
    VkBufferUsageFlags usage          = 0U;
    /// Buffer offset, in bytes
    VkDeviceSize offset               = 0U;
    /// Buffer view size, in bytes
    VkDeviceSize                 size = 0U;

    [[nodiscard]] constexpr auto hash() const noexcept -> usize {
      SwvkHashState state;
      state.add(static_cast<uint32t>(format));
      state.add(usage);
      state.add(offset);
      state.add(size);
      return state.value();
    }

    [[nodiscard]] constexpr auto eq(const SwvkBufferViewKey& other) const noexcept -> bool {
      return format
             == other.format
             && usage
             == other.usage
             && offset
             == other.offset
             && size
             == other.size;
    }
};

/// @brief Buffer view map
///
/// Creates the views and descriptors of one buffer on demand and keeps them until it is
/// destroyed.
class SwvkResourceBufferViewMap {

  public:
    SwvkResourceBufferViewMap(SwvkMemoryAllocator* allocator, VkBuffer buffer, VkDeviceAddress va);

    ~SwvkResourceBufferViewMap();

    SwvkResourceBufferViewMap(const SwvkResourceBufferViewMap&)                    = delete;
    SwvkResourceBufferViewMap(SwvkResourceBufferViewMap&&)                         = delete;
    auto operator=(const SwvkResourceBufferViewMap&) -> SwvkResourceBufferViewMap& = delete;
    auto operator=(SwvkResourceBufferViewMap&&) -> SwvkResourceBufferViewMap&      = delete;

    /// @brief Creates a buffer view
    /// @param key View properties
    /// @param baseOffset Buffer offset
    /// @returns Pointer to descriptor info, valid as long as this object
    [[nodiscard]] auto createBufferView(const SwvkBufferViewKey& key, VkDeviceSize baseOffset)
      -> const SwvkDescriptor*;

  private:
    SwvkDevice*     m_device = nullptr;
    VkBuffer        m_buffer = VK_NULL_HANDLE;
    VkDeviceAddress m_va     = 0U;

    Mutex           m_mutex;
    dakt::unordered_map<SwvkBufferViewKey, SwvkDescriptor, SwvkHash, SwvkEq> m_views;
};

/// @brief Image view key
///
/// Stores a somewhat compressed representation of image view properties.
struct SwvkImageViewKey {
    /// Bits per component in @ref packedSwizzle
    static constexpr uint32t kSwizzleBits      = 4U;
    static constexpr uint32t kSwizzleMask      = (1U << kSwizzleBits) - 1U;

    /// View type
    VkImageViewType viewType                   = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
    /// View usage flags
    VkImageUsageFlags usage                    = 0U;
    /// View format
    VkFormat format                            = VK_FORMAT_UNDEFINED;
    /// Image layout that the view will be used as
    VkImageLayout layout                       = VK_IMAGE_LAYOUT_UNDEFINED;
    /// Aspect flags to include in this view
    VkImageAspectFlags aspects                 = 0U;
    /// If true, allow reinterpreting the view type, otherwise bind a null descriptor if the type
    /// does not match.
    VkBool32 allowTypeMismatch                 = VK_TRUE;
    /// First mip
    uint8t mipIndex                            = 0U;
    /// Number of mips
    uint8t mipCount                            = 0U;
    /// First array layer
    uint16t layerIndex                         = 0U;
    /// Number of array layers
    uint16t layerCount                         = 0U;
    /// Packed component swizzle, with four bits per component
    uint16t                      packedSwizzle = 0U;

    [[nodiscard]] constexpr auto hash() const noexcept -> usize {
      // The counts go into the upper half of the word that holds the matching index
      constexpr uint32t kCountShift = 16U;

      SwvkHashState     state;
      state.add(static_cast<uint32t>(viewType));
      state.add(usage);
      state.add(static_cast<uint32t>(format));
      state.add(static_cast<uint32t>(layout));
      state.add(aspects);
      state.add(allowTypeMismatch);
      state.add(uint32t{mipIndex} | (uint32t{mipCount} << kCountShift));
      state.add(uint32t{layerIndex} | (uint32t{layerCount} << kCountShift));
      state.add(packedSwizzle);
      return state.value();
    }

    [[nodiscard]] constexpr auto eq(const SwvkImageViewKey& other) const noexcept -> bool {
      return viewType
             == other.viewType
             && usage
             == other.usage
             && format
             == other.format
             && layout
             == other.layout
             && aspects
             == other.aspects
             && allowTypeMismatch
             == other.allowTypeMismatch
             && mipIndex
             == other.mipIndex
             && mipCount
             == other.mipCount
             && layerIndex
             == other.layerIndex
             && layerCount
             == other.layerCount
             && packedSwizzle
             == other.packedSwizzle;
    }

    /// @returns The component mapping stored in @ref packedSwizzle
    [[nodiscard]] constexpr auto unpackSwizzle() const noexcept -> VkComponentMapping {
      const auto Component = [this](uint32t index) noexcept -> VkComponentSwizzle {
        return static_cast<VkComponentSwizzle>((uint32t{packedSwizzle} >> (index * kSwizzleBits))
                                               & kSwizzleMask);
      };

      return VkComponentMapping{
       .r = Component(0U),
       .g = Component(1U),
       .b = Component(2U),
       .a = Component(3U),
      };
    }

    /// @returns @p mapping in the form @ref packedSwizzle stores
    [[nodiscard]] static constexpr auto packSwizzle(VkComponentMapping mapping) noexcept
      -> uint16t {
      const auto Component = [](VkComponentSwizzle swizzle, uint32t index) noexcept -> uint32t {
        return static_cast<uint32t>(swizzle) << (index * kSwizzleBits);
      };

      return static_cast<uint16t>(Component(mapping.r, 0U)
                                  | Component(mapping.g, 1U)
                                  | Component(mapping.b, 2U)
                                  | Component(mapping.a, 3U));
    }
};

/// @brief Image view map
///
/// Creates the views and descriptors of one image on demand and keeps them until it is
/// destroyed.
class SwvkResourceImageViewMap {

  public:
    SwvkResourceImageViewMap(SwvkMemoryAllocator* allocator, VkImage image);

    ~SwvkResourceImageViewMap();

    SwvkResourceImageViewMap(const SwvkResourceImageViewMap&)                    = delete;
    SwvkResourceImageViewMap(SwvkResourceImageViewMap&&)                         = delete;
    auto operator=(const SwvkResourceImageViewMap&) -> SwvkResourceImageViewMap& = delete;
    auto operator=(SwvkResourceImageViewMap&&) -> SwvkResourceImageViewMap&      = delete;

    /// @brief Creates an image view
    /// @param key View properties
    /// @returns Pointer to descriptor info, valid as long as this object
    [[nodiscard]] auto createImageView(const SwvkImageViewKey& key) -> const SwvkDescriptor*;

  private:
    SwvkDevice* m_device = nullptr;
    VkImage     m_image  = VK_NULL_HANDLE;

    Mutex       m_mutex;
    dakt::unordered_map<SwvkImageViewKey, SwvkDescriptor, SwvkHash, SwvkEq> m_views;
};

/// @brief Memory properties
struct SwvkResourceMemoryInfo {
    /// Vulkan memory handle
    VkDeviceMemory memory = VK_NULL_HANDLE;
    /// Offset into memory object
    VkDeviceSize offset   = 0U;
    /// Size of memory range
    VkDeviceSize size     = 0U;
};

/// @brief Buffer properties
struct SwvkResourceBufferInfo {
    /// Buffer handle
    VkBuffer buffer         = VK_NULL_HANDLE;
    /// Buffer offset, in bytes
    VkDeviceSize offset     = 0U;
    /// Buffer size, in bytes
    VkDeviceSize size       = 0U;
    /// Pointer to mapped memory region
    void* mapPtr            = nullptr;
    /// GPU address of the buffer
    VkDeviceSize gpuAddress = 0U;
};

/// @brief Image properties
struct SwvkResourceImageInfo {
    /// Image handle
    VkImage image = VK_NULL_HANDLE;
    /// Pointer to mapped memory region
    void* mapPtr  = nullptr;
};

/// @brief Resource allocation flags
enum class SwvkAllocationFlag : uint8t {
  /// Allocation owns the given VkDeviceMemory allocation and is not suballocated from an
  /// existing chunk.
  kOwnsMemory  = 1U << 0U,
  /// Allocation owns a dedicated VkBuffer object rather than the global buffer for the parent
  /// chunk, if any.
  kOwnsBuffer  = 1U << 1U,
  /// Allocation owns a VkImage object.
  kOwnsImage   = 1U << 2U,
  /// Allocation can use an allocation cache.
  kCanCache    = 1U << 3U,
  /// Allocation can be relocated for defragmentation.
  kCanMove     = 1U << 4U,
  /// Allocation is imported from an external API.
  kImported    = 1U << 5U,
  /// Memory must be cleared to zero when the allocation is freed. Only used to work around app
  /// bugs.
  kClearOnFree = 1U << 6U,
  /// Memory was allocated on a fallback memory type, or a dedicated allocation was moved into a
  /// regular chunk
  kFallback    = 1U << 7U,
};

using SwvkAllocationFlags = dakt::Flags<SwvkAllocationFlag>;

/// @brief Memory type
///
/// Corresponds to a Vulkan memory type and stores memory chunks used to sub-allocate memory on
/// this memory type.
struct SwvkMemoryType {
    SwvkMemoryType() noexcept;
    ~SwvkMemoryType();

    SwvkMemoryType(const SwvkMemoryType&)                                          = delete;
    SwvkMemoryType(SwvkMemoryType&&)                                               = delete;
    auto                       operator=(const SwvkMemoryType&) -> SwvkMemoryType& = delete;
    auto                       operator=(SwvkMemoryType&&) -> SwvkMemoryType&      = delete;

    uint32t                    index                                               = 0U;
    VkMemoryType               properties                                          = {};

    SwvkMemoryHeap*            heap                                                = nullptr;

    SwvkMemoryStats            stats;

    VkBufferUsageFlags         bufferUsage = 0U;

    SwvkMemoryPool             devicePool;
    SwvkMemoryPool             mappedPool;

    SwvkResourceAllocationList dedicatedAllocations;

    /// Created with the first allocation cache that uses this memory type
    dakt::unique_ptr<SwvkSharedAllocationCache> sharedCache;
};

/// @brief Vulkan resource with memory allocation
///
/// Reference-counted object that stores a Vulkan resource together with the memory allocation
/// backing the resource, as well as views created from that resource.
class alignas(kCacheLineSize) SwvkResourceAllocation {
    friend SwvkMemoryAllocator;
    friend SwvkResourceAllocationList;

    friend struct SwvkMemoryChunk;
    friend class SwvkLocalAllocationCache;
    friend class SwvkSharedAllocationCache;

  public:
    SwvkResourceAllocation(SwvkMemoryAllocator* allocator, SwvkMemoryType* type) noexcept
        : m_allocator(allocator)
        , m_type(type) {}

    ~SwvkResourceAllocation();

    SwvkResourceAllocation(const SwvkResourceAllocation&)                    = delete;
    SwvkResourceAllocation(SwvkResourceAllocation&&)                         = delete;
    auto operator=(const SwvkResourceAllocation&) -> SwvkResourceAllocation& = delete;
    auto operator=(SwvkResourceAllocation&&) -> SwvkResourceAllocation&      = delete;

    /// @brief Increments reference count
    DAKTLIB_ALWAYS_INLINE void incRef() noexcept { m_use_count.fetch_add(1U); }

    /// @brief Decrements reference count
    ///
    /// Frees allocation if necessary
    DAKTLIB_ALWAYS_INLINE void decRef() {
      if (m_use_count.fetch_sub(1U) == 1U) [[unlikely]] {
        free();
      }
    }

    /// @brief Queries allocation flags
    /// @returns Allocation flags
    [[nodiscard]] auto flags() const noexcept -> SwvkAllocationFlags { return m_flags; }

    /// @brief Queries mapped memory region
    /// @returns Mapped memory region
    [[nodiscard]] auto mapPtr() const noexcept -> void* { return m_map_ptr; }

    /// @brief Queries memory info
    /// @returns Memory info
    [[nodiscard]] auto getMemoryInfo() const noexcept -> SwvkResourceMemoryInfo {
      return SwvkResourceMemoryInfo{
       .memory = m_memory,
       .offset = m_address & SwvkPageAllocator::kChunkAddressMask,
       .size   = m_size,
      };
    }

    /// @brief Queries buffer info
    /// @returns Buffer info
    [[nodiscard]] auto getBufferInfo() const noexcept -> SwvkResourceBufferInfo {
      return SwvkResourceBufferInfo{
       .buffer     = m_buffer,
       .offset     = m_buffer_offset,
       .size       = m_size,
       .mapPtr     = m_map_ptr,
       .gpuAddress = m_buffer_address,
      };
    }

    /// @brief Queries image info
    /// @returns Image info
    [[nodiscard]] auto getImageInfo() const noexcept -> SwvkResourceImageInfo {
      return SwvkResourceImageInfo{.image = m_image, .mapPtr = m_map_ptr};
    }

    /// @brief Queries memory property flags
    ///
    /// May be 0 for imported or foreign resources.
    /// @returns Memory property flags
    [[nodiscard]] auto getMemoryProperties() const noexcept -> VkMemoryPropertyFlags {
      return m_type != nullptr ? m_type->properties.propertyFlags : 0U;
    }

    /// @brief Assigns resource cookie
    ///
    /// Used to rotate storage between resources. We still need to assign cookies on allocation
    /// regardless, or otherwise resource relocation will get confused.
    ///
    /// There is a small chance that requesting relocation for a rotating resource will hit the
    /// wrong resource, but that does not lead to correctness issues since we allocate new storage
    /// for the resource on demand anyway.
    /// @param cookie Resource cookie
    void assignResource(uint64t cookie) noexcept {
      m_resource_cookie.store(cookie, dakt::memory_order_relaxed);
    }

    /// @brief Creates buffer view
    /// @param key View properties
    /// @returns Pointer to descriptor info
    [[nodiscard]] auto createBufferView(const SwvkBufferViewKey& key) -> const SwvkDescriptor*;

    /// @brief Creates image view
    /// @param key View properties
    /// @returns Pointer to descriptor info
    [[nodiscard]] auto createImageView(const SwvkImageViewKey& key) -> const SwvkDescriptor*;

    /// @brief Binds the image to its memory, if that was put off
    ///
    /// The allocator puts it off while an image is presented, since NVIDIA's driver would let the
    /// thread wait for that. Has to be called before anything but the memory requirements of the
    /// image is used. Any thread may do that. An error can only be logged here.
    DAKTLIB_ALWAYS_INLINE void bindImage() noexcept {
      if (m_is_bind_pending.load(dakt::memory_order_acquire)) [[unlikely]] {
        bindPendingImage();
      }
    }

  private:
    dakt::atomic<uint32t> m_use_count = {0U};
    SwvkAllocationFlags   m_flags;
    /// Whether @ref m_image is not bound to its memory yet
    dakt::atomic<bool>                          m_is_bind_pending = {false};
    SwvkMemoryKind                              m_kind            = SwvkMemoryKind::kOther;

    dakt::atomic<uint64t>                       m_resource_cookie = {0U};

    VkDeviceMemory                              m_memory          = VK_NULL_HANDLE;
    VkDeviceSize                                m_address         = 0U;
    VkDeviceSize                                m_size            = 0U;
    void*                                       m_map_ptr         = nullptr;

    VkBuffer                                    m_buffer          = VK_NULL_HANDLE;
    VkDeviceSize                                m_buffer_offset   = 0U;
    VkDeviceAddress                             m_buffer_address  = 0U;
    dakt::unique_ptr<SwvkResourceBufferViewMap> m_buffer_views;

    VkImage                                     m_image = VK_NULL_HANDLE;
    dakt::unique_ptr<SwvkResourceImageViewMap>  m_image_views;

    SwvkMemoryAllocator*                        m_allocator     = nullptr;
    SwvkMemoryType*                             m_type          = nullptr;

    SwvkResourceAllocation*                     m_next_cached   = nullptr;

    SwvkResourceAllocation*                     m_prev_in_chunk = nullptr;
    SwvkResourceAllocation*                     m_next_in_chunk = nullptr;

    void destroyBufferViews() noexcept { m_buffer_views.reset(); }

    /// @brief Destroys all Vulkan objects of the allocation
    ///
    /// The driver may take long, so call it without the lock of the allocator.
    void destroyObjects() noexcept;

    void bindPendingImage() noexcept;

    void free();
};

inline auto SwvkResourceAllocationList::Iterator::operator++() noexcept -> Iterator& {
  m_entry = m_entry->m_next_in_chunk;
  return *this;
}

inline auto SwvkResourceAllocationList::Iterator::operator++(int) noexcept -> Iterator {
  const Iterator Previous = *this;
  m_entry                 = m_entry->m_next_in_chunk;
  return Previous;
}

inline void SwvkResourceAllocationList::add(SwvkResourceAllocation* allocation) noexcept {
  allocation->m_next_in_chunk = m_head;

  if (m_head != nullptr) {
    m_head->m_prev_in_chunk = allocation;
  }

  m_head = allocation;
}

inline void SwvkResourceAllocationList::remove(SwvkResourceAllocation* allocation) noexcept {
  if (allocation->m_next_in_chunk != nullptr) {
    allocation->m_next_in_chunk->m_prev_in_chunk = allocation->m_prev_in_chunk;
  }

  if (allocation->m_prev_in_chunk != nullptr) {
    allocation->m_prev_in_chunk->m_next_in_chunk = allocation->m_next_in_chunk;
  } else if (m_head == allocation) {
    m_head = allocation->m_next_in_chunk;
  }

  allocation->m_prev_in_chunk = nullptr;
  allocation->m_next_in_chunk = nullptr;
}

/// @brief Object pool
///
/// Creates objects in storage that it allocates in blocks and reuses, so that creating and
/// destroying an object does not touch the heap. The pool does not track live objects: each one
/// has to be handed back with @ref free before the pool is destroyed.
/// @tparam T Object type
template <typename T> class SwvkObjectPool {

  public:
    /// Number of objects in one block of storage
    static constexpr usize kBlockCapacity = 1'024U;

    SwvkObjectPool() noexcept             = default;

    ~SwvkObjectPool() {
      for (T* pBlock : m_blocks) {
        dakt::allocator<T>().deallocate(pBlock, kBlockCapacity);
      }
    }

    SwvkObjectPool(const SwvkObjectPool&)                    = delete;
    SwvkObjectPool(SwvkObjectPool&&)                         = delete;
    auto operator=(const SwvkObjectPool&) -> SwvkObjectPool& = delete;
    auto operator=(SwvkObjectPool&&) -> SwvkObjectPool&      = delete;

    /// @brief Creates an object
    /// @param args Constructor arguments
    /// @returns The object. Hand it back with @ref free.
    template <typename... Args> [[nodiscard]] auto create(Args&&... args) -> T* {
      if (m_free.empty()) [[unlikely]] {
        createBlock();
      }

      T* pStorage = m_free.back();
      m_free.pop_back();

      try {
        return dakt::construct_at(pStorage, dakt::forward<Args>(args)...);
      } catch (...) {
        m_free.push_back(pStorage);
        throw;
      }
    }

    /// @brief Destroys an object and keeps its storage for the next one
    /// @param object An object from @ref create
    void free(T* object) noexcept {
      dakt::destroy_at(object);

      // Never allocates: createBlock reserved room for every slot
      try {
        m_free.push_back(object);
      } catch (...) {
        dakt::terminate();
      }
    }

  private:
    /// Uninitialized storage for kBlockCapacity objects each
    dakt::vector<T*> m_blocks;
    /// Slots that hold no object
    dakt::vector<T*> m_free;

    void             createBlock() {
      m_blocks.reserve(m_blocks.size() + 1U);
      m_free.reserve((m_blocks.size() + 1U) * kBlockCapacity);

      T* pBlock = dakt::allocator<T>().allocate(kBlockCapacity);
      m_blocks.push_back(pBlock);

      // Last slot first, so that objects are handed out in address order
      const dakt::span<T> Slots(pBlock, kBlockCapacity);

      for (usize i = kBlockCapacity; i != 0U; i--) {
        m_free.push_back(dakt::addressof(Slots[i - 1U]));
      }
    }
};

/// @brief Resource allocation pool
///
/// Creates and recycles resource allocation objects.
using SwvkResourceAllocationPool = SwvkObjectPool<SwvkResourceAllocation>;

/// @brief Local allocation cache
///
/// Provides pre-allocated memory of supported power-of-two sizes in a non-thread safe manner.
/// This is intended to be used for context classes in order to reduce lock contention.
class SwvkLocalAllocationCache {
    friend SwvkMemoryAllocator;

  public:
    /// Number of size classes. Caches allocations up to 128 kiB.
    static constexpr uint32t      kPoolCount           = 10U;

    static constexpr VkDeviceSize kMinSize             = SwvkPoolAllocator::kMinSize;
    static constexpr VkDeviceSize kMaxSize             = kMinSize << (kPoolCount - 1U);

    static constexpr VkDeviceSize kPoolCapacityInBytes = 16U * SwvkPageAllocator::kPageSize;

    SwvkLocalAllocationCache() noexcept                = default;

    SwvkLocalAllocationCache(SwvkMemoryAllocator* allocator, uint32t memoryTypes) noexcept
        : m_allocator(allocator)
        , m_memory_types(memoryTypes) {}

    SwvkLocalAllocationCache(SwvkLocalAllocationCache&& other) noexcept
        : m_allocator(dakt::exchange(other.m_allocator, nullptr))
        , m_memory_types(dakt::exchange(other.m_memory_types, 0U))
        , m_pools(dakt::exchange(other.m_pools, {})) {}

    auto operator=(SwvkLocalAllocationCache&& other) noexcept -> SwvkLocalAllocationCache& {
      if (this != &other) {
        freeCache();

        m_allocator    = dakt::exchange(other.m_allocator, nullptr);
        m_memory_types = dakt::exchange(other.m_memory_types, 0U);
        m_pools        = dakt::exchange(other.m_pools, {});
      }

      return *this;
    }

    SwvkLocalAllocationCache(const SwvkLocalAllocationCache&)                    = delete;
    auto operator=(const SwvkLocalAllocationCache&) -> SwvkLocalAllocationCache& = delete;

    ~SwvkLocalAllocationCache() { freeCache(); }

    /// @brief Computes preferred number of cached allocations
    ///
    /// Depends on size so that a large enough number of consecutive allocations can be handled by
    /// the local cache without wasting too much memory on larger allocations.
    /// @param size Allocation size
    [[nodiscard]] static constexpr auto computePreferredAllocationCount(VkDeviceSize size) noexcept
      -> uint32t {
      const auto Count =
        static_cast<uint32t>((kPoolCapacityInBytes / kMinSize) >> computePoolIndex(size));
      return dakt::max(Count, 1U);
    }

    /// @brief Computes pool index for a given allocation size
    /// @param size Allocation size
    /// @returns Pool index
    [[nodiscard]] static constexpr auto computePoolIndex(VkDeviceSize size) noexcept -> uint32t {
      // Number of bits needed for the count of minimum-size units, rounded up
      return static_cast<uint32t>(dakt::bit_width((dakt::max(size, kMinSize) - 1U) / kMinSize));
    }

    /// @brief Computes allocation size for a given index
    /// @param index Pool index
    /// @returns Allocation size for the pool
    [[nodiscard]] static constexpr auto computeAllocationSize(uint32t index) noexcept
      -> VkDeviceSize {
      return kMinSize << index;
    }

  private:
    SwvkMemoryAllocator* m_allocator                         = nullptr;
    uint32t              m_memory_types                      = 0U;

    /// Head of the list of cached allocations of each size class
    dakt::array<SwvkResourceAllocation*, kPoolCount> m_pools = {};

    [[nodiscard]] auto allocateFromCache(VkDeviceSize size) noexcept -> SwvkResourceAllocation*;

    auto               assignCache(VkDeviceSize size, SwvkResourceAllocation* allocation) noexcept
      -> SwvkResourceAllocation*;

    /// Hands every cached allocation back to the allocator. Failing to do so ends the program.
    void freeCache() noexcept;
};

/// @brief Allocation cache stats
///
/// Keeps track of the number of requests as well as the total size of the cache.
struct SwvkSharedAllocationCacheStats {
    /// Total number of requests
    uint32t requestCount = 0U;
    /// Number of failed requests
    uint32t missCount    = 0U;
    /// Cache size, in bytes
    VkDeviceSize size    = 0U;
};

/// @brief Shared allocation cache
///
/// Accumulates small allocations in free lists that can be allocated in their entirety.
class SwvkSharedAllocationCache {
    static constexpr uint32t kPoolCount         = SwvkLocalAllocationCache::kPoolCount;
    /// Lists per size class, on average
    static constexpr uint32t      kListsPerPool = 12U;
    static constexpr uint32t      kPoolSize     = kPoolCount * kListsPerPool;

    static constexpr VkDeviceSize kPoolCapacityInBytes =
      SwvkLocalAllocationCache::kPoolCapacityInBytes;

    friend SwvkMemoryAllocator;

  public:
    explicit SwvkSharedAllocationCache(SwvkMemoryAllocator* allocator) noexcept;

    ~SwvkSharedAllocationCache();

    SwvkSharedAllocationCache(const SwvkSharedAllocationCache&)                    = delete;
    SwvkSharedAllocationCache(SwvkSharedAllocationCache&&)                         = delete;
    auto operator=(const SwvkSharedAllocationCache&) -> SwvkSharedAllocationCache& = delete;
    auto operator=(SwvkSharedAllocationCache&&) -> SwvkSharedAllocationCache&      = delete;

    /// @brief Retrieves list of cached allocations
    /// @param allocationSize Required allocation size
    /// @returns Pointer to head of allocation list, or @c nullptr if the cache is empty.
    [[nodiscard]] auto getAllocationList(VkDeviceSize allocationSize) -> SwvkResourceAllocation*;

    /// @brief Frees cacheable allocation
    /// @param allocation Allocation to free
    /// @returns List to destroy if the cache is full. Usually, @c nullptr if the allocation was
    ///          successfully added.
    [[nodiscard]] auto freeAllocation(SwvkResourceAllocation* allocation)
      -> SwvkResourceAllocation*;

    /// @brief Queries statistics
    ///
    /// Resets the counters.
    /// @returns Cache statistics
    [[nodiscard]] auto getStats() -> SwvkSharedAllocationCacheStats;

    /// @brief Frees unused memory
    ///
    /// Periodically called from the worker to free some memory that has not been used in some
    /// time.
    /// @param time Current time
    void cleanupUnusedFromLockedAllocator(HighResolutionClock::time_point time);

  private:
    struct FreeList {
        uint16t                 size     = 0U;
        uint16t                 capacity = 0U;

        SwvkResourceAllocation* head     = nullptr;
    };

    struct List {
        SwvkResourceAllocation* head = nullptr;
        int32t                  next = -1;
    };

    struct Pool {
        int32t                          listIndex = -1;
        uint32t                         listCount = 0U;
        HighResolutionClock::time_point drainTime;
    };

    /// @brief What freeing an allocation touches. On cache lines of its own, apart from what
    ///        allocating touches.
    struct alignas(kCacheLineSize) FreeState {
        SwvkMemoryAllocator*              allocator = nullptr;

        Mutex                             mutex;
        dakt::array<FreeList, kPoolCount> lists = {};
    };

    /// @brief The lists that are ready to be handed out
    struct alignas(kCacheLineSize) PoolState {
        Mutex                         mutex;
        dakt::array<Pool, kPoolCount> pools        = {};
        dakt::array<List, kPoolSize>  lists        = {};
        int32t                        nextList     = -1;

        uint32t                       numRequests  = 0U;
        uint32t                       numMisses    = 0U;

        VkDeviceSize                  cacheSize    = 0U;
        VkDeviceSize                  maxCacheSize = 0U;
    };

    FreeState m_free;
    PoolState m_pool;
};

/// @brief Allocation modes
enum class SwvkAllocationMode : uint8t {
  /// If set, the allocation will fail if video memory is full rather than falling back to system
  /// memory.
  kNoFallback      = 1U << 0U,
  /// If set, the allocation will only succeed if it can be suballocated from an existing chunk.
  kNoAllocation    = 1U << 1U,
  /// Avoid using a dedicated allocation for this resource
  kNoDedicated     = 1U << 2U,
  /// Do not use device memory. Used to evict resources.
  kNoDeviceMemory  = 1U << 3U,
  /// Avoid placing the resource in chunk memory if and only if the resource prefers dedicated
  /// allocations. Used to move such resources from a chunk to a dedicated allocation.
  kNoSuballocation = 1U << 4U,
};

using SwvkAllocationModes = dakt::Flags<SwvkAllocationMode>;

/// @brief Allocation properties
struct SwvkAllocationInfo {
    /// Virtual resource cookie for the allocation
    uint64t resourceCookie           = 0U;
    /// Desired memory property flags
    VkMemoryPropertyFlags properties = 0U;
    /// Allocation mode flags
    SwvkAllocationModes mode;
    /// What the allocation is for. The allocator only looks at the usage if this is @c kAuto.
    SwvkMemoryKind kind = SwvkMemoryKind::kAuto;
    /// Whether the first use of an image may bind it to its memory
    bool canDeferBind   = false;
};

/// @brief Relocation entry
struct SwvkRelocationEntry {
    /// Resource to relocate
    Rc<SwvkPagedResource> resource;
    /// Allocation mode to relocate it with
    SwvkAllocationModes mode;
    /// Relocation request changes resource residency
    bool changesResidency = false;
};

/// @brief Resource relocation helper
///
/// Simple thread-safe data structure used to pass a list of resources to move from the allocator
/// to the CS thread.
class SwvkRelocationList {

  public:
    SwvkRelocationList();

    ~SwvkRelocationList();

    SwvkRelocationList(const SwvkRelocationList&)                    = delete;
    SwvkRelocationList(SwvkRelocationList&&)                         = delete;
    auto operator=(const SwvkRelocationList&) -> SwvkRelocationList& = delete;
    auto operator=(SwvkRelocationList&&) -> SwvkRelocationList&      = delete;

    /// @brief Retrieves list of resources to move
    ///
    /// Removes items from the internally stored list. Any duplicate entries will be removed.
    /// @param count Number of entries to return
    /// @param size Maximum total resource size
    /// @returns List of resources to move
    [[nodiscard]] auto poll(uint32t count, VkDeviceSize size) -> dakt::vector<SwvkRelocationEntry>;

    /// @brief Adds relocation entry to the list
    ///
    /// If a resource is already queued for relocation, the previous entry will be overwritten.
    /// @param resource Resource to add
    /// @param allocation Resource storage
    /// @param mode Allocation mode
    /// @param changesResidency Set to @c true if the relocation request is done to alter the
    ///                         resource residency status.
    /// @returns @c true if the request was added, and @c false if a stronger request already
    ///          exists.
    auto addResource(Rc<SwvkPagedResource>&&       resource,
                     const SwvkResourceAllocation* allocation,
                     SwvkAllocationModes           mode,
                     bool                          changesResidency) -> bool;

    /// @brief Clears list
    void clear();

    /// @brief Checks whether resource list is empty
    /// @returns @c true if the list is empty
    [[nodiscard]] auto empty() const noexcept -> bool { return m_entries.empty(); }

  private:
    struct RelocationOrdering {
        [[nodiscard]] auto operator()(const SwvkResourceMemoryInfo& a,
                                      const SwvkResourceMemoryInfo& b) const noexcept -> bool {
          // Keep chunks together, then order by offset in order to increase the likelihood of
          // freeing up a contiguous block of memory.
          if (a.memory != b.memory) {
            return dakt::less<>()(a.memory, b.memory);
          }

          return a.offset > b.offset;
        }
    };

    Mutex                                                                      m_mutex;

    dakt::map<SwvkResourceMemoryInfo, SwvkRelocationEntry, RelocationOrdering> m_entries;

    dakt::unordered_map<Rc<SwvkPagedResource>, SwvkResourceMemoryInfo, RcHash> m_resources;

    SwvkResourceMemoryInfo                                                     m_last_key;
};

/// @brief Memory allocator
///
/// Allocates device memory for Vulkan resources. Memory objects will be destroyed
/// automatically.
class SwvkMemoryAllocator {
    friend SwvkResourceAllocation;
    friend SwvkLocalAllocationCache;
    friend SwvkSharedAllocationCache;

    /// Address bit that marks an allocation which is not part of a chunk
    static constexpr uint64t      kDedicatedChunkAddress = uint64t{1U} << 63U;

    static constexpr VkDeviceSize kMinChunkSize          = VkDeviceSize{4U} << 20U;
    static constexpr VkDeviceSize kMaxChunkSize          = VkDeviceSize{256U} << 20U;

    /// Assume an alignment of 256 bytes. This is enough to satisfy all buffer use cases, and
    /// matches our minimum allocation size.
    static constexpr VkDeviceSize kGlobalBufferAlignment = 256U;

    /// Minimum number of allocations we want to be able to fit into a heap
    static constexpr uint32t kMinAllocationsPerHeap      = 7U;

    /// Minimal set of buffer usage flags to consider for global buffers
    static constexpr VkBufferUsageFlags kMinGlobalBufferUsage =
      VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
      | VK_BUFFER_USAGE_TRANSFER_DST_BIT
      | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

    /// Possible buffer usage flags for descriptor buffers
    static constexpr VkBufferUsageFlags kDescriptorBufferUsage =
      VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT
      | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT;

    /// Buffer usage flag for descriptor heaps
    static constexpr VkBufferUsageFlags kDescriptorHeapUsage =
      VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT;

    /// Number of combinations of the four memory property flags the allocator tells apart
    static constexpr usize kPropertyFlagCombinations = 16U;

  public:
    explicit SwvkMemoryAllocator(SwvkDevice* device);
    ~SwvkMemoryAllocator();

    SwvkMemoryAllocator(const SwvkMemoryAllocator&)                                  = delete;
    SwvkMemoryAllocator(SwvkMemoryAllocator&&)                                       = delete;
    auto               operator=(const SwvkMemoryAllocator&) -> SwvkMemoryAllocator& = delete;
    auto               operator=(SwvkMemoryAllocator&&) -> SwvkMemoryAllocator&      = delete;

    [[nodiscard]] auto device() const noexcept -> SwvkDevice* { return m_device; }

    /// @brief Allocates memory for a regular resource
    ///
    /// This method should be used when a dedicated allocation is not required. Very large
    /// resources may still be placed in a dedicated allocation.
    /// @param requirements Memory requirements
    /// @param allocationInfo Allocation info. Some of its memory property flags may be ignored in
    ///                       case of memory pressure.
    /// @returns Allocated memory
    [[nodiscard]] auto allocateMemory(const VkMemoryRequirements& requirements,
                                      const SwvkAllocationInfo&   allocationInfo)
      -> Rc<SwvkResourceAllocation>;

    /// @brief Allocates memory for a resource
    ///
    /// Will always create a dedicated allocation.
    /// @param requirements Memory requirements
    /// @param allocationInfo Allocation info
    /// @param next Further memory properties
    /// @returns Allocated memory
    [[nodiscard]] auto allocateDedicatedMemory(const VkMemoryRequirements& requirements,
                                               const SwvkAllocationInfo&   allocationInfo,
                                               const void* next) -> Rc<SwvkResourceAllocation>;

    /// @brief Creates buffer resource
    ///
    /// Will make use of global buffers whenever possible, but may fall back to creating a
    /// dedicated Vulkan buffer.
    /// @param createInfo Buffer create info
    /// @param allocationInfo Allocation properties
    /// @param allocationCache Optional allocation cache
    /// @returns Buffer resource
    [[nodiscard]] auto createBufferResource(const VkBufferCreateInfo& createInfo,
                                            const SwvkAllocationInfo& allocationInfo,
                                            SwvkLocalAllocationCache* allocationCache)
      -> Rc<SwvkResourceAllocation>;

    /// @brief Creates image resource
    /// @param createInfo Image create info
    /// @param allocationInfo Allocation properties
    /// @param next External memory properties
    /// @returns Image resource
    [[nodiscard]] auto createImageResource(const VkImageCreateInfo&  createInfo,
                                           const SwvkAllocationInfo& allocationInfo,
                                           const void* next) -> Rc<SwvkResourceAllocation>;

    /// @brief Creates local allocation cache for buffer resources
    /// @param bufferUsage Required buffer usage flags
    /// @param properties Required memory properties
    /// @returns Local allocation cache
    [[nodiscard]] auto createAllocationCache(VkBufferUsageFlags    bufferUsage,
                                             VkMemoryPropertyFlags properties)
      -> SwvkLocalAllocationCache;

    /// @brief Imports existing image resource
    /// @param createInfo Image create info
    /// @param allocationInfo Allocation properties
    /// @param imageHandle Image handle
    /// @returns Image resource
    [[nodiscard]] auto importImageResource(const VkImageCreateInfo&  createInfo,
                                           const SwvkAllocationInfo& allocationInfo,
                                           VkImage imageHandle) -> Rc<SwvkResourceAllocation>;

    /// @brief Queries memory stats
    ///
    /// Returns the total amount of memory allocated and used for a given heap.
    /// @param heap Heap index
    /// @returns Memory stats for this heap
    [[nodiscard]] auto getMemoryStats(uint32t heap) const -> SwvkMemoryStats;

    /// @brief Retrieves detailed memory statistics
    ///
    /// Queries statistics for each memory type and each allocated chunk. Can be useful to
    /// determine the degree of memory fragmentation.
    /// @param stats Memory statistics
    void getAllocationStats(SwvkMemoryAllocationStats& stats);

    /// @brief Writes a report about all memory to the log
    ///
    /// Not cheap: takes the lock of the allocator and asks the driver.
    void logMemoryReport();

    /// @brief Finds out what is at an address on the GPU, to explain a fault of the device
    ///
    /// Only knows chunks, not memory of a single resource or of the driver.
    /// @param address Address on the GPU
    /// @returns The chunk and the resource in it, as text for the log
    [[nodiscard]] auto describeAddress(VkDeviceAddress address) -> dakt::string;

    /// @brief Queries shared cache stats
    ///
    /// Returns statistics for all shared caches.
    /// @returns Shared cache stats
    [[nodiscard]] auto getAllocationCacheStats() const -> SwvkSharedAllocationCacheStats;

    /// @brief Queries buffer memory requirements
    ///
    /// Can be used to get memory requirements without having to create a buffer object first.
    /// @param createInfo Buffer create info
    /// @param memoryRequirements Memory requirements
    /// @returns Whether the device supports the query
    [[nodiscard]] auto getBufferMemoryRequirements(const VkBufferCreateInfo& createInfo,
                                                   VkMemoryRequirements2& memoryRequirements) const
      -> bool;

    /// @brief Queries image memory requirements
    ///
    /// Can be used to get memory requirements without having to create an image object first.
    /// @param createInfo Image create info
    /// @param memoryRequirements Memory requirements
    /// @returns Whether the device supports the query
    [[nodiscard]] auto getImageMemoryRequirements(const VkImageCreateInfo& createInfo,
                                                  VkMemoryRequirements2&   memoryRequirements) const
      -> bool;

    /// @brief Registers a paged resource with cookie
    ///
    /// Useful when the allocator needs to track resources.
    /// @param resource Resource to add
    void registerResource(SwvkPagedResource* resource);

    /// @brief Unregisters a paged resource
    /// @param resource Resource to remove
    void unregisterResource(SwvkPagedResource* resource);

    /// @brief Requests to make a resource resident
    ///
    /// Attempts to move an evicted resource back to VRAM.
    /// @param resource Resource to relocate
    /// @param mode Allocation modes. Should include @c kNoFallback.
    void requestMakeResident(SwvkPagedResource* resource, SwvkAllocationModes mode);

    /// @brief Locks an allocation in place
    ///
    /// Ensures that the resource is marked as immovable so that defragmentation won't attempt to
    /// relocate it.
    void lockResourceGpuAddress(const Rc<SwvkResourceAllocation>& allocation);

    /// @brief Tells the allocator that an image is being presented, or not anymore
    ///
    /// During @c vkQueuePresentKHR, NVIDIA's driver has a lock that it also needs to bind memory to
    /// an image and to destroy one. The allocator puts both off until the present is through, so
    /// that no other thread has to wait for it.
    /// @param isPresenting Whether a present is about to begin
    void setPresenting(bool isPresenting) noexcept { m_is_presenting.store(isPresenting); }

    /// @brief Performs clean-up tasks
    ///
    /// Intended to be called periodically by a worker thread in order to initiate
    /// defragmentation, clean up the allocation cache and free unused memory. Has to be called
    /// after every present, by the thread that presents.
    void performTimedTasks();

    /// @brief Polls relocation list
    /// @param count Maximum resource count
    /// @param size Maximum total size
    /// @returns Relocation entries
    [[nodiscard]] auto pollRelocationList(uint32t count, VkDeviceSize size)
      -> dakt::vector<SwvkRelocationEntry>;

  private:
    /// @brief State of the periodic clean-up, on cache lines of its own
    struct alignas(kCacheLineSize) TimedState {
        HighResolutionClock::time_point taskDeadline;
        HighResolutionClock::time_point reportDeadline;
        dakt::chrono::seconds           reportInterval = getMemoryReportInterval();
        dakt::array<SwvkMemoryStats, VK_MAX_MEMORY_HEAPS> adapterHeapStats = {};
    };

    /// @brief Registered resources, on cache lines of their own
    struct alignas(kCacheLineSize) ResourceState {
        Mutex                                            mutex;
        dakt::unordered_map<uint64t, SwvkPagedResource*> map;
    };

    /// @brief When to use a dedicated allocation rather than a new chunk
    struct ChunkLimits {
        /// Largest chunk to create
        VkDeviceSize maxSize = 0U;
        /// Number of resources of the requested size that a chunk has to hold
        uint32t minResources = 1U;
    };

    /// References that are held until the locks of the allocator are released, since destroying a
    /// resource takes them again
    using ResourceList = dakt::vector<Rc<SwvkPagedResource>>;

    // The three cache-line-aligned members come first: any other order leaves padding in front
    // of each of them
    TimedState    m_timed;
    ResourceState m_resources;
    alignas(kCacheLineSize) SwvkRelocationList m_relocations;

    SwvkDevice*                                      m_device;

    SwvkSharingModeInfo                              m_sharing_mode_info;

    Mutex                                            m_mutex;

    uint32t                                          m_mem_type_count = 0U;
    uint32t                                          m_mem_heap_count = 0U;

    dakt::array<SwvkMemoryType, VK_MAX_MEMORY_TYPES> m_mem_types;
    dakt::array<SwvkMemoryHeap, VK_MAX_MEMORY_HEAPS> m_mem_heaps                   = {};

    VkBufferUsageFlags                               m_global_buffer_usage_flags   = 0U;
    uint32t                                          m_global_buffer_memory_types  = 0U;

    dakt::array<uint32t, kPropertyFlagCombinations>  m_mem_types_by_property_flags = {};

    SwvkResourceAllocationPool                       m_allocation_pool;

    uint64t                                          m_next_cookie = 0U;

    /// Protected by the lock of the allocator
    SwvkMemoryKindTable m_kinds                                    = {};

    /// Whether binding and destroying images would wait for a present
    dakt::atomic<bool> m_is_presenting                             = {false};
    /// Held while an image is bound that was not when it was created
    Mutex m_bind_mutex;
    /// Protects the list after it. No other lock is taken while it is held.
    Mutex m_parked_mutex;
    /// Allocations that nothing uses anymore, to be freed after the present
    SwvkResourceAllocation* m_parked = nullptr;

    /// @brief Allocates memory of one type
    /// @returns The allocation, or null if there is no room and no chunk could be added
    [[nodiscard]] auto allocateFromType(SwvkMemoryType&             type,
                                        const VkMemoryRequirements& requirements,
                                        const SwvkAllocationInfo&   allocationInfo)
      -> SwvkResourceAllocation*;

    [[nodiscard]] static auto getChunkLimits(const SwvkMemoryType& type,
                                             const SwvkMemoryPool& pool,
                                             VkDeviceSize          size,
                                             VkMemoryPropertyFlags properties) -> ChunkLimits;

    /// @returns An allocation from a local cache, or null if it cannot be used or refilled
    [[nodiscard]] auto allocateFromCache(SwvkLocalAllocationCache*   cache,
                                         const VkMemoryRequirements& requirements,
                                         VkMemoryPropertyFlags       properties)
      -> Rc<SwvkResourceAllocation>;

    /// @returns Memory for a buffer, usually with a range of a global buffer, or null
    [[nodiscard]] auto allocateGlobalBuffer(const VkMemoryRequirements& requirements,
                                            const VkBufferCreateInfo&   createInfo,
                                            const SwvkAllocationInfo&   allocationInfo)
      -> Rc<SwvkResourceAllocation>;

    /// @brief Creates a Vulkan buffer of its own
    /// @param createInfo Buffer create info
    /// @param allocationInfo Allocation properties
    /// @param allocation Memory to use if it is suitable, may be null
    [[nodiscard]] auto createDedicatedBuffer(const VkBufferCreateInfo&  createInfo,
                                             const SwvkAllocationInfo&  allocationInfo,
                                             Rc<SwvkResourceAllocation> allocation)
      -> Rc<SwvkResourceAllocation>;

    [[nodiscard]] static auto isSuitable(const SwvkResourceAllocation& allocation,
                                         const VkMemoryRequirements& requirements) noexcept -> bool;

    /// Hands a Vulkan buffer over to an allocation
    void adoptBuffer(SwvkResourceAllocation& allocation, VkBuffer buffer) const;

    /// @brief Allocates dedicated memory for an image
    /// @param image The image
    /// @param requirements Memory requirements
    /// @param allocationInfo Allocation properties
    /// @param required Whether the image cannot be suballocated, so that system memory is tried
    /// @param next Further memory properties
    [[nodiscard]] auto allocateDedicatedImage(VkImage                     image,
                                              const VkMemoryRequirements& requirements,
                                              const SwvkAllocationInfo&   allocationInfo,
                                              bool                        required,
                                              const void* next) -> Rc<SwvkResourceAllocation>;

    [[nodiscard]] auto allocateDeviceMemory(SwvkMemoryType& type,
                                            VkDeviceSize    size,
                                            const void*     next) -> SwvkDeviceMemory;

    /// Creates the buffer that covers a whole memory object. Logs a warning if that fails.
    void createGlobalBuffer(const SwvkMemoryType& type, SwvkDeviceMemory& memory) const;

    void assignMemoryDebugName(const SwvkDeviceMemory& memory, const SwvkMemoryType& type);

    [[nodiscard]] auto allocateChunkInPool(SwvkMemoryType&       type,
                                           SwvkMemoryPool&       pool,
                                           VkMemoryPropertyFlags properties,
                                           VkDeviceSize          requiredSize,
                                           VkDeviceSize          desiredSize) -> bool;

    void               freeDeviceMemory(SwvkMemoryType& type, SwvkDeviceMemory memory);

    /// @brief Binds an image to the memory of its allocation
    [[nodiscard]] auto bindImageMemory(const SwvkResourceAllocation& allocation) const -> VkResult;

    /// @brief Frees an allocation, or parks it if that would have to wait for a present
    void freeAllocation(SwvkResourceAllocation* allocation);

    void freeAllocationNow(SwvkResourceAllocation* allocation);

    /// @brief Frees what was parked during a present
    void freeParkedAllocations();

    void freeLocalCache(SwvkLocalAllocationCache* cache);

    void freeCachedAllocations(SwvkResourceAllocation* allocation);

    void freeCachedAllocationsLocked(SwvkResourceAllocation* allocation);

    void freeEmptyChunksForType(SwvkMemoryType&                 type,
                                VkDeviceSize                    allocationSize,
                                HighResolutionClock::time_point time);

    void freeEmptyChunksInHeap(const SwvkMemoryHeap&           heap,
                               VkDeviceSize                    allocationSize,
                               HighResolutionClock::time_point time);

    auto freeEmptyChunksInPool(SwvkMemoryType&                 type,
                               SwvkMemoryPool&                 pool,
                               VkDeviceSize                    allocationSize,
                               HighResolutionClock::time_point time) -> bool;

    void mapDeviceMemory(SwvkDeviceMemory& memory, VkMemoryPropertyFlags properties);

    /// @brief Counts a new allocation as one of its kind. Needs the lock.
    void countAllocation(SwvkResourceAllocation& allocation, SwvkMemoryKind kind);

    /// @brief Takes back @ref countAllocation. Needs the lock.
    void               discountAllocation(const SwvkResourceAllocation& allocation);

    [[nodiscard]] auto createAllocation(SwvkMemoryType&           type,
                                        SwvkMemoryPool&           pool,
                                        VkDeviceSize              address,
                                        VkDeviceSize              size,
                                        const SwvkAllocationInfo& allocationInfo)
      -> SwvkResourceAllocation*;

    [[nodiscard]] auto createAllocation(SwvkMemoryType&           type,
                                        const SwvkDeviceMemory&   memory,
                                        const SwvkAllocationInfo& allocationInfo)
      -> SwvkResourceAllocation*;

    [[nodiscard]] auto refillAllocationCache(SwvkLocalAllocationCache*   cache,
                                             const VkMemoryRequirements& requirements) -> bool;

    /// Fills a local cache with new allocations from existing chunks of a memory type
    [[nodiscard]] auto        fillAllocationCache(SwvkLocalAllocationCache* cache,
                                                  SwvkMemoryType&           type,
                                                  VkDeviceSize              size,
                                                  VkDeviceSize              alignment) -> bool;

    static void               getAllocationStatsForPool(const SwvkMemoryType&      type,
                                                        const SwvkMemoryPool&      pool,
                                                        SwvkMemoryAllocationStats& stats);

    [[nodiscard]] static auto determineMaxChunkSize(const SwvkMemoryType& type, bool mappable)
      -> VkDeviceSize;

    /// @returns The amount of video memory that eviction deals with at a time: what it keeps free,
    ///          looks at in one pass, and the largest resource it moves. Upstream's largest chunk.
    [[nodiscard]] static auto getEvictionSize(const SwvkMemoryType& type) -> VkDeviceSize;

    /// @returns Mask of the memory types that buffers with the given usage can be bound to
    [[nodiscard]] auto getBufferMemoryTypes(VkBufferUsageFlags usage) const -> uint32t;

    /// @returns Mask of the memory types with the given properties. Leaves out video memory if
    ///          there is system memory with these properties.
    [[nodiscard]] auto findMemoryTypes(VkMemoryPropertyFlags properties) const noexcept -> uint32t;

    void               determineBufferUsageFlagsPerMemoryType();

    void               determineMemoryTypesWithPropertyFlags();

    [[nodiscard]] auto getBufferDeviceAddress(VkBuffer buffer) const -> VkDeviceAddress;

    static void        logMemoryError(const VkMemoryRequirements& req);

    static void        logResourceInfo(const VkBufferCreateInfo& info);

    static void        logResourceInfo(const VkImageCreateInfo& info);

    void               logMemoryStats() const;

    [[nodiscard]] auto getMemoryTypeMask(VkMemoryPropertyFlags properties) const -> uint32t;

    [[nodiscard]] auto findGlobalBufferMemoryTypeMask(VkBufferUsageFlags usage) const -> uint32t;

    void               updateMemoryHeapBudgets();

    void               updateMemoryHeapStats(uint32t heapIndex);

    /// @brief Looks up the resource that an allocation belongs to. Needs the resource lock.
    /// @returns The resource, or null if it does not exist anymore
    [[nodiscard]] auto acquireResourceLocked(const SwvkResourceAllocation& allocation) const
      -> Rc<SwvkPagedResource>;

    void moveDefragChunk(SwvkMemoryType& type, ResourceList& acquired);

    /// @returns Whether enough memory is wasted, or the budget exceeded, to move resources
    [[nodiscard]] auto needsDefrag(const SwvkMemoryType& type) const -> bool;

    /// @returns The chunk that is cheapest to empty, if the others have room for its contents
    [[nodiscard]] auto findDefragChunk(SwvkMemoryPool& pool) const -> dakt::optional<uint32t>;

    void               pickDefragChunk(SwvkMemoryType& type);

    /// @brief Demotes resources, and queues the ones that were already demoted for eviction
    /// @param allocations The allocations to look at
    /// @param maxAllocationSize Larger allocations are skipped
    /// @param maxEvictedSize Amount of evicted memory to stop at
    /// @param acquired Receives a reference to every resource that was looked at
    /// @returns Amount of memory queued for eviction
    auto               evictAllocations(const SwvkResourceAllocationList& allocations,
                                        VkDeviceSize                      maxAllocationSize,
                                        VkDeviceSize                      maxEvictedSize,
                                        ResourceList&                     acquired) -> VkDeviceSize;

    void               evictResources(SwvkMemoryType& type, ResourceList& acquired);

    void               performTimedTasksLocked(HighResolutionClock::time_point currentTime,
                                               ResourceList&                   acquired);

    [[nodiscard]] auto enableDefrag() const -> bool;
};

inline void SwvkResourceAllocation::free() {
  m_allocator->freeAllocation(this);
}

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_MEMORY_HXX
