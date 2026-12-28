/// @file core_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the DaktLib core vocabulary: Result, ScopeGuard, NotNull, strings
/// @version 0.1
/// @date 2026-12-23

#include <core/config>
#include <core/error>
#include <core/not_null>
#include <core/result>
#include <core/scope_guard>
#include <core/string_utils.h>

#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Returns half of an even number, or an error for an odd one.
[[nodiscard]] constexpr auto half(uint32t value) -> dakt::Result<uint32t> {
  if (value % 2U != 0U) {
    return dakt::err(dakt::CoreError::kInvalidArgument);
  }

  return dakt::ok(value / 2U);
}

void checkResult(test::Checker& checker) {
  constexpr uint32t kEven  = 42U;
  constexpr uint32t kOdd   = 7U;

  const auto        Halved = half(kEven);
  checker.check(Halved.has_value() && *Halved == kEven / 2U, "ok holds the value");

  const auto Rejected = half(kOdd);
  checker.check(!Rejected.has_value() && Rejected.error() == dakt::CoreError::kInvalidArgument,
                "err holds the code");

  const dakt::Result<void> Done = dakt::ok();
  checker.check(Done.has_value(), "ok without a value");

  // The integer values are the C ABI contract of CoreError.
  constexpr int kInvalidEncodingCode = 14;
  checker.check(dakt::toCInt(dakt::CoreError::kNone) == 0, "kNone is 0");
  checker.check(dakt::toCInt(dakt::CoreError::kInvalidEncoding) == kInvalidEncodingCode,
                "kInvalidEncoding is 14");
}

void checkScopeGuard(test::Checker& checker) {
  uint32t runs = 0U;

  {
    const auto Guard = dakt::finally([&runs] -> void { ++runs; });
    checker.check(runs == 0U, "guard does not run early");
  }
  checker.check(runs == 1U, "guard runs at scope exit");

  {
    auto guard = dakt::finally([&runs] -> void { ++runs; });
    guard.dismiss();
  }
  checker.check(runs == 1U, "dismissed guard does not run");

  {
    auto first  = dakt::finally([&runs] -> void { ++runs; });
    auto second = dakt::move(first);
  }
  checker.check(runs == 2U, "moved guard runs once");
}

void checkNotNull(test::Checker& checker) {
  constexpr uint32t             kInitial = 3U;

  uint32t                       value    = kInitial;
  const dakt::NotNull<uint32t*> Pointer(&value);

  *Pointer += 1U;
  checker.check(value == kInitial + 1U, "NotNull dereferences to the object");
  checker.check(Pointer.get() == &value, "NotNull keeps the pointer");
}

void checkStrings(test::Checker& checker) {
  checker.check(dakt::trim("  hello world \t\n") == dakt::string_view("hello world"),
                "trim strips both ends");
  checker.check(dakt::trim(" \t ").empty(), "trim of blanks is empty");

  dakt::string joined;
  dakt::split("a,b,,c", ',', [&joined](dakt::string_view piece) -> void {
    joined += '[';
    joined += piece;
    joined += ']';
  });
  checker.check(joined == "[a][b][][c]", "split keeps empty pieces");

  // Published FNV-1a 32-bit test vectors.
  constexpr uint32t kEmptyHash   = 0x811C9DC5U;
  constexpr uint32t kLetterAHash = 0xE40C292CU;
  checker.check(dakt::fnv1a("") == kEmptyHash, "fnv1a of the empty string");
  checker.check(dakt::fnv1a("a") == kLetterAHash, "fnv1a of \"a\"");
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;

    dakt::swvk::checkResult(checker);
    dakt::swvk::checkScopeGuard(checker);
    dakt::swvk::checkNotNull(checker);
    dakt::swvk::checkStrings(checker);

    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
