#include <swtor-vk/context.hxx>
#include <swtor-vk/cs.hxx>
#include <log/log.hxx>
#include <util/error.hxx>
#include <crtdbg.h>
#include <malloc.h>
#include "common.inc"
using namespace dakt::swvk;
using Ctx = SwvkContext; using Ref = SwvkCsChunkRef; using Pool = SwvkCsChunkPool; using Thr = SwvkCsThread; using Block = SwvkCsDataBlock;
static Ref alloc(Pool& p) { return p.allocChunk(); }
template<class C> static bool push(Ref& r, C& c) { return r->push(c); }
template<class M, class C> static Block* pushData(Ref& r, C& c, size_t n) { return r->pushCmd<M>(c, n); }
static void* more(Ref& r, Block* b, uint32_t n) { return r->pushData(*b, n); }
static void* at(Block* b, uint32_t i) { return b->at(i); }
static size_t count(Block* b) { return b->count(); }
static uint64_t dispatch(Thr& t, Ref&& r) { return t.dispatchChunk(std::move(r)); }
static void inject(Thr& t, Ref&& r) { t.injectChunk(std::move(r)); }
template<class S, class M> static void spread(S& s, std::span<M> m) { s.items(m.data(), m.size()); }
static Rc<SwvkDevice> makeDev() { return makeRc<SwvkDevice>(); } static Rc<SwvkContext> makeCtx() { return makeRc<SwvkContext>(); }
[[noreturn]] static void raise() { throw SwvkError("expected"); }
namespace dakt::swvk { Logger Logger::instance(std::string_view{}); }
#include "body.inc"

// Allocations of both halves
static std::atomic<int64_t> g_live{0};
int64_t liveAllocations() { return g_live; }
static void* take(size_t n, size_t a) { void* p = _aligned_malloc(n ? n : 1, a); if (!p) throw std::bad_alloc(); g_live++; return p; }
static void give(void* p) { if (p) { g_live--; _aligned_free(p); } }
#if !__has_feature(address_sanitizer)
void* operator new(size_t n) { return take(n, 16); } void* operator new(size_t n, std::align_val_t a) { return take(n, size_t(a)); }
void operator delete(void* p) noexcept { give(p); } void operator delete(void* p, size_t) noexcept { give(p); }
void operator delete(void* p, std::align_val_t) noexcept { give(p); } void operator delete(void* p, size_t, std::align_val_t) noexcept { give(p); }
#endif

Result runUpstream(uint64_t cases);
static size_t g_values = 0, g_bad = 0;
static size_t compare(const char* name, const Trace& a, const Trace& b, bool expected) {
  size_t bad = a.size() != b.size(); if (bad) printf("%s: %zu and %zu values\n", name, a.size(), b.size());
  for (size_t i = 0; i < a.size() && i < b.size(); i++) if (a[i] != b[i] && bad++ < 5 && !expected) printf("%s at %zu: %llx %llx\n", name, i, a[i], b[i]);
  printf("%-8s %12zu values, %zu differ%s\n", name, a.size(), bad, expected ? " (expected)" : ""); if (!expected) { g_values += a.size(); g_bad += bad; } return bad; }
int main(int argc, char** argv) {
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT); setvbuf(stdout, nullptr, _IONBF, 0);
  const uint64_t cases = argc > 1 ? strtoull(argv[1], nullptr, 10) : 1000;
  const Result a = runUpstream(cases), b = run(cases);
  compare("chunk", a.chunk, b.chunk, false); compare("odd", a.odd, b.odd, false); compare("turns", a.turns, b.turns, false); compare("race", a.race, b.race, false); compare("fail", a.fail, b.fail, false); compare("stop", a.stop, b.stop, false);
  compare("oddFits", a.oddFits, b.oddFits, true); compare("late", a.late, b.late, true);
  printf("cases that leaked memory: upstream %zu, port %zu\n", a.leaked, b.leaked); g_bad += b.leaked;
  printf("20 million commands: upstream %.2f s, port %.2f s\n", a.seconds, b.seconds);
  printf("%zu checks, %zu mismatches\n", g_values, g_bad); return g_bad != 0; }
