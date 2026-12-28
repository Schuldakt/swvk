#include "dxvk_cs.h"
#include "common.inc"
using namespace dxvk;
using Ctx = DxvkContext; using Ref = DxvkCsChunkRef; using Pool = DxvkCsChunkPool; using Thr = DxvkCsThread; using Block = DxvkCsDataBlock;
static Ref alloc(Pool& p) { return Ref(p.allocChunk(DxvkCsChunkFlag::SingleUse), &p); }
template<class C> static bool push(Ref& r, C& c) { return r->push(c); }
template<class M, class C> static Block* pushData(Ref& r, C& c, size_t n) { return r->pushCmd<M, C>(c, n); }
static void* more(Ref& r, Block* b, uint32_t n) { return r->pushData(b, n); }
static void* at(Block* b, uint32_t i) { return b->at(i); }
static size_t count(Block* b) { return b->count(); }
static uint64_t dispatch(Thr& t, Ref&& r) { return t.dispatchChunk(std::move(r)); }
static void inject(Thr& t, Ref&& r) { t.injectChunk(DxvkCsQueue::HighPriority, std::move(r), false); }
template<class S, class M, class N> static void spread(S& s, M* m, N n) { s.items(m, n); }
static Rc<DxvkDevice> makeDev() { return new DxvkDevice(); } static Rc<DxvkContext> makeCtx() { return new DxvkContext(); }
[[noreturn]] static void raise() { throw DxvkError("expected"); }
namespace dxvk { Logger Logger::s_instance("none.log"); }
#include "body.inc"
Result runUpstream(uint64_t cases) { return run(cases); }
