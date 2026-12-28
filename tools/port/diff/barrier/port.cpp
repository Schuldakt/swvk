#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <ostream>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <core/config>
#include <swtor-vk/cmdlist.hxx>
#define private public
#include <swtor-vk/barrier.hxx>
#undef private
#include <log/log.hxx>
#include <support/check.hxx>
#include "common.inc"
using namespace dakt::swvk;
#define N(x) Swvk##x
#define FMT SwvkFormatInfo
#define U48(x) dakt::swvk::bit::Uint48T(x)
#define ACCESS(x) SwvkAccess(x)
#define CMD(x) SwvkCmdBuffer(x)
#define VALID m_root_mask_valid
#define SUBTREE m_root_mask_subtree
#define HEADER m_header
#define RANGE m_range
#define OPVALUE(x) (x).op
static SwvkAccessOp OPS(uint32_t n, uint32_t v) { switch (n) { case 0: return SwvkAccessOp(); case 1: return SwvkAccessOp(SwvkAccessOpType::kOr); case 2: return SwvkAccessOp(SwvkAccessOpType::kAdd); default: return SwvkAccessOp(SwvkAccessOpType::kStoreUi, uint16_t(v)); } }
namespace dakt::swvk { Logger Logger::instance(dakt::string_view{}); }
#include "body.inc"
void case_up(uint64_t seed, Trace& out);
int main(int, char** argv) {
  test::Checker quiet; uint64_t cases = std::strtoull(argv[1], nullptr, 10), values = 0, bad = 0, badCases = 0; Trace a, b; Counts c;
  for (uint64_t n = 0; n < cases; n++) { a.clear(); b.clear(); case_up(n, a); runCase(n, b, c); values += a.size(); uint64_t here = a.size() != b.size();
    for (size_t i = 0; i < std::min(a.size(), b.size()); i++) here += a[i] != b[i];
    if (here && badCases++ < 5) { size_t i = 0; while (i < std::min(a.size(), b.size()) && a[i] == b[i]) i++; std::printf("case %llu: %zu / %zu values, first difference at %zu:", (unsigned long long)n, a.size(), b.size(), i);
      for (size_t k = i > 8 ? i - 8 : 0; k < std::min({ i + 4, a.size(), b.size() }); k++) std::printf(" %llx/%llx", (unsigned long long)a[k], (unsigned long long)b[k]); std::printf("\n"); } bad += here; }
  std::printf("%llu cases: %llu inserts, %llu finds (%llu hits), %llu clears, %llu tree nodes; %llu memory and %llu image barriers, %llu flushes\n", (unsigned long long)cases, (unsigned long long)c.inserts, (unsigned long long)c.finds, (unsigned long long)c.hits, (unsigned long long)c.clears, (unsigned long long)c.nodes, (unsigned long long)c.memory, (unsigned long long)c.images, (unsigned long long)c.batches);
  std::printf("%llu checks, %llu mismatches\n", (unsigned long long)values, (unsigned long long)bad); return bad != 0;
}
