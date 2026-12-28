// Runs random buffers and locks on both sides and compares the logs, line by line.
#include "shared.h"
#include <crtdbg.h>
#include <cstring>
#include <map>
#include <random>
#include <sstream>

static unsigned long long checks, bad; static std::map<std::string, unsigned long long> seen;
static bool compare(const char* what) {
  std::istringstream a(upstream().log), b(port().log); std::string x, y; bool ok = true;
  for (;;) { bool m = bool(std::getline(a, x)), n = bool(std::getline(b, y)); if (!m && !n) break; checks++;
    seen[x.substr(0, x.find(' '))]++; if (m != n || x != y) { ok = false; if (bad++ < 10) printf("%s\n  upstream: %s\n  port:     %s\n", what, m ? x.c_str() : "-", n ? y.c_str() : "-"); } x.clear(); y.clear(); }
  upstream().log.clear(); port().log.clear(); return ok; }

int main(int argc, char** argv) {
  for (int t : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) { _CrtSetReportMode(t, _CRTDBG_MODE_FILE); _CrtSetReportFile(t, _CRTDBG_FILE_STDERR); }
  int sessions = argc > 1 ? atoi(argv[1]) : 20000; std::mt19937_64 g(argc > 2 ? atoi(argv[2]) : 1); auto r = [&](uint32_t n) { return uint32_t(g() % n); };
  Side* sides[] = { &upstream(), &port() };
  const uint32_t pools[] = { 0, 1, 2, 3, 6 };
  for (uint32_t size : {0u, 1u, 64u}) for (uint32_t pool : pools) for (uint32_t bits = 0; bits < (1u << 16); bits++) for (bool ext : {false, true}) for (uint32_t f : {100u, 101u, 0u}) {
    BDesc b = { false, size, bits, f, pool, 0, ext }; checks++; if (sides[0]->validate(b) != sides[1]->validate(b) && bad++ < 10) printf("validation %x\n", bits); }
  printf("validation: %llu checks, %llu mismatches\n", checks, bad);
  const DWORD flags[] = { D3DLOCK_DISCARD, D3DLOCK_NOOVERWRITE, D3DLOCK_READONLY, D3DLOCK_DONOTWAIT, D3DLOCK_NO_DIRTY_UPDATE, D3DLOCK_NOSYSLOCK };
  for (int n = 0; n < sessions; n++) {
    Opts o = { r(8) != 0, r(8) != 0, r(8) == 0, r(4) == 0, r(8) == 0, r(2) == 0 }; bool large = r(100) == 0; // enough to run out of staging memory
    for (Side* s : sides) s->begin(o);
    std::vector<BDesc> d; std::vector<bool> alive;
    for (int k = 0; k < 200; k++) {
      uint32_t op = r(100); int i = d.empty() ? -1 : int(r(uint32_t(d.size()))); if (i < 0 || !alive[i]) op = 0;
      if (op < 5) { if (d.size() >= 12) continue; BDesc b = { r(3) == 0, large ? (3u + r(8)) << 20 : 1 + r(2000), (r(2) ? D3DUSAGE_DYNAMIC : 0u) | (r(2) ? D3DUSAGE_WRITEONLY : 0u), r(2) ? 100u : 101u, r(2) ? 0u : pools[r(5)], r(1000), r(2) != 0 };
        if (sides[0]->validate(b) < 0) continue; d.push_back(b); alive.push_back(true); for (Side* s : sides) { s->create(b); } i = int(d.size()) - 1; }
      else if (op < 55) { UINT z = d[i].size; UINT off = r(4) ? r(z) : 0, len = r(3) ? 1 + r(z) : r(4) ? 0 : 0xFFFFFFFFu; if (!len && !r(4)) off = r(2 * z);
        DWORD f = 0; if (r(5) < 4) f = flags[r(6)] | (r(2) ? flags[r(6)] : 0) | (r(4) ? 0 : flags[r(6)]);
        bool no = !r(50); uint32_t seed = uint32_t(g()); for (Side* s : sides) s->lock(i, off, len, f, no, seed); }
      else if (op < 80) for (Side* s : sides) s->unlock(i);
      else if (op < 83) for (Side* s : sides) s->preLoad(i);
      else if (op < 86) { int slot = int(r(16)); if (d[i].index || !r(4)) i = -1; for (Side* s : sides) s->bind(slot, i); if (i < 0) i = 0; }
      else if (op < 88) for (Side* s : sides) s->complete();
      else if (op < 90) { int l = r(3) ? 0 : 1 + int(r(2)); for (Side* s : sides) s->setLost(l); }
      else if (op < 92) for (Side* s : sides) s->setReadback(i);
      else if (op < 98) { bool w = r(2), on = r(2); for (Side* s : sides) s->use(i, w, on); }
      else if (op < 99) { alive[i] = false; for (Side* s : sides) { s->sync(); s->destroy(i); } }
      if (i >= 0 && alive[i]) for (Side* s : sides) s->state(i);
      // At least so often that no chunk is full: commands have other sizes in the port
      if (r(3) || k % 50 == 49) for (Side* s : sides) s->sync();
      if (!compare("operation") && bad > 10) break;
    }
    for (Side* s : sides) s->end();
    compare("end");
  }
  for (auto& s : seen) printf("  %s: %llu\n", s.first.c_str(), s.second);
  printf("%llu checks, %llu mismatches\n", checks, bad); return bad != 0;
}
