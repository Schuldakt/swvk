// The types are in an anonymous namespace, so that the linker does not merge those of both halves.
namespace {
struct Log { Trace events; std::atomic<uint64_t> ran{0}, destroyed{0}; bool record = true, strict = true;
  void exec(uint64_t id) { ran++; if (record) events.push_back(id * 2); }
  void kill(uint64_t id) { destroyed++; if (record && strict) events.push_back(id * 2 + 1); } };

template<size_t W> struct Cmd { Log* log; uint64_t id; std::array<uint64_t, W> pad{};
  Cmd(Log* l, uint64_t i) : log(l), id(i) { pad.fill(i); }
  Cmd(Cmd&& o) noexcept : log(std::exchange(o.log, nullptr)), id(o.id), pad(o.pad) {}
  ~Cmd() { if (log) log->kill(id); }
  void operator()(Ctx*) { uint64_t ok = 1; for (auto p : pad) ok &= p == id; log->exec(ok ? id : ~0ull / 2); } };

template<size_t W> struct Item { Log* log; uint64_t id; std::array<uint64_t, W> pad{};
  Item(Log* l, uint64_t i) : log(l), id(i) { pad.fill(i); } ~Item() { log->kill(id); } };
struct Odd { std::array<uint32_t, 5> w; };
inline void visit(Log&, Odd& o) { (void)o; }
template<size_t W> void visit(Log& l, Item<W>& i) { l.exec(i.id); }

template<class M> struct DataCmd { Log* log; uint64_t id;
  DataCmd(Log* l, uint64_t i) : log(l), id(i) {}
  DataCmd(DataCmd&& o) noexcept : log(std::exchange(o.log, nullptr)), id(o.id) {}
  ~DataCmd() { if (log && log->strict) log->kill(id); }
  void items(M* m, size_t n) { if (log->strict) { log->exec(id); log->exec(n); } for (size_t i = 0; i < n; i++) {
    if constexpr (std::is_same_v<M, Odd>) log->exec(m[i].w[0] + m[i].w[4]); else visit(*log, m[i]); } }
  template<class... A> void operator()(Ctx*, A... a) { spread(*this, a...); } };

struct Recorder { Pool& pool; Log& log; Rng& r; Trace& fits; uint64_t& id; std::vector<Ref> chunks;
  void next() { chunks.push_back(alloc(pool)); }
  template<class C> void put(C&& c) { while (chunks.empty() || !note(push(chunks.back(), c))) next(); }
  bool note(bool b) { if (log.strict) fits.push_back(b); return b; }
  template<class M> static void make(void* p, Log* l, uint64_t i) { if constexpr (std::is_same_v<M, Odd>) { new (p) Odd{{uint32_t(i), 0, 0, 0, 7}}; } else new (p) M(l, i); }
  // As the frontend: if the last block cannot grow, the structures go into a new command
  template<class M> void data() {
    Rng q{uint64_t(r()) | 1}; Block* b = block<M>(q(20) ? 1 + q(5) : 1 + q(300));
    for (uint32_t k = q(12); k; k--) { uint32_t m = 1 + q(3); void* p = more(chunks.back(), b, m); if (!note(p != nullptr)) { b = block<M>(m); continue; }
      if (p != at(b, count(b) - m)) log.exec(~0ull / 2); for (uint32_t i = 0; i < m; i++) make<M>(at(b, count(b) - m + i), &log, id++); if (log.strict) fits.push_back(count(b)); }
  }
  template<class M> Block* block(uint32_t n) {
    DataCmd<M> c(&log, log.strict ? id++ : 0); Block* b; if (chunks.empty()) next();
    while (!(b = pushData<M>(chunks.back(), c, n), note(b != nullptr))) next();
    for (uint32_t i = 0; i < n; i++) make<M>(at(b, i), &log, id++);
    if (log.strict) fits.push_back(count(b)); return b;
  }
  void any(bool odd) { switch (r(odd ? 12 : 10)) {
    case 0: case 1: put(Cmd<0>(&log, id++)); break; case 2: put(Cmd<1>(&log, id++)); break; case 3: put(Cmd<2>(&log, id++)); break;
    case 4: put(Cmd<7>(&log, id++)); break; case 5: put(Cmd<40>(&log, id++)); break; case 6: r(20) ? put(Cmd<5>(&log, id++)) : put(Cmd<1000>(&log, id++)); break;
    case 7: data<Item<0>>(); break; case 8: data<Item<1>>(); break; case 9: r(200) ? put(Cmd<3>(&log, id++)) : put(Cmd<2044>(&log, id++)); break;
    default: data<Odd>(); } }
};

void chunkCase(uint64_t seed, bool odd, Trace& out, Trace& fits) {
  Rng r{seed}; Log log; log.strict = !odd; uint64_t id = 1; { Pool pool; Recorder rec{pool, log, r, fits, id};
    for (int round = 0; round < 4; round++) { for (uint32_t n = r(400); n; n--) rec.any(odd);
      if (odd) fits.push_back(rec.chunks.size());
      for (auto& c : rec.chunks) { bool e = c->empty(); if (!odd) fits.push_back(e); if (odd || r(4)) c->executeAll(nullptr); else if (r(2)) c->reset(); if (!odd) fits.push_back(c->empty()); }
      rec.chunks.clear(); } }
  out.insert(out.end(), log.events.begin(), log.events.end()); out.push_back(log.ran); out.push_back(log.destroyed); out.push_back(id);
}

struct Gate { std::mutex m; std::condition_variable c; bool in = false, open = false;
  void enter() { std::unique_lock l(m); in = true; c.notify_all(); c.wait(l, [this] { return open; }); }
  void waitIn() { std::unique_lock l(m); c.wait(l, [this] { return in; }); }
  void release() { std::unique_lock l(m); open = true; c.notify_all(); } };
struct GateCmd { Gate* g; void operator()(Ctx*) { g->enter(); } };
struct SelfInject { Pool* p; std::atomic<Thr*>* t; Log* log; uint64_t id; void operator()(Ctx*) { log->exec(id); for (int i = 1; i < 3; i++) { Ref c = alloc(*p); Cmd<1> k(log, id + i); push(c, k); inject(**t, std::move(c)); } } };
struct ThrowCmd { Log* log; uint64_t id; std::atomic<bool>* thrown; ThrowCmd(Log* l, uint64_t i, std::atomic<bool>* t) : log(l), id(i), thrown(t) {} ThrowCmd(ThrowCmd&& o) noexcept : log(std::exchange(o.log, nullptr)), id(o.id), thrown(o.thrown) {}
  ~ThrowCmd() { if (log) log->kill(id); } void operator()(Ctx*) { log->exec(id); *thrown = true; raise(); } };

// Threads take turns in a random order while the worker is held, so the order of execution is fixed
void turnsCase(uint64_t seed, Trace& out) {
  Rng r{seed}; Log log; auto dev = makeDev(); auto ctx = makeCtx(); std::atomic<uint64_t> id{1}; { Pool pool; std::atomic<Thr*> ref{nullptr}; Thr thread(dev, ctx); ref = &thread;
    for (int round = 0; round < 3; round++) {
      Gate gate; { Ref c = alloc(pool); GateCmd g{&gate}; push(c, g); out.push_back(dispatch(thread, std::move(c))); gate.waitIn(); }
      const uint32_t N = 1 + r(150), T = 2 + r(3); std::vector<uint32_t> owner(N); std::vector<uint64_t> seeds(N), seqs(N); for (uint32_t i = 0; i < N; i++) { owner[i] = r(T); seeds[i] = uint64_t(r()) << 32 | r() | 1; }
      std::atomic<uint32_t> turn{0}; std::vector<std::thread> ts;
      for (uint32_t t = 0; t < T; t++) ts.emplace_back([&, t] { for (uint32_t i = 0; i < N; i++) if (owner[i] == t) { while (turn != i) std::this_thread::yield();
        Rng q{seeds[i]}; Ref c = alloc(pool); for (uint32_t k = q(6); k; k--) { Cmd<2> x(&log, id++); push(c, x); } uint32_t kind = q(5);
        if (kind == 0) { inject(thread, std::move(c)); } else { if (kind == 1) { SelfInject s{&pool, &ref, &log, id.fetch_add(3)}; push(c, s); } seqs[i] = dispatch(thread, std::move(c)); } turn = i + 1; } });
      for (auto& t : ts) t.join(); gate.release();
      const uint64_t want = r(3) ? ~0ull : seqs[r(N)]; thread.synchronize(want); if (want == ~0ull) out.push_back(thread.lastSequenceNumber()); else out.push_back(thread.lastSequenceNumber() >= want);
      thread.synchronize(~0ull); out.insert(out.end(), seqs.begin(), seqs.end());
    }
    for (int i = 0; i < 2; i++) { uint64_t s = dispatch(thread, alloc(pool)); thread.synchronize(s); out.push_back(s); } }
  out.insert(out.end(), log.events.begin(), log.events.end()); out.insert(out.end(), {log.ran, log.destroyed, ctx->chunks});
}

// Threads run freely: the execution order has to match the sequence numbers
struct Mark { std::vector<uint32_t>* order; uint32_t id; Log* log; Mark(std::vector<uint32_t>* o, uint32_t i, Log* l) : order(o), id(i), log(l) {} Mark(Mark&& o) noexcept : order(o.order), id(o.id), log(std::exchange(o.log, nullptr)) {}
  ~Mark() { if (log) log->kill(id); } void operator()(Ctx*) { log->exec(id); if (order) order->push_back(id); } };
void raceCase(uint64_t seed, Trace& out) {
  Rng r{seed}; Log log; log.record = false; auto dev = makeDev(); auto ctx = makeCtx(); const uint32_t P = 1 + r(4), I = r(3), N = 50 + r(300); std::vector<uint32_t> order; order.reserve(P * N); std::vector<uint64_t> seqs(P * N); std::atomic<uint64_t> bad{0};
  { Pool pool; Thr thread(dev, ctx); std::vector<std::thread> ts;
    for (uint32_t p = 0; p < P; p++) ts.emplace_back([&, p, s = uint64_t(r()) | 1] { Rng q{s}; uint64_t last = 0; for (uint32_t i = 0; i < N; i++) { Ref c = alloc(pool); Mark m(&order, p * N + i, &log); push(c, m); for (uint32_t k = q(4); k; k--) { Cmd<4> x(&log, 1); push(c, x); }
      uint64_t s = seqs[p * N + i] = dispatch(thread, std::move(c)); bad += s <= last; last = s; bad += thread.lastSequenceNumber() + 256 < s; if (!q(8)) { uint64_t w = q(3) ? s : s / 2; thread.synchronize(w); bad += thread.lastSequenceNumber() < w; } } });
    for (uint32_t p = 0; p < I; p++) ts.emplace_back([&] { for (uint32_t i = 0; i < N; i++) { Ref c = alloc(pool); Mark m(nullptr, 1, &log); push(c, m); inject(thread, std::move(c)); } });
    for (auto& t : ts) t.join(); { Ref c = alloc(pool); dispatch(thread, std::move(c)); } thread.synchronize(~0ull); out.push_back(thread.lastSequenceNumber()); }
  for (uint32_t i = 0; i < order.size(); i++) bad += seqs[order[i]] != i + 1; out.insert(out.end(), {P, I, N, order.size(), bad, log.ran, log.destroyed, ctx->chunks});
}

void failCase(uint64_t seed, bool late, Trace& out) {
  Rng r{seed}; Log log; log.record = false; auto dev = makeDev(); auto ctx = makeCtx(); std::atomic<bool> thrown{false}; { Pool pool; Thr thread(dev, ctx); Gate gate; { Ref c = alloc(pool); GateCmd g{&gate}; push(c, g); dispatch(thread, std::move(c)); gate.waitIn(); }
    uint64_t good = 1; for (uint32_t i = r(5); i; i--) { Ref c = alloc(pool); Cmd<2> x(&log, 1); push(c, x); good = dispatch(thread, std::move(c)); }
    { Ref c = alloc(pool); for (uint32_t k = late ? 1 + r(5) : 0; k; k--) { Cmd<1> x(&log, 1); push(c, x); } ThrowCmd t(&log, 1, &thrown); push(c, t); for (uint32_t k = r(5); k; k--) { Cmd<1> x(&log, 1); push(c, x); } dispatch(thread, std::move(c)); }
    for (uint32_t i = r(9); i; i--) { Ref c = alloc(pool); Cmd<2> x(&log, 1); push(c, x); out.push_back(dispatch(thread, std::move(c))); }
    gate.release(); thread.synchronize(good); while (!thrown) std::this_thread::yield(); }
  out.insert(out.end(), {log.ran, log.destroyed, ctx->chunks});
}
void stopCase(uint64_t seed, Trace& out) {
  Rng r{seed}; Log log; log.record = false; auto dev = makeDev(); auto ctx = makeCtx(); const uint32_t N = r(200); { Pool pool; Gate gate; std::thread opener; { Thr thread(dev, ctx); { Ref c = alloc(pool); GateCmd g{&gate}; push(c, g); dispatch(thread, std::move(c)); gate.waitIn(); }
    for (uint32_t i = 0; i < N; i++) { Ref c = alloc(pool); Cmd<2> x(&log, 1); push(c, x); if (r(3)) dispatch(thread, std::move(c)); else inject(thread, std::move(c)); } opener = std::thread([&] { gate.release(); }); } opener.join(); }
  out.insert(out.end(), {uint64_t(log.ran == 0 || log.ran == N), log.destroyed});
}

double speed() { Pool pool; auto dev = makeDev(); auto ctx = makeCtx(); std::atomic<uint64_t> sum{0}; uint64_t local = 0; auto t0 = std::chrono::steady_clock::now(); { Thr thread(dev, ctx); Ref c = alloc(pool);
    for (uint64_t i = 0; i < 20'000'000; i++) { auto f = [&local, i, a = i, b = i](Ctx*) { local += i ^ a ^ b; }; if (!push(c, f)) { dispatch(thread, std::move(c)); c = alloc(pool); push(c, f); } } dispatch(thread, std::move(c)); thread.synchronize(~0ull); }
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }

Result run(uint64_t cases) {
  Result t; for (Trace* x : {&t.chunk, &t.odd, &t.oddFits, &t.turns, &t.race, &t.fail, &t.stop, &t.late}) x->push_back(0);
  Rng r{0x9E3779B97F4A7C15ull}; auto leak = [&](Trace& x, auto&& f) { int64_t before = liveAllocations(); f(); t.leaked += liveAllocations() != before; };
  { Trace w(1); failCase(3, false, w); }  // whatever is allocated once
  for (uint64_t i = 0; i < cases; i++) { const uint64_t s = uint64_t(r()) << 32 | r() | 1;
    leak(t.chunk, [&] { chunkCase(s, false, t.chunk, t.chunk); }); leak(t.odd, [&] { chunkCase(s, true, t.odd, t.oddFits); }); leak(t.turns, [&] { turnsCase(s, t.turns); }); leak(t.race, [&] { raceCase(s, t.race); });
    leak(t.fail, [&] { failCase(s, false, t.fail); }); leak(t.stop, [&] { stopCase(s, t.stop); }); leak(t.late, [&] { failCase(s, true, t.late); }); }
  t.seconds = speed(); return t;
}
}
