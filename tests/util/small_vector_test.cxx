/// @file small_vector_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks SmallVector against the behavior of the DXVK small_vector
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include <support/check.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr usize kEmbedded = 4U;
constexpr int   kMany     = 100;

/// @brief Element that counts how many instances are alive
class Tracked {
  public:
    explicit Tracked(int& alive, int value = 0) noexcept
        : m_alive(&alive)
        , m_value(value) {
      ++*m_alive;
    }

    Tracked(const Tracked& other) noexcept
        : m_alive(other.m_alive)
        , m_value(other.m_value) {
      ++*m_alive;
    }

    Tracked(Tracked&& other) noexcept
        : m_alive(other.m_alive)
        , m_value(dakt::exchange(other.m_value, -1)) {
      ++*m_alive;
    }

    auto operator=(const Tracked& other) noexcept -> Tracked& = default;

    auto operator=(Tracked&& other) noexcept -> Tracked& {
      m_value = dakt::exchange(other.m_value, -1);
      return *this;
    }

    ~Tracked() { --*m_alive; }

    [[nodiscard]] auto value() const noexcept -> int { return m_value; }

  private:
    int* m_alive;
    int  m_value;
};

using Small = SmallVector<Tracked, kEmbedded>;

/// @returns The element values, for comparing against a plain list
template <usize N> auto values(const SmallVector<Tracked, N>& vector) -> dakt::vector<int> {
  dakt::vector<int> result;
  dakt::ranges::transform(vector, dakt::back_inserter(result), &Tracked::value);
  return result;
}

void checkStorage(test::Checker& checker) {
  int alive = 0;

  {
    Small vector;
    checker.check(vector.empty() && vector.capacity() == kEmbedded && vector.isEmbedded(),
                  "new vector uses the embedded storage");
    checker.check(Small::kEmbeddedCapacity == kEmbedded, "kEmbeddedCapacity");

    for (int i = 0; dakt::cmp_less(i, kEmbedded); i++) {
      vector.emplace_back(alive, i);
    }

    const Tracked* pEmbedded = vector.data();
    checker.check(vector.isEmbedded() && dakt::cmp_equal(alive, kEmbedded),
                  "embedded capacity needs no allocation");

    vector.emplace_back(alive, static_cast<int>(kEmbedded));
    checker.check(
      !vector.isEmbedded() && vector.data() != pEmbedded && vector.capacity() > kEmbedded,
      "growing past the embedded capacity moves to the heap");
    checker.check(values(vector) == dakt::vector<int>{0, 1, 2, 3, 4}, "elements survive the move");

    for (int i = static_cast<int>(vector.size()); i < kMany; i++) {
      vector.push_back(Tracked(alive, i));
    }

    checker.check(vector.size() == static_cast<usize>(kMany) && alive == kMany,
                  "grows on the heap");
    checker.check(vector.front().value() == 0 && vector.back().value() == kMany - 1,
                  "front and back");

    vector.resize(2U, Tracked(alive));
    checker.check(alive == 2 && !vector.isEmbedded(), "resize down destroys elements");

    vector.shrink_to_fit();
    checker.check(vector.isEmbedded()
                    && vector.capacity()
                    == kEmbedded
                    && vector.data()
                    == pEmbedded
                    && values(vector)
                    == dakt::vector<int>{0, 1},
                  "shrink_to_fit returns to the embedded storage");

    vector.clear();
    checker.check(alive == 0 && vector.empty() && vector.capacity() == kEmbedded,
                  "clear keeps the capacity");
  }

  checker.check(alive == 0, "destructor destroys every element");
}

