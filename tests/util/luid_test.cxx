/// @file luid_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that adapter LUIDs are stable and distinct
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <string_view>

#include <com/include.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <util/luid.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

auto same(const LUID& a, const LUID& b) -> bool {
  return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

auto run() -> int {
  test::Checker checker;

  // Asking for a later adapter first allocates the earlier ones as well
  const LUID Second = getAdapterLUID(1U);
  const LUID First  = getAdapterLUID(0U);
  const LUID Third  = getAdapterLUID(2U);

  checker.check(!same(First, Second) && !same(Second, Third) && !same(First, Third),
                "adapters have distinct LUIDs");
  checker.check(same(getAdapterLUID(0U), First)
                  && same(getAdapterLUID(1U), Second)
                  && same(getAdapterLUID(2U), Third),
                "an adapter keeps its LUID");
  checker.check(First.LowPart != 0U || First.HighPart != 0, "a LUID is not zero");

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
