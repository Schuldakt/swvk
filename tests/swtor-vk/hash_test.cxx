/// @file hash_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the hash helpers with the DXVK originals and checks the recycler
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <unordered_set>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/recycler.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Key type in the style the backend uses: it brings its own hash and equality
struct Key {
    uint32t            a = 0U;
    uint32t            b = 0U;

    [[nodiscard]] auto eq(const Key& other) const -> bool { return a == other.a && b == other.b; }

    [[nodiscard]] auto hash() const -> usize {
      SwvkHashState state;
      state.add(a);
      state.add(b);
      return state.value();
    }
};

void checkHash(test::Checker& checker) {
  // 64-bit FNV-1a, as upstream computes it
  constexpr uint64t kOffset = 0xCBF29CE484222325ULL;
  constexpr uint64t kPrime  = 0x00000100000001B3ULL;

  constexpr auto    kValues = dakt::to_array<usize>({0U, 1U, 0xFFU, 0x12345678U, ~usize{0U}});

  SwvkHashState     state;
  uint64t           expected = kOffset;
  checker.check(state.value() == expected, "initial state is the offset basis");

  for (const usize Value : kValues) {
    state.add(Value);
    expected = (expected ^ Value) * kPrime;
    checker.check(state.value() == expected && static_cast<usize>(state) == expected, "add");
  }

  const Key One = {.a = 1U, .b = 2U};
  const Key Two = {.a = 2U, .b = 1U};

  checker.check(SwvkHash()(One) == One.hash() && SwvkHash()(One) != SwvkHash()(Two),
                "the order of the members matters");
  checker.check(SwvkEq()(One, One) && !SwvkEq()(One, Two), "SwvkEq uses eq()");

  dakt::unordered_set<Key, SwvkHash, SwvkEq> set;
  set.insert(One);
  set.insert(One);
  set.insert(Two);
  checker.check(set.size() == 2U && set.contains(Two), "works as an unordered container key");
}

class Item : public RcObject {
  public:
    explicit Item(int value) noexcept
        : m_value(value) {}

    [[nodiscard]] auto value() const noexcept -> int { return m_value; }

  private:
    int m_value;
};

void checkRecycler(test::Checker& checker) {
  SwvkRecycler<Item, 2> recycler;

  const Rc<Item>        First  = recycler.retrieveObject(1);
  const Rc<Item>        Second = recycler.retrieveObject(2);
  const Rc<Item>        Third  = recycler.retrieveObject(3);
  checker.check(First->value() == 1 && Second->value() == 2 && Third->value() == 3,
                "an empty recycler creates objects");

  recycler.returnObject(First);
  recycler.returnObject(Second);
  recycler.returnObject(Third);

  // The third object did not fit; the stored ones come back last in, first out
  checker.check(recycler.retrieveObject(4) == Second, "the last returned object comes back first");
  checker.check(recycler.retrieveObject(4) == First, "then the one before it");
  checker.check(recycler.retrieveObject(4)->value() == 4, "then new objects are created again");
}

auto run() -> int {
  test::Checker checker;

  checkHash(checker);
  checkRecycler(checker);

  static_assert(kMaxNumRenderTargets <= kMaxNumVertexAttributes,
                "limits are usable in constant expressions");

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
