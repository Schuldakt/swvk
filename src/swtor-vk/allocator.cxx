/// @file allocator.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Page allocator and pool allocator for address ranges within memory chunks
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <span>
#include <utility>

#include <swtor-vk/allocator.hxx>
#include <util/bit.hxx>
#include <util/math.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

auto SwvkPageAllocator::alloc(uint64t size, uint64t alignment) -> int64t {
  const auto   PageCount = static_cast<uint32t>((size + kPageSize - 1U) / kPageSize);
  const auto   PageAlign = static_cast<uint32t>((alignment + kPageSize - 1U) / kPageSize);

  const int32t PageIndex = allocPages(PageCount, PageAlign);
  return PageIndex < 0 ? -1 : int64t{PageIndex} * static_cast<int64t>(kPageSize);
}

auto SwvkPageAllocator::allocPages(uint32t count, uint32t alignment) -> int32t {
  // Every entry before this index is large enough. Go from the smallest of them to the largest.
  for (int32t index = searchFreeList(count) - 1; index >= 0; index--) {
    PageRange entry  = m_free_list[static_cast<usize>(index)];

    // The chunk index is the same regardless of alignment. Skip chunk if it does not accept new
    // allocations.
    ChunkInfo& chunk = m_chunks[entry.index >> kChunkPageBits];

    if (chunk.disabled) [[unlikely]] {
      continue;
    }

    if ((entry.index & (alignment - 1U)) == 0U) [[likely]] {
      // If the current free range is sufficiently aligned, we can use it as-is and simply modify
      // the remaining free list entry.
      const uint32t PageIndex  = entry.index;

      entry.index             += count;
      entry.count             -= count;

      insertFreeRange(entry, index);

      chunk.pagesUsed += count;
      return static_cast<int32t>(PageIndex);
    }

    // Apply alignment and skip if the free range is too small.
    const uint32t PageIndex = align(entry.index, alignment);

    if (PageIndex + count > entry.index + entry.count) {
      continue;
    }

    // Insert free range before the first allocated page, guaranteed to be non-empty at this
    // point.
    insertFreeRange({.index = entry.index, .count = PageIndex - entry.index}, index);

    // Insert free range after the last allocated page.
    const PageRange NextRange = {
     .index = PageIndex + count,
     .count = entry.index + entry.count - (PageIndex + count),
    };

    if (NextRange.count != 0U) {
      insertFreeRange(NextRange, -1);
    }

    chunk.pagesUsed += count;
    return static_cast<int32t>(PageIndex);
  }

  return -1;
}

auto SwvkPageAllocator::free(uint64t address, uint64t size) -> bool {
  const auto PageIndex = static_cast<uint32t>(address / kPageSize);
  const auto PageCount = static_cast<uint32t>((size + kPageSize - 1U) / kPageSize);

  return freePages(PageIndex, PageCount);
}

auto SwvkPageAllocator::freePages(uint32t index, uint32t count) -> bool {
  // Use the lookup table to quickly determine which free ranges we can actually merge with. A
  // range never crosses a chunk boundary.
  int32t prevRange = -1;
  int32t nextRange = -1;

  if ((index & kChunkPageMask) != 0U) {
    prevRange = m_free_list_lut_by_page[index - 1U];
  }

  if (((index + count) & kChunkPageMask) != 0U) {
    nextRange = m_free_list_lut_by_page[index + count];
  }

  if (prevRange < 0 && nextRange < 0) {
    // No adjacent range, need to insert a new one
    insertFreeRange({.index = index, .count = count}, -1);
  } else if (prevRange < 0) {
    // One adjacent range after the current one
    PageRange range  = m_free_list[static_cast<usize>(nextRange)];
    range.index      = index;
    range.count     += count;

    insertFreeRange(range, nextRange);
  } else if (nextRange < 0) {
    // One adjacent range before the current one
    PageRange range  = m_free_list[static_cast<usize>(prevRange)];
    range.count     += count;

    insertFreeRange(range, prevRange);
  } else {
    // Two adjacent ranges, need to merge with both and replace one while removing the other.
    const PageRange Prev        = m_free_list[static_cast<usize>(prevRange)];
    const PageRange Next        = m_free_list[static_cast<usize>(nextRange)];

    const PageRange MergedRange = {
     .index = Prev.index,
     .count = Next.index + Next.count - Prev.index,
    };

    // Remove the range at the higher index, then replace the one at the lower index with the
    // merged range. The order is important here since having overlapping entries in the free
    // list would cause issues for the look-up table, and using the correct indices is important
    // since the index for the second operation could otherwise be invalidated.
    insertFreeRange({}, dakt::max(prevRange, nextRange));
    insertFreeRange(MergedRange, dakt::min(prevRange, nextRange));
  }

  ChunkInfo& chunk  = m_chunks[index >> kChunkPageBits];
  chunk.pagesUsed  -= count;
  return chunk.pagesUsed == 0U;
}

