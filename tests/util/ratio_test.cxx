/// @file ratio_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares Ratio with the DXVK original and checks Singleton
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <charconv>
#include <cstdlib>
#include <memory>
#include <numeric>
#include <string_view>

#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <support/check.hxx>
#include <util/ratio.hxx>
#include <util/singleton.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief The upstream Ratio<uint32t>, as the reference
struct UpstreamRatio {
    uint32t num   = 0U;
    uint32t denom = 0U;

    UpstreamRatio(uint32t n, uint32t d) { set(n, d); }

    explicit UpstreamRatio(dakt::string_view view) {
      const usize Colon = view.find(':');

      if (Colon == dakt::string_view::npos) {
        return;
      }

      const dakt::string_view NumStr   = view.substr(0, Colon);
      const dakt::string_view DenomStr = view.substr(Colon + 1);

      uint32t                 n        = 0U;
      uint32t                 d        = 0U;
      dakt::from_chars(dakt::to_address(NumStr.begin()), dakt::to_address(NumStr.end()), n);
      dakt::from_chars(dakt::to_address(DenomStr.begin()), dakt::to_address(DenomStr.end()), d);
      set(n, d);
    }

    void set(uint32t n, uint32t d) {
      const uint32t Gcd = dakt::gcd(n, d);
      num               = Gcd == 0U ? 0U : n / Gcd;
      denom             = Gcd == 0U ? 0U : d / Gcd;
    }

    [[nodiscard]] auto eq(const UpstreamRatio& other) const -> bool {
      return num == other.num && denom == other.denom;
    }
    [[nodiscard]] auto ge(const UpstreamRatio& other) const -> bool {
      return num * other.denom >= other.num * denom;
    }
    [[nodiscard]] auto gt(const UpstreamRatio& other) const -> bool {
      return num * other.denom > other.num * denom;
    }
};

void checkRatio(test::Checker& checker) {
  constexpr uint32t kMaxPart = 24U;

  for (uint32t n = 0U; n < kMaxPart; n++) {
    for (uint32t d = 0U; d < kMaxPart; d++) {
      const Ratio<uint32t> Ported(n, d);
      const UpstreamRatio  Upstream(n, d);

      checker.check(Ported.num() == Upstream.num && Ported.denom() == Upstream.denom, "reduce");
      checker.check(Ported.undefined() == (Upstream.denom == 0U), "undefined");

      for (uint32t n2 = 0U; n2 < kMaxPart; n2 += 3U) {
        for (uint32t d2 = 0U; d2 < kMaxPart; d2 += 2U) {
          const Ratio<uint32t> PortedB(n2, d2);
          const UpstreamRatio  UpstreamB(n2, d2);

          checker.check((Ported == PortedB) == Upstream.eq(UpstreamB), "==");
          checker.check((Ported != PortedB) == !Upstream.eq(UpstreamB), "!=");
          checker.check((Ported >= PortedB) == Upstream.ge(UpstreamB), ">=");
          checker.check((Ported > PortedB) == Upstream.gt(UpstreamB), ">");
          checker.check((Ported < PortedB) == !Upstream.ge(UpstreamB), "<");
          checker.check((Ported <= PortedB) == !Upstream.gt(UpstreamB), "<=");
        }
      }
    }
  }

  constexpr auto kTexts = dakt::to_array<dakt::string_view>({
   "16:9",
   "16:10",
   "4:3",
   "21:9",
   "",
   ":",
   "16",
   "16:",
   ":9",
   "a:b",
   "32:18",
   "0:0",
   "1920:1080x",
  });

  for (const dakt::string_view Text : kTexts) {
    const Ratio<uint32t> Ported(Text);
    const UpstreamRatio  Upstream(Text);
    checker.check(Ported.num() == Upstream.num && Ported.denom() == Upstream.denom, "parse");
  }
}

class Shared : public RcObject {
  public:
    explicit Shared(int value) noexcept
        : m_value(value) {}

    [[nodiscard]] auto value() const noexcept -> int { return m_value; }

  private:
    int m_value;
};

void checkSingleton(test::Checker& checker) {
  Singleton<Shared> singleton;

  const Shared*     pFirst = nullptr;

  {
    const Rc<Shared> First  = singleton.acquire(1);
    const Rc<Shared> Second = singleton.acquire(2);
    pFirst                  = First.ptr();

    checker.check(First == Second, "acquire returns the same object");
    checker.check(Second->value() == 1, "later arguments are ignored");

    singleton.release();
    checker.check(singleton.acquire(3) == First, "object stays while it has users");
    singleton.release();
    singleton.release();
  }

  const Rc<Shared> Again = singleton.acquire(4);
  checker.check(Again->value() == 4, "object is created again after the last release");
  checker.check(pFirst != nullptr, "first object existed");
  singleton.release();
}

auto run() -> int {
  test::Checker checker;

  checkRatio(checker);
  checkSingleton(checker);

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
