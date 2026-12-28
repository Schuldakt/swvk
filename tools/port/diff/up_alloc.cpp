// Thin wrapper around the unmodified upstream allocator, compiled with upstream's include paths
#include <cstdint>
#include "dxvk/dxvk_allocator.h"
using namespace dxvk;
struct Up { DxvkPageAllocator page; DxvkPoolAllocator pool{page}; };
extern "C" {
void*    up_new() { return new Up(); }
int32_t  up_allocPages(void* p, uint32_t c, uint32_t a) { return static_cast<Up*>(p)->page.allocPages(c, a); }
int64_t  up_alloc(void* p, uint64_t s, uint64_t a) { return static_cast<Up*>(p)->page.alloc(s, a); }
int      up_freePages(void* p, uint32_t i, uint32_t c) { return static_cast<Up*>(p)->page.freePages(i, c); }
int      up_free(void* p, uint64_t a, uint64_t s) { return static_cast<Up*>(p)->page.free(a, s); }
uint32_t up_addChunk(void* p, uint64_t s) { return static_cast<Up*>(p)->page.addChunk(s); }
void     up_removeChunk(void* p, uint32_t i) { static_cast<Up*>(p)->page.removeChunk(i); }
void     up_killChunk(void* p, uint32_t i) { static_cast<Up*>(p)->page.killChunk(i); }
void     up_reviveChunk(void* p, uint32_t i) { static_cast<Up*>(p)->page.reviveChunk(i); }
uint32_t up_reviveChunks(void* p) { return static_cast<Up*>(p)->page.reviveChunks(); }
uint32_t up_pagesUsed(void* p, uint32_t i) { return static_cast<Up*>(p)->page.pagesUsed(i); }
uint32_t up_pageCount(void* p, uint32_t i) { return static_cast<Up*>(p)->page.pageCount(i); }
uint32_t up_chunkCount(void* p) { return static_cast<Up*>(p)->page.chunkCount(); }
int      up_chunkIsAvailable(void* p, uint32_t i) { return static_cast<Up*>(p)->page.chunkIsAvailable(i); }
void     up_mask(void* p, uint32_t i, uint32_t* m) { static_cast<Up*>(p)->page.getPageAllocationMask(i, m); }
int64_t  up_poolAlloc(void* p, uint64_t s) { return static_cast<Up*>(p)->pool.alloc(s); }
int      up_poolFree(void* p, uint64_t a, uint64_t s) { return static_cast<Up*>(p)->pool.free(a, s); }
}