auto SwvkPageAllocator::addChunk(uint64t size) -> uint32t {
  int32t chunkIndex = m_free_chunk;

  if (chunkIndex < 0) {
    chunkIndex = static_cast<int32t>(m_chunks.size());

    m_free_list_lut_by_page.resize((m_chunks.size() + 1U) << kChunkPageBits, -1);
    m_chunks.emplace_back();
  }

  ChunkInfo& chunk      = m_chunks[static_cast<usize>(chunkIndex)];
  m_free_chunk          = chunk.nextChunk;

  chunk.pageCount       = static_cast<uint32t>(size / kPageSize);
  chunk.pagesUsed       = 0U;
  chunk.nextChunk       = -1;
  chunk.disabled        = false;

  const PageRange Range = {
   .index = static_cast<uint32t>(chunkIndex) << kChunkPageBits,
   .count = chunk.pageCount,
  };

  insertFreeRange(Range, -1);

  return static_cast<uint32t>(chunkIndex);
}

void SwvkPageAllocator::removeChunk(uint32t chunkIndex) {
  ChunkInfo& chunk        = m_chunks[chunkIndex];
  chunk.pageCount         = 0U;
  chunk.pagesUsed         = 0U;
  chunk.nextChunk         = dakt::exchange(m_free_chunk, static_cast<int32t>(chunkIndex));
  chunk.disabled          = true;

  // An empty chunk is one free range that starts at its first page; replacing that range with an
  // empty one removes it
  const uint32t PageIndex = chunkIndex << kChunkPageBits;
  insertFreeRange({.index = PageIndex, .count = 0U}, m_free_list_lut_by_page[PageIndex]);
}

void SwvkPageAllocator::killChunk(uint32t chunkIndex) {
  m_chunks[chunkIndex].disabled = true;
}

void SwvkPageAllocator::reviveChunk(uint32t chunkIndex) {
  m_chunks[chunkIndex].disabled = false;
}

auto SwvkPageAllocator::reviveChunks() -> uint32t {
  uint32t count = 0U;

  for (ChunkInfo& chunk : m_chunks) {
    if (chunk.pageCount != 0U && chunk.disabled) {
      chunk.disabled  = false;
      count          += 1U;
    }
  }

  return count;
}

void SwvkPageAllocator::getPageAllocationMask(uint32t             chunkIndex,
                                              dakt::span<uint32t> pageMask) const {
  constexpr uint32t kAllPages = ~0U;

  // Initialize bit mask with all ones
  const ChunkInfo& Chunk      = m_chunks[chunkIndex];

  const uint32t    FullCount  = Chunk.pageCount / bit::kBitsPerDword;
  const uint32t    LastCount  = Chunk.pageCount % bit::kBitsPerDword;

  dakt::ranges::fill(pageMask.first(FullCount), kAllPages);

  if (LastCount != 0U) {
    pageMask[FullCount] = (1U << LastCount) - 1U;
  }

  // Iterate over free list and set all pages included in the current chunk to 0.
  for (PageRange range : m_free_list) {
    if ((range.index >> kChunkPageBits) != chunkIndex) {
      continue;
    }

    range.index         &= kChunkPageMask;

    uint32t       index  = range.index / bit::kBitsPerDword;
    const uint32t Shift  = range.index % bit::kBitsPerDword;

    if (Shift + range.count < bit::kBitsPerDword) {
      // Entire free range fits in one single mask
      pageMask[index] ^= ((1U << range.count) - 1U) << Shift;
      continue;
    }

    if (Shift != 0U) {
      pageMask[index] ^= kAllPages << Shift;
      index           += 1U;
      range.count     -= bit::kBitsPerDword - Shift;
    }

    while (range.count >= bit::kBitsPerDword) {
      pageMask[index]  = 0U;
      index           += 1U;
      range.count     -= bit::kBitsPerDword;
    }

    if (range.count != 0U) {
      pageMask[index] &= kAllPages << range.count;
    }
  }
}

auto SwvkPageAllocator::searchFreeList(uint32t count) const -> int32t {
  // Find the insertion index of a free list entry with the given page count. All entries with an
  // index lower than but not equal to the return value will have a page count greater than or
  // equal to count.
  if (m_free_list.empty()) [[unlikely]] {
    return 0;
  }

  // Do a binary search, but optimize for the common case where we request a small page count
  usize lo = 0U;
  usize hi = m_free_list.size();

  if (count <= m_free_list.back().count) {
    return static_cast<int32t>(hi);
  }

  while (lo < hi) {
    const usize Mid = (lo + hi) / 2U;

    if (count <= m_free_list[Mid].count) {
      lo = Mid + 1U;
    } else {
      hi = Mid;
    }
  }

  return static_cast<int32t>(lo);
}

