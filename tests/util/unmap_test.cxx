/// @file unmap_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks MemoryFileRegion ownership
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <cstring>
#include <utility>

#include <support/check.hxx>
#include <util/unmap.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

auto run() -> int {
  constexpr usize  kSize = 4'096U;
  constexpr int    kFill = 0x5A;

  test::Checker    checker;
  MemoryFilePool   pool;

  MemoryFileRegion empty;
  checker.check(!empty && empty.map() == nullptr, "default region holds no memory");

  MemoryFileRegion region(pool, kSize);
  void*            pData = region.map();
  checker.check(static_cast<bool>(region) && pData != nullptr && MemoryFileRegion::isMapped(),
                "allocated region is mapped");

  dakt::memset(pData, kFill, kSize);
  region.unmap();
  checker.check(region.map() == pData, "the memory stays where it is across unmap");

  MemoryFileRegion moved = dakt::move(region);
  checker.check(moved.map() == pData, "move transfers the memory");

  empty = dakt::move(moved);
  checker.check(empty.map() == pData && static_cast<bool>(empty), "move assignment");

  const MemoryFileStats Stats = MemoryFilePool::getStats();
  checker.check(Stats.memoryAllocated == 0U && Stats.memoryUsed == 0U && Stats.memoryMapped == 0U,
                "the pool reports no usage");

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
