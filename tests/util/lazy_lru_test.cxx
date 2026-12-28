/// @file lazy_lru_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks LruList against the DXVK lru_list ordering and Lazy under contention
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <atomic>
#include <cstdlib>
#include <vector>

#include <support/check.hxx>
#include <util/lazy.hxx>
#include <util/lru.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @returns The values from least to most recently used
auto order(const LruList<int>& list) -> dakt::vector<int> {
  return {list.leastRecentlyUsedIter(), list.leastRecentlyUsedEndIter()};
}

void checkLruList(test::Checker& checker) {
  LruList<int> list;
  checker.check(list.size() == 0U && order(list).empty(), "empty list");

  list.insert(1);
  list.insert(2);
  list.insert(3);
  checker.check(order(list) == dakt::vector<int>{1, 2, 3}, "insertion order");

  list.insert(1);
  checker.check(order(list) == dakt::vector<int>{2, 3, 1} && list.size() == 3U,
                "inserting again moves to the end");

  list.touch(2);
  checker.check(order(list) == dakt::vector<int>{3, 1, 2}, "touch moves to the end");

  list.touch(4);
  checker.check(order(list) == dakt::vector<int>{3, 1, 2}, "touching a missing value does nothing");

  list.remove(1);
  list.remove(4);
  checker.check(order(list) == dakt::vector<int>{3, 2}, "remove by value");

  const auto Next = list.remove(list.leastRecentlyUsedIter());
  checker.check(Next == list.leastRecentlyUsedIter() && order(list) == dakt::vector<int>{2},
                "remove by iterator returns the next value");

  // The removed values are gone from the lookup table as well
  list.insert(3);
  list.insert(1);
  checker.check(order(list) == dakt::vector<int>{2, 3, 1}, "removed values can be inserted again");
}

/// @brief Counts how often it is constructed
class Counted {
  public:
    Counted(dakt::atomic<int>& constructed, int value) noexcept
        : m_value(value) {
      ++constructed;
    }

    [[nodiscard]] auto value() const noexcept -> int { return m_value; }

  private:
    int m_value;
};

void checkLazy(test::Checker& checker) {
  constexpr usize                   kThreadCount = 8U;
  constexpr int                     kBase        = 100;

  dakt::atomic<int>                 constructed  = {0};
  dakt::atomic<int>                 mismatches   = {0};
  Lazy<Counted>                     lazy;

  dakt::array<Thread, kThreadCount> threads;
  int                               index = 0;

  for (auto& thread : threads) {
    thread  = Thread([&lazy, &constructed, &mismatches, value = kBase + index] -> void {
      // Every thread sees the same object, whichever one created it
      const Counted& first = lazy.get(constructed, value);

      if (&first != &lazy.get(constructed, value) || first.value() < kBase) {
        ++mismatches;
      }
    });

    index  += 1;
  }

  for (auto& thread : threads) {
    thread.join();
  }

  checker.check(constructed == 1, "the object is created exactly once");
  checker.check(mismatches == 0, "every caller gets the same object");
  checker.check(lazy.get(constructed, 0).value() >= kBase, "later arguments are ignored");
}

auto run() -> int {
  test::Checker checker;

  checkLruList(checker);
  checkLazy(checker);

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