void SwvkPageAllocator::addLutEntry(const PageRange& range, int32t index) {
  m_free_list_lut_by_page[range.index]                    = index;
  m_free_list_lut_by_page[range.index + range.count - 1U] = index;
}

void SwvkPageAllocator::removeLutEntry(const PageRange& range) {
  m_free_list_lut_by_page[range.index]                    = -1;
  m_free_list_lut_by_page[range.index + range.count - 1U] = -1;
}

void SwvkPageAllocator::insertFreeRange(PageRange newRange, int32t currentIndex) {
  usize count = m_free_list.size();
  auto  index = static_cast<usize>(currentIndex);

  if (currentIndex < 0) [[unlikely]] {
    m_free_list.emplace_back();
    index  = count;
    count += 1U;
  }

  // Remove old range from the LUT since it gets replaced
  const PageRange OldRange = m_free_list[index];

  if (OldRange.count != 0U) [[likely]] {
    removeLutEntry(OldRange);
  }

  // Move range within the free list until the proper ordering is restored again and update LUT
  // entries for all ranges we move in the process.
  if (newRange.count < OldRange.count) {
    while (index + 1U < count) {
      const PageRange Next = m_free_list[index + 1U];

      if (newRange.count >= Next.count) {
        break;
      }

      addLutEntry(Next, static_cast<int32t>(index));
      m_free_list[index]  = Next;
      index              += 1U;
    }
  } else if (newRange.count > OldRange.count) {
    while (index != 0U) {
      const PageRange Prev = m_free_list[index - 1U];

      if (newRange.count <= Prev.count) {
        break;
      }

      addLutEntry(Prev, static_cast<int32t>(index));
      m_free_list[index]  = Prev;
      index              -= 1U;
    }
  }

  if (newRange.count != 0U) {
    m_free_list[index] = newRange;
    addLutEntry(newRange, static_cast<int32t>(index));
  } else {
    m_free_list.pop_back();
  }
}

auto SwvkPoolAllocator::alloc(uint64t size) -> int64t {
  const uint32t ListIndex    = computeListIndex(size);
  const uint32t PoolCapacity = computePoolCapacity(ListIndex);

  // Obtain a page for the size category
  int32t pageIndex           = pageList(ListIndex).head;

  if (pageIndex >= 0) [[likely]] {
    uint32t chunkIndex = static_cast<uint32t>(pageIndex) >> SwvkPageAllocator::kChunkPageBits;

    // If the selected page is from a dead chunk, do not allocate into it anymore so that the chunk
    // can actually be freed.
    if (!m_page_allocator->chunkIsAvailable(chunkIndex)) [[unlikely]] {
      int32t nextIndex = pageIndex;
      bool   searching = true;

      // Move dead pages to the end of the list until a live one is at the head, or every page
      // has been looked at once. This works because we add pages to the end.
      while (searching) {
        removePageFromList(static_cast<uint32t>(nextIndex), ListIndex);
        addPageToList(static_cast<uint32t>(nextIndex), ListIndex);

        nextIndex  = pageList(ListIndex).head;
        chunkIndex = static_cast<uint32t>(nextIndex) >> SwvkPageAllocator::kChunkPageBits;
        searching  = nextIndex != pageIndex && !m_page_allocator->chunkIsAvailable(chunkIndex);
      }

      // Allocate a new page if the entire list is dead
      pageIndex = nextIndex != pageIndex ? nextIndex : -1;
    }
  }

  if (pageIndex < 0) [[unlikely]] {
    pageIndex = allocPage(ListIndex);

    if (pageIndex < 0) {
      return -1;
    }

    // Initialize suballocator for the page
    PageInfo& page = m_page_infos[static_cast<usize>(pageIndex)];

    // Initialize free mask with the first item marked as used
    page.freeMask  = (MaskType{2U} << (dakt::min(PoolCapacity, kMaxCapacity) - 1U)) - 2U;

    return static_cast<int64t>(computeByteAddress(static_cast<uint32t>(pageIndex), 0U, ListIndex));
  }

  const auto Page          = static_cast<uint32t>(pageIndex);
  PageInfo&  page          = m_page_infos[Page];

  // Allocate the first free item
  const uint32t ItemIndex  = bit::tzCnt(page.freeMask);
  page.freeMask           &= page.freeMask - 1U;

  if (page.freeMask == 0U) [[unlikely]] {
    removePageFromList(Page, ListIndex);
  }

  return static_cast<int64t>(computeByteAddress(Page, ItemIndex, ListIndex));
}

