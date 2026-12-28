/// @file version_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares Version with the DXVK Version class
/// @version 0.1
/// @date 2026-12-24

#include <core/config>

#include <array>
#include <cstdlib>
#include <string>

#include <support/check.hxx>
#include <util/version.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

constexpr uint32t kUpstreamMajorShift = 48U;
constexpr uint32t kUpstreamMinorShift = 24U;
constexpr uint32t kUpstreamFieldMask  = 0xFFFFFFU;

/// @brief The upstream class, apart from naming, as the reference
class UpstreamVersion {
  public:
    constexpr UpstreamVersion(uint32t major, uint32t minor, uint32t patch) noexcept
        : m_raw((uint64t{major} << kUpstreamMajorShift)
                | (uint64t{minor} << kUpstreamMinorShift)
                | uint64t{patch}) {}

    [[nodiscard]] constexpr auto major() const noexcept -> uint32t {
      return static_cast<uint32t>(m_raw >> kUpstreamMajorShift);
    }
    [[nodiscard]] constexpr auto minor() const noexcept -> uint32t {
      return static_cast<uint32t>(m_raw >> kUpstreamMinorShift) & kUpstreamFieldMask;
    }
    [[nodiscard]] constexpr auto patch() const noexcept -> uint32t {
      return static_cast<uint32t>(m_raw) & kUpstreamFieldMask;
    }
    [[nodiscard]] constexpr auto raw() const noexcept -> uint64t { return m_raw; }

  private:
    uint64t m_raw;
};

struct Triple {
    uint32t major;
    uint32t minor;
    uint32t patch;
};

constexpr dakt::array<Triple, 8> kTriples = {
 {
  {.major = 0U, .minor = 0U, .patch = 0U},
  {.major = 1U, .minor = 2U, .patch = 3U},
  {.major = 595U, .minor = 84U, .patch = 0U},
  {.major = 595U, .minor = 0U, .patch = 0U},
  {.major = 23U, .minor = 0xFFFFFFU, .patch = 0xFFFFFFU},
  {.major = 0xFFFFU, .minor = 1U, .patch = 0x1000000U},
  {.major = 7U, .minor = 0x1234567U, .patch = 9U},
  {.major = 0xFFFFFFFFU, .minor = 0xFFFFFFFFU, .patch = 0xFFFFFFFFU},
  },
};

auto run() -> int {
  test::Checker checker;

  checker.check(!Version(), "default is false");

  for (const auto& a : kTriples) {
    const Version         Ported(a.major, a.minor, a.patch);
    const UpstreamVersion Upstream(a.major, a.minor, a.patch);

    checker.check(Ported.major() == Upstream.major(), "major");
    checker.check(Ported.minor() == Upstream.minor(), "minor");
    checker.check(Ported.patch() == Upstream.patch(), "patch");
    checker.check(static_cast<bool>(Ported) == (Upstream.raw() != 0U), "bool");
    checker.check(Ported.toString()
                    == dakt::to_string(Upstream.major())
                    + "."
                    + dakt::to_string(Upstream.minor())
                    + "."
                    + dakt::to_string(Upstream.patch()),
                  "toString");

    for (const auto& b : kTriples) {
      const Version         PortedB(b.major, b.minor, b.patch);
      const UpstreamVersion UpstreamB(b.major, b.minor, b.patch);

      checker.check((Ported == PortedB) == (Upstream.raw() == UpstreamB.raw()), "==");
      checker.check((Ported != PortedB) == (Upstream.raw() != UpstreamB.raw()), "!=");
      checker.check((Ported < PortedB) == (Upstream.raw() < UpstreamB.raw()), "<");
      checker.check((Ported <= PortedB) == (Upstream.raw() <= UpstreamB.raw()), "<=");
      checker.check((Ported > PortedB) == (Upstream.raw() > UpstreamB.raw()), ">");
      checker.check((Ported >= PortedB) == (Upstream.raw() >= UpstreamB.raw()), ">=");
    }
  }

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
