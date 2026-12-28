/// @file allocator_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the invariants of the page and pool allocators
///
/// The port was compared result for result with the DXVK implementation over millions of random
/// operations when it was written. This test keeps the properties that have to hold in any case.
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <span>
#include <vector>

#include <support/check.hxx>
#include <swtor-vk/allocator.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr uint32t kChunkPages = 256U;
constexpr uint64t kChunkSize  = kChunkPages * SwvkPageAllocator::kPageSize;
constexpr usize   kMaskWords  = kChunkPages / 32U;

/// @brief Deterministic pseudo-random sequence
class Lcg {
  public:
    [[nodiscard]] constexpr auto next(uint32t bound) noexcept -> uint32t {
      constexpr uint32t kMultiplier = 1'664'525U;
      constexpr uint32t kIncrement  = 1'013'904'223U;
      constexpr uint32t kShift      = 8U;

      m_state                       = (m_state * kMultiplier) + kIncrement;
      return (m_state >> kShift) % bound;
    }

  private:
    uint32t m_state = 1U;
};

struct Range {
    uint32t index = 0U;
    uint32t count = 0U;
};

/// @returns Number of pages that the allocation mask of chunk 0 marks as allocated
auto allocatedPages(const SwvkPageAllocator& allocator) -> uint32t {
  dakt::array<uint32t, kMaskWords> mask = {};
  allocator.getPageAllocationMask(0U, mask);

  uint32t count = 0U;

  for (const uint32t Word : mask) {
    count += static_cast<uint32t>(dakt::popcount(Word));
  }

  return count;
}

void checkPageAllocator(test::Checker& checker) {
  constexpr uint32t kSteps       = 4'000U;
  constexpr uint32t kMaxCount    = 24U;
  constexpr uint32t kMaxAlignLog = 4U;

  SwvkPageAllocator allocator;
  checker.check(allocator.allocPages(1U, 1U) == -1, "no chunk, no pages");

  checker.check(allocator.addChunk(kChunkSize) == 0U && allocator.pageCount(0U) == kChunkPages,
                "first chunk");

  Lcg                 lcg;
  dakt::vector<Range> live;
  dakt::vector<bool>  used(kChunkPages, false);

  bool                overlapFree   = true;
  bool                aligned       = true;
  bool                countsMatch   = true;
  bool                emptyReported = true;

  for (uint32t step = 0U; step < kSteps; step++) {
    if (live.empty() || lcg.next(3U) != 0U) {
      const uint32t Count = 1U + lcg.next(kMaxCount);
      const uint32t Align = 1U << lcg.next(kMaxAlignLog);
      const int32t  Index = allocator.allocPages(Count, Align);

      if (Index >= 0) {
        const auto First = static_cast<uint32t>(Index);
        aligned          = aligned && (First % Align) == 0U && First + Count <= kChunkPages;

        for (uint32t page = First; page < First + Count; page++) {
          overlapFree = overlapFree && !used[page];
          used[page]  = true;
        }

        live.push_back({.index = First, .count = Count});
      }
    } else {
      const usize Slot  = lcg.next(static_cast<uint32t>(live.size()));
      const Range Freed = live[Slot];
      live[Slot]        = live.back();
      live.pop_back();

      for (uint32t page = Freed.index; page < Freed.index + Freed.count; page++) {
        used[page] = false;
      }

      const bool bEmpty = allocator.freePages(Freed.index, Freed.count);
      emptyReported     = emptyReported && bEmpty == live.empty();
    }

    const auto Used = static_cast<uint32t>(dakt::ranges::count(used, true));
    countsMatch =
      countsMatch && allocator.pagesUsed(0U) == Used && allocatedPages(allocator) == Used;
  }

  checker.check(overlapFree, "allocations never overlap");
  checker.check(aligned, "allocations are aligned and inside the chunk");
  checker.check(countsMatch, "used page count and allocation mask agree with the allocations");
  checker.check(emptyReported, "freeing reports exactly when the chunk becomes empty");

  for (const Range& range : live) {
    allocator.freePages(range.index, range.count);
  }

  // Everything has been merged back into one range
  checker.check(allocator.allocPages(kChunkPages, 1U) == 0, "the whole chunk is free again");
  checker.check(allocator.freePages(0U, kChunkPages), "and can be freed in one piece");

  allocator.killChunk(0U);
  checker.check(!allocator.chunkIsAvailable(0U) && allocator.allocPages(1U, 1U) == -1,
                "a killed chunk hands out nothing");
  checker.check(allocator.reviveChunks() == 1U && allocator.allocPages(1U, 1U) == 0,
                "a revived chunk does");
  allocator.freePages(0U, 1U);

  allocator.removeChunk(0U);
  checker.check(allocator.pageCount(0U) == 0U && allocator.allocPages(1U, 1U) == -1,
                "a removed chunk is gone");
  checker.check(allocator.addChunk(kChunkSize) == 0U, "its slot is reused");

  const int64t Address = allocator.alloc(SwvkPageAllocator::kPageSize + 1U, 1U);
  checker.check(Address == 0 && allocator.pagesUsed(0U) == 2U, "byte sizes round up to pages");
  checker.check(allocator.free(0U, SwvkPageAllocator::kPageSize + 1U), "byte range freed");
}

