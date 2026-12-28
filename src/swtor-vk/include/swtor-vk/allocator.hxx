/// @file allocator.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Page allocator and pool allocator for address ranges within memory chunks
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_ALLOCATOR_HXX
#define SWVK_SWTOR_VK_ALLOCATOR_HXX

#include <core/config>

#include <array>
#include <span>
#include <vector>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Page allocator
///
/// Implements a best-fit allocation strategy for coarse allocations using an ordered free list.
/// While allocating and freeing memory are both linear in the worst case, the allocator minimizes
/// the number of free list entries and makes merging adjacent ranges cheap with a look-up table.
/// It only hands out addresses; the memory they refer to is managed by its user.
class SwvkPageAllocator {

  public:
    /// Page size. While the allocator interface is fully designed around pages, defining a page
    /// size is useful for classes built on top of it. Upstream has 64 KiB, which wastes a tenth of
    /// the memory for textures of the game: most have 20 to 90 KiB.
    static constexpr uint32t kPageBits         = 14U;
    static constexpr uint64t kPageSize         = uint64t{1U} << kPageBits;

    /// Maximum number of pages per chunk. Chunks represent contiguous memory allocations whose
    /// free regions can be merged.
    static constexpr uint32t kChunkPageBits    = 12U;
    static constexpr uint32t kChunkPageMask    = (1U << kChunkPageBits) - 1U;

    /// Chunk address bits. Can be used to quickly compute the chunk index and allocation offset
    /// within the chunk from a raw byte address.
    static constexpr uint32t kChunkAddressBits = kChunkPageBits + kPageBits;
    static constexpr uint64t kChunkAddressMask = (uint64t{1U} << kChunkAddressBits) - 1U;
    static constexpr uint64t kMaxChunkSize     = uint64t{1U} << kChunkAddressBits;

    /// @returns Number of chunk slots, including ones that have been removed
    [[nodiscard]] auto chunkCount() const noexcept -> uint32t {
      return static_cast<uint32t>(m_chunks.size());
    }

    /// @returns Number of pages of a chunk
    [[nodiscard]] auto pageCount(uint32t chunkIndex) const -> uint32t {
      return m_chunks.at(chunkIndex).pageCount;
    }

    /// @returns Number of allocated pages of a chunk
    [[nodiscard]] auto pagesUsed(uint32t chunkIndex) const -> uint32t {
      return m_chunks.at(chunkIndex).pagesUsed;
    }

    /// @returns Whether a chunk accepts new allocations
    [[nodiscard]] auto chunkIsAvailable(uint32t chunkIndex) const -> bool {
      return !m_chunks.at(chunkIndex).disabled;
    }

    /// @brief Allocates a byte range
    /// @param size Size in bytes, rounded up to whole pages
    /// @param alignment Alignment in bytes. Its page count has to be a power of two.
    /// @returns The address, or -1 if no chunk has a free range that is large enough
    [[nodiscard]] auto alloc(uint64t size, uint64t alignment) -> int64t;

    /// @brief Allocates pages
    /// @param count Number of pages
    /// @param alignment Alignment in pages, a power of two
    /// @returns Index of the first page, or -1 if no chunk has enough consecutive free pages
    [[nodiscard]] auto allocPages(uint32t count, uint32t alignment) -> int32t;

    /// @brief Frees a byte range from @ref alloc
    /// @returns Whether the chunk has become empty
    auto free(uint64t address, uint64t size) -> bool;

    /// @brief Frees pages from @ref allocPages
    /// @returns Whether the chunk has become empty
    auto freePages(uint32t index, uint32t count) -> bool;

    /// @brief Adds a chunk, reusing the slot of a removed one if there is any
    /// @param size Size of the chunk in bytes, at most @c kMaxChunkSize
    /// @returns Chunk index
    auto addChunk(uint64t size) -> uint32t;

    /// @brief Removes a chunk, which must not have any allocated pages
    void removeChunk(uint32t chunkIndex);

    /// @brief Stops a chunk from accepting new allocations, so that it can drain
    void killChunk(uint32t chunkIndex);

    /// @brief Lets a killed chunk accept allocations again
    void reviveChunk(uint32t chunkIndex);

    /// @brief Revives every killed chunk
    /// @returns Number of chunks that were revived
    auto reviveChunks() -> uint32t;

