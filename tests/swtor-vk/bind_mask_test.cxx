/// @file bind_mask_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the binding mask against an array of flags
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <type_traits>
#include <utility>

#include <support/check.hxx>
#include <swtor-vk/bind_mask.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

// Upstream uses 32-bit integers for up to 32 slots and 64-bit integers for more
constexpr uint32t kBits32 = 32U;
constexpr uint32t kBits64 = 64U;
static_assert(sizeof(SwvkBindingSet<1U>) == sizeof(uint32t));
static_assert(sizeof(SwvkBindingSet<kBits32>) == sizeof(uint32t));
static_assert(sizeof(SwvkBindingSet<kBits32 + 1U>) == sizeof(uint64t));
static_assert(sizeof(SwvkBindingSet<kBits64 + 1U>) == 2U * sizeof(uint64t));
static_assert(dakt::is_trivially_copyable_v<SwvkBindingSet<kBits64>>);

/// @brief Steps through values without any visible pattern
class Sequence {

  public:
    /// @returns A number below @p count
    [[nodiscard]] auto next(uint32t count) noexcept -> uint32t {
      constexpr uint64t kStep    = 0x9E3779B97F4A7C15ULL;
      constexpr uint64t kFactor  = 0xBF58476D1CE4E5B9ULL;
      constexpr uint32t kShift   = 32U;

      m_value                   += kStep;
      return static_cast<uint32t>(((m_value ^ (m_value >> kShift)) * kFactor) >> kShift) % count;
    }

  private:
    uint64t m_value = 0U;
};

/// @brief A mask, and the same as one flag per slot
template <uint32t N> struct Pair {
    SwvkBindingSet<N>    set;
    dakt::array<bool, N> model = {};
};

/// @returns The first active slot of the model that is not before @p first, or -1
auto modelNext(dakt::span<const bool> model, uint32t first) noexcept -> int32t {
  for (uint32t i = first; i < model.size(); i++) {
    if (model[i]) {
      return static_cast<int32t>(i);
    }
  }

  return -1;
}

/// @brief Compares every slot, and the iteration from the start and from @p first
template <uint32t N> void compare(test::Checker& checker, const Pair<N>& pair, uint32t first) {
  bool    equal = true;
  uint32t count = 0U;

  for (uint32t i = 0U; i < N; i++) {
    equal = equal && pair.set.test(i) == pair.model[i];
  }

  for (int32t i = pair.set.findNext(0U); i >= 0;
       i        = pair.set.findNext(static_cast<uint32t>(i) + 1U)) {
    equal  = equal && pair.model[static_cast<usize>(i)];
    count += 1U;
  }

  checker.check(equal, "slots");
  checker.check(count == static_cast<uint32t>(dakt::ranges::count(pair.model, true)),
                "iteration visits every active slot once");
  checker.check(pair.set.findNext(first) == modelNext(pair.model, first), "next active slot");
}

/// @brief Applies random changes
template <uint32t N> void checkChanges(test::Checker& checker) {
  constexpr uint32t kSteps      = 3'000U;
  constexpr uint32t kOperations = 16U;

  Sequence          sequence;
  Pair<N>           pair;

  compare(checker, pair, 0U);

  for (uint32t i = 0U; i < kSteps; i++) {
    const uint32t Slot      = sequence.next(N);
    const uint32t Operation = sequence.next(kOperations);
    const bool    bPrevious = pair.model[Slot];
    const Pair<N> Before    = pair;

    if (Operation == 0U) {
      pair.set.clear();
      pair.model.fill(false);
    } else if (Operation == 1U) {
      const uint32t Count = sequence.next(N - Slot + 1U);
      pair.set.setRange(Slot, Count);
      dakt::ranges::fill(dakt::span(pair.model).subspan(Slot, Count), true);
    } else if (Operation == 2U) {
      const bool bValue = sequence.next(2U) != 0U;
      pair.model[Slot]  = bValue;
      checker.check(pair.set.set(Slot, bValue) == (bPrevious != bValue), "set reports a change");
    } else if (Operation % 2U == 0U) {
      pair.model[Slot] = true;
      checker.check(pair.set.set(Slot) == !bPrevious, "activating reports a change");
    } else {
      pair.model[Slot] = false;
      checker.check(pair.set.clr(Slot) == bPrevious, "deactivating reports a change");
    }

    compare(checker, pair, sequence.next(N + 2U));

    checker.check((pair.set == Before.set)
                    == (pair.model == Before.model)
                    && (pair.set != Before.set)
                    == (pair.model != Before.model),
                  "comparison");
  }
}

/// @brief Sets every possible range
template <uint32t N> void checkRanges(test::Checker& checker) {
  constexpr uint32t kStride = 5U;

  for (uint32t first = 0U; first < N; first++) {
    for (uint32t count = 0U; count <= N - first; count++) {
      Pair<N> pair;

      // Some slots are active already and have to stay so
      for (uint32t i = count % kStride; i < N; i += kStride) {
        pair.set.set(i);
        pair.model[i] = true;
      }

      pair.set.setRange(first, count);
      dakt::ranges::fill(dakt::span(pair.model).subspan(first, count), true);
      compare(checker, pair, first);
    }
  }
}

// Around the sizes of one and of several integers
constexpr auto kSizes =
  dakt::to_array<uint32t>({1U, 14U, 31U, 32U, 33U, 63U, 64U, 65U, 128U, 200U, 1'024U});
constexpr auto kRangeSizes = dakt::to_array<uint32t>({1U, 31U, 32U, 33U, 64U, 65U, 130U});

template <usize... I>
void checkAllChanges(test::Checker& checker, dakt::index_sequence<I...> /*sizes*/) {
  (checkChanges<kSizes[I]>(checker), ...);
}

template <usize... I>
void checkAllRanges(test::Checker& checker, dakt::index_sequence<I...> /*sizes*/) {
  (checkRanges<kRangeSizes[I]>(checker), ...);
}

/// @brief The numbers that callers may pass although there is no such slot
void checkBounds(test::Checker& checker) {
  SwvkBindingSet<kBits32> set;
  set.setRange(0U, kBits32);

  checker.check(set.findNext(kBits32 - 1U) == static_cast<int32t>(kBits32) - 1, "the last slot");
  checker.check(set.findNext(kBits32) == -1 && set.findNext(~0U) == -1, "past the last slot");

  set.setRange(kBits32, 0U);
  checker.check(set.findNext(0U) == 0, "an empty range at the end");
}

auto run() -> int {
  test::Checker checker;

  checkAllChanges(checker, dakt::make_index_sequence<kSizes.size()>());
  checkAllRanges(checker, dakt::make_index_sequence<kRangeSizes.size()>());
  checkBounds(checker);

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
