/// @file library_queue_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the order in which libraries of shaders are compiled that nothing has asked for
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string_view>
#include <vector>

#include <log/log.hxx>
#include <support/check.hxx>
#include <swtor-vk/library_queue.hxx>
#include <swtor-vk/shader.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// @brief Libraries that are never compiled, numbered from 0
class Libraries {

  public:
    explicit Libraries(usize count) {
      while (m_libraries.size() < count) {
        m_libraries.push_back(dakt::make_unique<SwvkShaderPipelineLibrary>(
          nullptr, nullptr, nullptr, SwvkShaderPipelineLibraryKey()));
      }
    }

    [[nodiscard]] auto get(usize index) const -> SwvkShaderPipelineLibrary* {
      return m_libraries[index].get();
    }

    /// @returns Numbers of all libraries in the queue, in the order in which they are taken
    [[nodiscard]] auto drain(SwvkLibraryQueue& queue) const -> dakt::vector<usize> {
      dakt::vector<usize> result;

      while (const SwvkShaderPipelineLibrary* pLibrary = queue.take()) {
        const auto Entry = dakt::ranges::find(
          m_libraries, pLibrary, &dakt::unique_ptr<SwvkShaderPipelineLibrary>::get);
        result.push_back(static_cast<usize>(Entry - m_libraries.begin()));
      }

      return result;
    }

    /// @brief Adds the first libraries in order
    void addTo(SwvkLibraryQueue& queue, usize count, dakt::initializer_list<usize> used) const {
      for (usize i = 0U; i < count; i++) {
        static_cast<void>(queue.add(get(i), dakt::ranges::find(used, i) != used.end()));
      }
    }

  private:
    dakt::vector<dakt::unique_ptr<SwvkShaderPipelineLibrary>> m_libraries;
};

using Order            = dakt::vector<usize>;

/// Number of libraries in a queue
constexpr usize kCount = 8U;
/// Those in the middle, which some tests need a name for
constexpr usize kFifth = 5U;
constexpr usize kSixth = 6U;
constexpr usize kLast  = kCount - 1U;

void            checkOrder(test::Checker& checker) {
  const Libraries  Items(kCount);

  SwvkLibraryQueue queue;
  checker.check(queue.empty() && queue.take() == nullptr && !queue.isNextUsed(), "empty queue");

  Items.addTo(queue, kCount, {});
  checker.check(
    !queue.isNextUsed() && Items.drain(queue) == Order{0U, 1U, 2U, 3U, 4U, kFifth, kSixth, kLast},
    "order of creation if nothing is known");

  SwvkLibraryQueue known;
  Items.addTo(known, kCount, {2U, kSixth});
  checker.check(known.isNextUsed(), "a used shader comes first");
  checker.check(Items.drain(known) == Order{2U, kSixth, 1U, 3U, kFifth, kLast, 0U, 4U},
                "used shaders, then their neighbors on both sides, then the rest");
  checker.check(known.empty(), "everything was taken");
}

void checkChanges(test::Checker& checker) {
  const Libraries  Items(kCount);

  SwvkLibraryQueue queue;
  Items.addTo(queue, kCount, {0U});

  checker.check(!queue.add(Items.get(3U), true), "a library is only added once");
  checker.check(queue.remove(Items.get(0U)) && !queue.remove(Items.get(0U)),
                "a library can be removed once");
  checker.check(!queue.isNextUsed(), "the used shader is gone");

  // The library itself is not queued anymore, but its neighbors are
  checker.check(queue.remove(Items.get(kFifth)), "somebody asks for a library");
  queue.markUsed(Items.get(kFifth));
  checker.check(Items.drain(queue) == Order{1U, 4U, kSixth, 2U, 3U, kLast},
                "neighbors of a shader that is drawn with move forward");

  const Libraries Others(1U);
  queue.markUsed(Others.get(0U));
  checker.check(!queue.remove(Others.get(0U)) && queue.empty(), "unknown libraries are ignored");

  SwvkLibraryQueue cleared;
  Items.addTo(cleared, kLast, {0U});
  cleared.clear();
  checker.check(cleared.empty() && !cleared.add(Items.get(0U), true), "cleared, but not forgotten");
  checker.check(cleared.add(Items.get(kLast), false) && cleared.take() == Items.get(kLast),
                "new libraries can be added after that");
}

/// @returns Whether the queue is in the order of the distance to the closest used shader, and of
///          the creation where that is equal
auto isOrdered(const Order& order, uint32t used) -> bool {
  const auto GetDistance = [used](usize index) -> usize {
    usize result = dakt::numeric_limits<usize>::max();

    for (const uint32t Used : bit::BitMask(used)) {
      result = dakt::min(result, Used < index ? index - Used : Used - index);
    }

    return result;
  };

  bool ordered = order.size() == kCount;

  for (usize i = 1U; ordered && i < order.size(); i++) {
    const usize Before = GetDistance(order[i - 1U]);
    const usize After  = GetDistance(order[i]);
    ordered            = Before < After || (Before == After && order[i - 1U] < order[i]);
  }

  return ordered;
}

/// Every set of known shaders, and every shader that is drawn with after that
void checkAll(test::Checker& checker) {
  const Libraries Items(kCount);
  bool            ordered = true;

  for (uint32t used = 0U; used < (1U << kCount); used++) {
    for (usize drawn = 0U; drawn < kCount; drawn++) {
      SwvkLibraryQueue queue;

      for (usize i = 0U; i < kCount; i++) {
        static_cast<void>(queue.add(Items.get(i), ((used >> i) & 1U) != 0U));
      }

      queue.markUsed(Items.get(drawn));
      ordered = ordered && isOrdered(Items.drain(queue), used | (1U << drawn));
    }
  }

  checker.check(ordered, "the order is the distance to the closest used shader");
}

auto run() -> int {
  test::Checker checker;

  checkOrder(checker);
  checkChanges(checker);
  checkAll(checker);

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
