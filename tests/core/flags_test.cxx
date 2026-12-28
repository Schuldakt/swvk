/// @file flags_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares dakt::Flags with the behavior of the DXVK Flags class
/// @version 0.1
/// @date 2026-12-23

#include <core/config>
#include <core/flags>

#include <array>
#include <concepts>
#include <cstdlib>
#include <initializer_list>
#include <ios>
#include <utility>

#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Flag enum the way DXVK declares one: each enumerator is a bit index.
enum class Index : uint8t {
  kA,
  kB,
  kC,
  kD,
  kE,
  kF,
  kG,
  kH,
};

/// @brief The same flags the way this project declares them: each enumerator is
///        the mask `1U << n`, where `n` is the upstream value.
enum class Mask : uint8t {
  kA = 1U << 0U,
  kB = 1U << 1U,
  kC = 1U << 2U,
  kD = 1U << 3U,
  kE = 1U << 4U,
  kF = 1U << 5U,
  kG = 1U << 6U,
  kH = 1U << 7U,
};

constexpr dakt::array kIndices = {
 Index::kA, Index::kB, Index::kC, Index::kD, Index::kE, Index::kF, Index::kG, Index::kH};

/// @brief Number of distinct flag sets over kIndices.
constexpr uint32t kStateCount = 1U << kIndices.size();

/// @brief Converts an upstream bit index to the mask enumerator for the same flag.
constexpr auto toMask(Index index) noexcept -> Mask {
  switch (index) {
    case Index::kA: return Mask::kA;
    case Index::kB: return Mask::kB;
    case Index::kC: return Mask::kC;
    case Index::kD: return Mask::kD;
    case Index::kE: return Mask::kE;
    case Index::kF: return Mask::kF;
    case Index::kG: return Mask::kG;
    case Index::kH: return Mask::kH;
  }

  dakt::unreachable();
}

/// @brief Model of the DXVK Flags class, src/util/util_flags.h at commit 104cf5c.
///
/// It keeps upstream's defining property, that a flag is stored as
/// `1 << enumerator`, and the result of every upstream method. Where upstream
/// takes any number of enumerators, the model takes a braced list of them.
class UpstreamFlags {

  public:
    constexpr UpstreamFlags() noexcept = default;

    constexpr explicit UpstreamFlags(uint32t raw) noexcept
        : m_bits(raw) {}

    constexpr UpstreamFlags(dakt::initializer_list<Index> flags) noexcept
        : m_bits(bits(flags)) {}

    constexpr void set(dakt::initializer_list<Index> flags) noexcept { m_bits |= bits(flags); }

    constexpr void set(UpstreamFlags flags) noexcept { m_bits |= flags.m_bits; }

    constexpr void clr(dakt::initializer_list<Index> flags) noexcept { m_bits &= ~bits(flags); }

    constexpr void clr(UpstreamFlags flags) noexcept { m_bits &= ~flags.m_bits; }

    [[nodiscard]] constexpr auto any(dakt::initializer_list<Index> flags) const noexcept -> bool {
      return (m_bits & bits(flags)) != 0U;
    }

    [[nodiscard]] constexpr auto all(dakt::initializer_list<Index> flags) const noexcept -> bool {
      const uint32t Wanted = bits(flags);
      return (m_bits & Wanted) == Wanted;
    }

    [[nodiscard]] constexpr auto test(Index flag) const noexcept -> bool { return any({flag}); }

    [[nodiscard]] constexpr auto isClear() const noexcept -> bool { return m_bits == 0U; }

    constexpr void               clrAll() noexcept { m_bits = 0U; }

    [[nodiscard]] constexpr auto raw() const noexcept -> uint32t { return m_bits; }

    [[nodiscard]] constexpr auto operator&(UpstreamFlags other) const noexcept -> UpstreamFlags {
      return UpstreamFlags(m_bits & other.m_bits);
    }

    [[nodiscard]] constexpr auto operator|(UpstreamFlags other) const noexcept -> UpstreamFlags {
      return UpstreamFlags(m_bits | other.m_bits);
    }

    [[nodiscard]] constexpr auto operator^(UpstreamFlags other) const noexcept -> UpstreamFlags {
      return UpstreamFlags(m_bits ^ other.m_bits);
    }

    [[nodiscard]] constexpr auto operator==(const UpstreamFlags& other) const noexcept
      -> bool = default;

  private:
    uint32t m_bits = 0U;

    /// @brief Upstream's bits(): ORs `1 << enumerator` over the flags given.
    static constexpr auto bits(dakt::initializer_list<Index> flags) noexcept -> uint32t {
      uint32t result = 0U;

      for (const Index Flag : flags) {
        result |= 1U << dakt::to_underlying(Flag);
      }

      return result;
    }
};