auto SwvkPoolAllocator::free(uint64t address, uint64t size) -> bool {
  const uint32t ListIndex    = computeListIndex(size);

  const uint32t PageIndex    = computePageIndexFromByteAddress(address);
  const uint32t ItemIndex    = computeItemIndexFromByteAddress(address, ListIndex);

  const uint32t PoolCapacity = computePoolCapacity(ListIndex);

  // Return the allocation to the given pool and add the page back to the free list if it was
  // previously full. If the page is now unused, return it to the allocator.
  PageInfo& page             = m_page_infos[PageIndex];

  if (page.freeMask == 0U) [[unlikely]] {
    addPageToList(PageIndex, ListIndex);
  }

  page.freeMask |= MaskType{1U} << ItemIndex;

  // Every item is free once the lowest PoolCapacity bits are all set
  if (bit::tzCnt(page.freeMask + 1U) >= PoolCapacity) [[unlikely]] {
    return freePage(PageIndex, ListIndex);
  }

  return false;
}

auto SwvkPoolAllocator::allocPage(uint32t listIndex) -> int32t {
  const int32t PageIndex = m_page_allocator->allocPages(1U, 1U);

  if (PageIndex < 0) [[unlikely]] {
    return -1;
  }

  const auto Page = static_cast<uint32t>(PageIndex);

  if (Page >= m_page_infos.size()) [[unlikely]] {
    const usize ChunkCount = (Page >> SwvkPageAllocator::kChunkPageBits) + 1U;
    m_page_infos.resize(ChunkCount << SwvkPageAllocator::kChunkPageBits);
  }

  addPageToList(Page, listIndex);
  return PageIndex;
}

auto SwvkPoolAllocator::freePage(uint32t pageIndex, uint32t listIndex) -> bool {
  removePageFromList(pageIndex, listIndex);

  return m_page_allocator->freePages(pageIndex, 1U);
}

void SwvkPoolAllocator::addPageToList(uint32t pageIndex, uint32t listIndex) {
  // Add page to the end of the list. Allocations within a single page often have similar
  // lifetimes, so not reusing the page immediately increases the chances of it getting freed.
  PageList& list = pageList(listIndex);
  PageInfo& page = m_page_infos[pageIndex];

  page.prev      = list.tail;

  if (page.prev >= 0) {
    m_page_infos[static_cast<usize>(page.prev)].next = static_cast<int32t>(pageIndex);
  } else {
    list.head = static_cast<int32t>(pageIndex);
  }

  list.tail = static_cast<int32t>(pageIndex);
}

void SwvkPoolAllocator::removePageFromList(uint32t pageIndex, uint32t listIndex) {
  // The list of non-full pages is organized in a double-linked list so that entries can get
  // removed in constant time whenever a page gets filled or removed.
  PageList& list = pageList(listIndex);
  PageInfo& page = m_page_infos[pageIndex];

  if (page.prev >= 0) {
    m_page_infos[static_cast<usize>(page.prev)].next = page.next;
  } else {
    list.head = page.next;
  }

  if (page.next >= 0) {
    m_page_infos[static_cast<usize>(page.next)].prev = page.prev;
  } else {
    list.tail = page.prev;
  }

  page.prev = -1;
  page.next = -1;
}

auto SwvkPoolAllocator::computeListIndex(uint64t size) noexcept -> uint32t {
  size = dakt::max(size, kMinSize);

  // Use leading zero count to determine the size category and basically round up to the next
  // power of two. Pools are ordered by allocation size in descending order.
  return bit::lzCnt(static_cast<uint32t>(size) - 1U)
         - (bit::kBitsPerDword + 1U - SwvkPageAllocator::kPageBits);
}

auto SwvkPoolAllocator::computePoolCapacity(uint32t index) noexcept -> uint32t {
  // Number of objects we can allocate in the pool
  return 2U << index;
}

auto SwvkPoolAllocator::computeByteAddress(uint32t page, uint32t index, uint32t list) noexcept
  -> uint64t {
  const uint32t Shift = SwvkPageAllocator::kPageBits - 1U - list;
  return (SwvkPageAllocator::kPageSize * uint64t{page}) + (index << Shift);
}

auto SwvkPoolAllocator::computePageIndexFromByteAddress(uint64t address) noexcept -> uint32t {
  return static_cast<uint32t>(address / SwvkPageAllocator::kPageSize);
}

auto SwvkPoolAllocator::computeItemIndexFromByteAddress(uint64t address, uint32t list) noexcept
  -> uint32t {
  const uint32t Shift = SwvkPageAllocator::kPageBits - 1U - list;
  return static_cast<uint32t>((address & (SwvkPageAllocator::kPageSize - 1U)) >> Shift);
}

DAKTLIB_END_NAMESPACE_SWVK
