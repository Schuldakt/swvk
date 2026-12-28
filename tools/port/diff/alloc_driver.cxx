#include <core/config>
#include <cstdio>
#include <random>
#include <vector>
#include <swtor-vk/allocator.hxx>
extern "C" {
void*    up_new();
int32_t  up_allocPages(void*, uint32_t, uint32_t);
int64_t  up_alloc(void*, uint64_t, uint64_t);
int      up_freePages(void*, uint32_t, uint32_t);
int      up_free(void*, uint64_t, uint64_t);
uint32_t up_addChunk(void*, uint64_t);
void     up_removeChunk(void*, uint32_t);
void     up_killChunk(void*, uint32_t);
void     up_reviveChunk(void*, uint32_t);
uint32_t up_reviveChunks(void*);
uint32_t up_pagesUsed(void*, uint32_t);
uint32_t up_pageCount(void*, uint32_t);
uint32_t up_chunkCount(void*);
int      up_chunkIsAvailable(void*, uint32_t);
void     up_mask(void*, uint32_t, uint32_t*);
int64_t  up_poolAlloc(void*, uint64_t);
int      up_poolFree(void*, uint64_t, uint64_t);
}
using namespace dakt::swvk;
struct PageAlloc { uint32_t index, count; };
struct ByteAlloc { uint64_t address, size; };
static long mismatches = 0, checks = 0;
#define CHECK(a, b, what) do { checks++; if ((a) != (b)) { if (mismatches++ < 10) std::printf("MISMATCH %s: upstream=%lld port=%lld\n", what, (long long)(a), (long long)(b)); } } while (0)
int main() {
  for (uint32_t seed = 1; seed <= 40; seed++) {
    std::mt19937 rng(seed);
    auto rnd = [&](uint32_t n) { return uint32_t(rng() % n); };
    void* up = up_new();
    SwvkPageAllocator page; SwvkPoolAllocator pool(page);
    std::vector<PageAlloc> pages; std::vector<ByteAlloc> bytes, pooled;
    for (int step = 0; step < 20000; step++) {
      uint32_t op = rnd(100);
      uint32_t chunks = page.chunkCount();
      CHECK(up_chunkCount(up), chunks, "chunkCount");
      if (op < 4 || chunks == 0) {
        uint64_t size = (uint64_t(1 + rnd(4096))) * SwvkPageAllocator::kPageSize;
        CHECK(up_addChunk(up, size), page.addChunk(size), "addChunk");
      } else if (op < 30) {
        uint32_t count = 1 + rnd(rnd(8) ? 16 : 400), align = 1u << rnd(5);
        int32_t a = up_allocPages(up, count, align), b = page.allocPages(count, align);
        CHECK(a, b, "allocPages"); if (b >= 0) pages.push_back({uint32_t(b), count});
      } else if (op < 40) {
        uint64_t size = 1 + rng() % (64ull << 16), align = uint64_t(1) << (16 + rnd(4));
        int64_t a = up_alloc(up, size, align), b = page.alloc(size, align);
        CHECK(a, b, "alloc"); if (b >= 0) bytes.push_back({uint64_t(b), size});
      } else if (op < 62 && !pages.empty()) {
        size_t i = rnd(pages.size()); auto p = pages[i]; pages[i] = pages.back(); pages.pop_back();
        CHECK(up_freePages(up, p.index, p.count), int(page.freePages(p.index, p.count)), "freePages");
      } else if (op < 70 && !bytes.empty()) {
        size_t i = rnd(bytes.size()); auto p = bytes[i]; bytes[i] = bytes.back(); bytes.pop_back();
        CHECK(up_free(up, p.address, p.size), int(page.free(p.address, p.size)), "free");
      } else if (op < 85) {
        uint64_t size = 1 + rng() % SwvkPoolAllocator::kMaxSize;
        if (rnd(3)) size = 1 + rng() % 1024;
        int64_t a = up_poolAlloc(up, size), b = pool.alloc(size);
        CHECK(a, b, "pool.alloc"); if (b >= 0) pooled.push_back({uint64_t(b), size});
      } else if (op < 96 && !pooled.empty()) {
        size_t i = rnd(pooled.size()); auto p = pooled[i]; pooled[i] = pooled.back(); pooled.pop_back();
        CHECK(up_poolFree(up, p.address, p.size), int(pool.free(p.address, p.size)), "pool.free");
      } else if (op == 96) {
        uint32_t c = rnd(chunks); up_killChunk(up, c); page.killChunk(c);
      } else if (op == 97) {
        uint32_t c = rnd(chunks); up_reviveChunk(up, c); page.reviveChunk(c);
      } else if (op == 98) {
        CHECK(up_reviveChunks(up), page.reviveChunks(), "reviveChunks");
      } else {
        uint32_t c = rnd(chunks);
        if (page.pageCount(c) && !page.pagesUsed(c)) { up_removeChunk(up, c); page.removeChunk(c); }
      }
      if (step % 64 == 0) {
        for (uint32_t c = 0; c < page.chunkCount(); c++) {
          CHECK(up_pagesUsed(up, c), page.pagesUsed(c), "pagesUsed");
          CHECK(up_pageCount(up, c), page.pageCount(c), "pageCount");
          CHECK(up_chunkIsAvailable(up, c), int(page.chunkIsAvailable(c)), "chunkIsAvailable");
          std::vector<uint32_t> m1(129, 0xDEADBEEF), m2(129, 0xDEADBEEF);
          up_mask(up, c, m1.data()); page.getPageAllocationMask(c, m2);
          CHECK(m1 == m2, true, "getPageAllocationMask");
        }
      }
    }
  }
  std::printf("%ld checks, %ld mismatches\n", checks, mismatches);
  return mismatches != 0;
}