/// @brief One test input: a starting flag set and three flags to apply to it.
struct Case {
    uint8t state;
    Index  first;
    Index  second;
    Index  third;
};

/// @brief Checks the methods that read a flag set.
void checkQueries(test::Checker& checker, const Case& input) {
  const UpstreamFlags     Upstream(input.state);
  const dakt::Flags<Mask> Ported(input.state);

  checker.check(Upstream.raw() == Ported.raw(), "raw");
  checker.check(Upstream.raw() == Ported.value(), "value");
  checker.check(Upstream.isClear() == Ported.isClear(), "isClear");
  checker.check(Upstream.test(input.first) == Ported.test(toMask(input.first)), "test");
  checker.check(Upstream.any({}) == Ported.any(), "any of none");
  checker.check(Upstream.all({}) == Ported.all(), "all of none");
  checker.check(Upstream.any({input.first, input.second})
                  == Ported.any(toMask(input.first), toMask(input.second)),
                "any");
  checker.check(Upstream.all({input.first, input.second, input.third})
                  == Ported.all(toMask(input.first), toMask(input.second), toMask(input.third)),
                "all");
}

/// @brief Checks the methods that change a flag set.
void checkMutations(test::Checker& checker, const Case& input) {
  const UpstreamFlags     UpstreamOther{input.second, input.third};
  const dakt::Flags<Mask> PortedOther(toMask(input.second), toMask(input.third));

  UpstreamFlags           upstream(input.state);
  dakt::Flags<Mask>       ported(input.state);

  upstream.set({input.first, input.second});
  ported.set(toMask(input.first), toMask(input.second));
  checker.check(upstream.raw() == ported.raw(), "set enumerators");

  upstream.clr({input.first, input.third});
  ported.clr(toMask(input.first), toMask(input.third));
  checker.check(upstream.raw() == ported.raw(), "clr enumerators");

  upstream.set(UpstreamOther);
  ported.set(PortedOther);
  checker.check(upstream.raw() == ported.raw(), "set flags");

  upstream = UpstreamFlags(input.state);
  ported   = dakt::Flags<Mask>(input.state);
  upstream.clr(UpstreamOther);
  ported.clr(PortedOther);
  checker.check(upstream.raw() == ported.raw(), "clr flags");

  upstream.clrAll();
  ported.clrAll();
  checker.check(upstream.raw() == ported.raw(), "clrAll");
}

/// @brief Checks the operators and the constructor taking several enumerators.
void checkOperators(test::Checker& checker, const Case& input) {
  const UpstreamFlags     Upstream(input.state);
  const dakt::Flags<Mask> Ported(input.state);
  const UpstreamFlags     UpstreamOther{input.first, input.second, input.third};
  const dakt::Flags<Mask> PortedOther(
    toMask(input.first), toMask(input.second), toMask(input.third));

  checker.check(UpstreamOther.raw() == PortedOther.raw(), "constructor");
  checker.check((Upstream & UpstreamOther).raw() == (Ported & PortedOther).raw(), "operator&");
  checker.check((Upstream | UpstreamOther).raw() == (Ported | PortedOther).raw(), "operator|");
  checker.check((Upstream ^ UpstreamOther).raw() == (Ported ^ PortedOther).raw(), "operator^");
  checker.check((Upstream == UpstreamOther) == (Ported == PortedOther), "operator==");
  checker.check((Upstream != UpstreamOther) == (Ported != PortedOther), "operator!=");
}

/// @brief Runs every check for one starting flag set.
void checkState(test::Checker& checker, uint8t state) {
  for (const Index First : kIndices) {
    for (const Index Second : kIndices) {
      for (const Index Third : kIndices) {
        const Case Input{.state = state, .first = First, .second = Second, .third = Third};

        checkQueries(checker, Input);
        checkMutations(checker, Input);
        checkOperators(checker, Input);
      }
    }
  }
}

// The operators on two enumerators only exist for scoped enums. An unscoped
// enum, such as the flag enums of the C headers, keeps the built-in ones. The
// standard library's seek directions stand in for one here.
static_assert(dakt::same_as<decltype(Mask::kA | Mask::kB), dakt::Flags<Mask>>);
static_assert(dakt::same_as<decltype(dakt::ios_base::beg | dakt::ios_base::cur), int>);

static_assert((Mask::kA | Mask::kC).raw()
              == (dakt::to_underlying(Mask::kA) | dakt::to_underlying(Mask::kC)));
static_assert(dakt::Flags<Mask>().isClear());

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;

    for (uint32t state = 0U; state < dakt::swvk::kStateCount; ++state) {
      dakt::swvk::checkState(checker, static_cast<uint8t>(state));
    }

    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
