/// @file names_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the text of every Direct3D 9 enumerator against the upstream names
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <bit>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <string>

#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/names.hxx>
#include <d3d9/names_table.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

auto text(D3D9Format value) -> dakt::string {
  dakt::ostringstream stream;
  stream << value;
  return stream.str();
}

auto text(D3DRENDERSTATETYPE value) -> dakt::string {
  dakt::ostringstream stream;
  stream << value;
  return stream.str();
}

auto run() -> int {
  constexpr uint32t kUnlistedFormat = 1'000U;
  constexpr int     kUnlistedState  = 1'000;

  test::Checker     checker;

  for (const auto& row : test::kFormatNames) {
    checker.check(text(row.value) == row.name, row.name);
  }

  for (const auto& row : test::kRenderStateNames) {
    checker.check(text(row.value) == row.name, row.name);
  }

  checker.check(text(dakt::bit_cast<D3D9Format>(kUnlistedFormat)) == "1000", "unlisted format");
  checker.check(text(dakt::bit_cast<D3D9Format>(dakt::numeric_limits<uint32t>::max())) == "-1",
                "unlisted values are written as signed numbers");
  checker.check(text(static_cast<D3DRENDERSTATETYPE>(kUnlistedState)) == "1000",
                "unlisted render state");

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