void checkModifiers(test::Checker& checker) {
  int alive = 0;

  {
    Small vector = {Tracked(alive, 1), Tracked(alive, 2), Tracked(alive, 4)};
    checker.check(values(vector) == dakt::vector<int>{1, 2, 4}, "initializer list");

    const auto Inserted = vector.insert(dakt::next(vector.cbegin(), 2), Tracked(alive, 3));
    checker.check(Inserted->value() == 3 && values(vector) == dakt::vector<int>{1, 2, 3, 4},
                  "insert");

    const Tracked Zero(alive, 0);
    vector.insert(vector.cbegin(), Zero);
    checker.check(values(vector) == dakt::vector<int>{0, 1, 2, 3, 4} && !vector.isEmbedded(),
                  "insert past the embedded capacity");

    const auto AfterErase = vector.erase(1U);
    checker.check(AfterErase->value() == 2 && values(vector) == dakt::vector<int>{0, 2, 3, 4},
                  "erase by index");

    vector.erase(vector.cbegin());
    vector.pop_back();
    checker.check(values(vector) == dakt::vector<int>{2, 3}, "erase by iterator and pop_back");

    vector[0] = Tracked(alive, 3);
    checker.check(vector[0].value() == 3 && dakt::as_const(vector)[1].value() == 3, "indexing");

    const Small Filled(3U, Tracked(alive, 3));
    checker.check(values(Filled) == dakt::vector<int>{3, 3, 3}, "fill constructor");

    vector.reserve(static_cast<usize>(kMany));
    checker.check(vector.capacity() >= static_cast<usize>(kMany) && vector.size() == 2U, "reserve");
  }

  checker.check(alive == 0, "every element is destroyed once");
}

void checkCopyAndMove(test::Checker& checker) {
  int alive = 0;

  {
    Small embedded = {Tracked(alive, 1), Tracked(alive, 2)};
    Small heap;

    for (int i = 0; i < kMany; i++) {
      heap.emplace_back(alive, i);
    }

    const Small Copy = heap;
    checker.check(values(Copy) == values(heap) && Copy.data() != heap.data(), "copy construction");

    Small assigned;
    assigned = embedded;
    checker.check(values(assigned) == dakt::vector<int>{1, 2} && assigned.isEmbedded(),
                  "copy assignment");

    Small& assignedRef = assigned;
    assigned           = assignedRef;
    checker.check(values(assigned) == dakt::vector<int>{1, 2}, "self-assignment");

    const dakt::vector<int> HeapValues = values(heap);
    Small                   moved      = dakt::move(heap);
    checker.check(values(moved) == HeapValues, "move construction from a heap vector");

    Small movedSmall = dakt::move(embedded);
    checker.check(values(movedSmall) == dakt::vector<int>{1, 2} && movedSmall.isEmbedded(),
                  "move construction from an embedded vector");

    assigned = dakt::move(moved);
    checker.check(values(assigned) == HeapValues, "move assignment");

    // Vectors with different embedded capacities convert both ways
    const SmallVector<Tracked, 2> Narrow(assigned);
    checker.check(values(Narrow) == HeapValues && !Narrow.isEmbedded(),
                  "copy to a smaller capacity");

    SmallVector<Tracked, 2> pair = {Tracked(alive, 1), Tracked(alive, 2)};
    Small                   wide(dakt::move(pair));
    checker.check(values(wide) == dakt::vector<int>{1, 2} && wide.isEmbedded(),
                  "move to a larger capacity");

    wide = Narrow;
    checker.check(values(wide) == HeapValues, "copy assignment across capacities");
  }

  checker.check(alive == 0, "copies and moves keep the element count balanced");

  SmallVector<dakt::string, 2> strings = {"alpha", "beta"};
  strings.push_back("a string that is long enough to need its own allocation");
  const SmallVector<dakt::string, 2> Moved = dakt::move(strings);
  checker.check(Moved.size() == 3U && Moved[0] == "alpha" && Moved[2].starts_with("a string"),
                "works with non-trivial element types");
}

auto run() -> int {
  test::Checker checker;

  checkStorage(checker);
  checkModifiers(checker);
  checkCopyAndMove(checker);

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