    /// @brief Queries which pages of a chunk are allocated
    /// @param chunkIndex Chunk index
    /// @param pageMask Receives one bit per page, lowest page first, set if the page is
    ///                 allocated. Needs one word per 32 pages of the chunk, rounded up.
    void getPageAllocationMask(uint32t chunkIndex, dakt::span<uint32t> pageMask) const;

  private:
    struct ChunkInfo {
        uint32t pageCount = 0U;
        uint32t pagesUsed = 0U;
        int32t  nextChunk = -1;
        bool    disabled  = false;
    };

    struct PageRange {
        uint32t index = 0U;
        uint32t count = 0U;
    };

    /// Free ranges, ordered by page count from largest to smallest
    dakt::vector<PageRange> m_free_list;
    /// For the first and last page of each free range, the index of that range in the free list
    dakt::vector<int32t>    m_free_list_lut_by_page;
    dakt::vector<ChunkInfo> m_chunks;
    int32t                  m_free_chunk = -1;

    [[nodiscard]] auto      searchFreeList(uint32t count) const -> int32t;

    void                    addLutEntry(const PageRange& range, int32t index);
    void                    removeLutEntry(const PageRange& range);
    void                    insertFreeRange(PageRange newRange, int32t currentIndex);
};

/// @brief Pool allocator
///
/// Implements a fast allocator for objects less than the size of one page. Uses a regular page
/// allocator to allocate backing storage for each object pool.
class SwvkPoolAllocator {
    // One bit per item of a page
    using MaskType                            = uint64t;

    static constexpr uint32t kMaxCapacityBits = 6U;
    static constexpr uint32t kMaxCapacity     = 1U << kMaxCapacityBits;

  public:
    /// Allocation granularity. Smaller allocations are rounded up to be at least of this size.
    static constexpr uint64t kMinSize = SwvkPageAllocator::kPageSize >> kMaxCapacityBits;

    /// Maximum supported allocation size. Always set to half a page so that any pools we manage
    /// can at least hold two allocations.
    static constexpr uint64t kMaxSize = SwvkPageAllocator::kPageSize >> 1U;

    explicit SwvkPoolAllocator(SwvkPageAllocator& pageAllocator) noexcept
        : m_page_allocator(&pageAllocator) {}

    /// @brief Allocates memory from an object pool
    /// @param size Size in bytes, at most @c kMaxSize. Rounded up to a power of two.
    /// @returns The address, or -1 if the page allocator is out of pages
    [[nodiscard]] auto alloc(uint64t size) -> int64t;

    /// @brief Frees an allocation
    /// @param address Address from @ref alloc
    /// @param size The size that was passed to @ref alloc
    /// @returns Whether the chunk that the allocation was in has become empty
    auto free(uint64t address, uint64t size) -> bool;

  private:
    struct PageList {
        int32t head = -1;
        int32t tail = -1;
    };

    struct PageInfo {
        /// Items of the page that are free
        MaskType freeMask = 0U;
        int32t   prev     = -1;
        int32t   next     = -1;
    };

    SwvkPageAllocator*     m_page_allocator;

    dakt::vector<PageInfo> m_page_infos;

    /// Pages with free items, one list per size category
    dakt::array<PageList, kMaxCapacityBits> m_page_lists = {};

    [[nodiscard]] auto                      pageList(uint32t listIndex) noexcept -> PageList& {
      return dakt::span(m_page_lists)[listIndex];
    }

    [[nodiscard]] auto        allocPage(uint32t listIndex) -> int32t;
    auto                      freePage(uint32t pageIndex, uint32t listIndex) -> bool;

    void                      addPageToList(uint32t pageIndex, uint32t listIndex);
    void                      removePageFromList(uint32t pageIndex, uint32t listIndex);

    [[nodiscard]] static auto computeListIndex(uint64t size) noexcept -> uint32t;
    [[nodiscard]] static auto computePoolCapacity(uint32t index) noexcept -> uint32t;
    [[nodiscard]] static auto computeByteAddress(uint32t page, uint32t index, uint32t list) noexcept
      -> uint64t;
    [[nodiscard]] static auto computePageIndexFromByteAddress(uint64t address) noexcept -> uint32t;
    [[nodiscard]] static auto computeItemIndexFromByteAddress(uint64t address,
                                                              uint32t list) noexcept -> uint32t;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_ALLOCATOR_HXX
