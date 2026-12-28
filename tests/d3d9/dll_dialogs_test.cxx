/// @file dll_dialogs_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Errors that the run-time library of the DLL reports must not open a message box
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <cstdlib>
#include <iostream>
#include <string_view>

#include <com/include.hxx>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/run_again.hxx>
#include <util/env.hxx>
#include <util/library.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// Tells the DLL what to do, and this program that it is the one that loads the DLL
constexpr const char* kFailure = "SWVK_TEST_FAILURE";

/// @brief Loads the DLL and calls the function that fails if it is told to
auto runChild() -> int {
  const HMODULE Library = util::loadLibrary(SWVK_TESTS_D3D9_DLL);
  auto*         pfnFail = util::procAddress<void(WINAPI*)()>(Library, "DebugSetMute");

  if (pfnFail == nullptr) {
    dakt::cerr << "the DLL cannot be used\n";
    return EXIT_FAILURE;
  }

  pfnFail();
  dakt::cerr << "still here\n";
  return EXIT_SUCCESS;
}

auto run() -> int {
  test::Checker       checker;

  const test::Outcome Nothing = test::runAgain(kFailure, "nothing");
  checker.check(
    Nothing.ended && Nothing.exitCode == EXIT_SUCCESS && Nothing.output.contains("still here"),
    "the function does nothing unless it is told to");

#ifdef _DEBUG
  struct Case {
      const char*       failure = nullptr;
      dakt::string_view message;
  };

  for (const Case& item : {
        Case{.failure = "assert",              .message = "Assertion failed"},
        Case{.failure = "vector", .message = "vector subscript out of range"},
        Case{ .failure = "abort",       .message = "abort() has been called"},
  }) {
    const test::Outcome Result = test::runAgain(kFailure, item.failure);
    dakt::cout << item.failure << ": exit code " << Result.exitCode << '\n';
    checker.check(Result.ended, "the process ends by itself");
    checker.check(Result.exitCode != EXIT_SUCCESS && !Result.output.contains("still here"),
                  "the error ends it");
    checker.check(Result.output.contains(item.message), "the message is in the error stream");
  }
#endif

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::env::getEnvVar(dakt::swvk::kFailure).empty() ? dakt::swvk::run()
                                                                    : dakt::swvk::runChild();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