void checkPoolAllocator(test::Checker& checker) {
  constexpr uint32t kSteps        = 20'000U;
  // Three in five steps allocate, the others free
  constexpr uint32t kChoices      = 5U;
  constexpr uint32t kAllocChoices = 3U;
  constexpr auto    kSizes        = dakt::to_array<uint64t>(
    {1U, 200U, 256U, 300U, 1'000U, 4'096U, 5'000U, SwvkPoolAllocator::kMaxSize});

  struct Item {
      uint64t address = 0U;
      uint64t size    = 0U;
  };

  SwvkPageAllocator pages;
  SwvkPoolAllocator pool(pages);

  checker.check(pool.alloc(1U) == -1, "no chunk, no pool allocations");
  pages.addChunk(kChunkSize);

  Lcg                lcg;
  dakt::vector<Item> live;
  bool               distinct = true;
  bool               placed   = true;

  for (uint32t step = 0U; step < kSteps; step++) {
    if (live.empty() || lcg.next(kChoices) < kAllocChoices) {
      const uint64t Size    = dakt::span(kSizes)[lcg.next(static_cast<uint32t>(kSizes.size()))];
      const int64t  Address = pool.alloc(Size);

      if (Address < 0) {
        continue;
      }

      // Items are as large as the size rounded up to a power of two, and aligned to that
      const uint64t Slot = dakt::bit_ceil(dakt::max(Size, SwvkPoolAllocator::kMinSize));
      const auto    Addr = static_cast<uint64t>(Address);
      placed             = placed && (Addr % Slot) == 0U && Addr + Slot <= kChunkSize;

      for (const Item& other : live) {
        const uint64t OtherSlot =
          dakt::bit_ceil(dakt::max(other.size, SwvkPoolAllocator::kMinSize));
        distinct = distinct && (Addr + Slot <= other.address || other.address + OtherSlot <= Addr);
      }

      live.push_back({.address = Addr, .size = Size});
    } else {
      const usize Slot  = lcg.next(static_cast<uint32t>(live.size()));
      const Item  Freed = live[Slot];
      live[Slot]        = live.back();
      live.pop_back();

      pool.free(Freed.address, Freed.size);
    }
  }

  checker.check(placed, "pool items are aligned to their size class");
  checker.check(distinct, "pool items never overlap");

  bool lastEmptied = false;

  for (const Item& item : live) {
    lastEmptied = pool.free(item.address, item.size);
  }

  checker.check(lastEmptied && pages.pagesUsed(0U) == 0U, "freeing every item returns every page");
}

auto run() -> int {
  test::Checker checker;

  checkPageAllocator(checker);
  checkPoolAllocator(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
