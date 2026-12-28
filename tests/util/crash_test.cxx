/// @file crash_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief A test that dies has to say where, on whatever thread and in whatever way
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include <com/include.hxx>
#include <errhandlingapi.h>
#include <log/log.hxx>
#include <support/check.hxx>
#include <support/crash.hxx>
#include <support/run_again.hxx>
#include <util/env.hxx>
#include <util/thread.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

/// Tells this program that it has to die, and how
constexpr const char* kCrash = "SWVK_TEST_CRASH";

/// @brief Dies in the way that @p kind names. The report has the name of this function.
void dieOnPurpose(dakt::string_view kind) {
  if (kind == "access") {
    constexpr dakt::array<ULONG_PTR, 2U> kWriteToAddress = {1U, 0x1234U};
    ::RaiseException(EXCEPTION_ACCESS_VIOLATION,
                     0U,
                     static_cast<DWORD>(kWriteToAddress.size()),
                     kWriteToAddress.data());
  }

  if (kind == "abort") {
    dakt::abort();
  }

  if (kind == "terminate") {
    try {
      throw dakt::runtime_error("the reason");
    } catch (...) {
      dakt::terminate();
    }
  }
}

/// @brief Dies on a second thread, while the first one ends the program without an error
auto runChild(const dakt::string& kind) -> int {
  const test::Checker Checker;
  dakt::cout << "last line";

  Thread thread([&kind]() -> void {
    env::setThreadName("crash-test");
    dieOnPurpose(kind);
  });

  while (test::crash::detail::reporter().load() == 0U) {
    this_thread::yield();
  }

  const int iCode = Checker.exitCode();
  thread.join();
  return iCode;
}

/// @brief Removes the minidump that a report names
/// @returns Whether there was one
auto removeDump(dakt::string_view output) -> bool {
  constexpr dakt::string_view kLabel = "minidump: ";
  const usize                 Start  = output.find(kLabel);

  if (Start == dakt::string_view::npos) {
    return false;
  }

  const dakt::string_view Rest = output.substr(Start + kLabel.size());
  return dakt::filesystem::remove(
    dakt::filesystem::path(Rest.substr(0U, Rest.find_first_of("\r\n"))));
}

auto run() -> int {
  struct Case {
      const char*                        kind = nullptr;
      dakt::array<dakt::string_view, 2U> texts;
  };

  test::Checker checker;

  for (const Case& item : {
        Case{   .kind = "access",   .texts = {"code 0xc0000005", "type 1 to address 0x1234"}},
        Case{    .kind = "abort", .texts = {"code 0x40000015", "abort() or terminate() was"}},
        Case{.kind = "terminate",                 .texts = {"the reason", "code 0x40000015"}},
  }) {
    const test::Outcome Result = test::runAgain(kCrash, item.kind);

    checker.check(Result.ended && Result.exitCode != EXIT_SUCCESS, "the program ends as failed");
    checker.check(Result.output.contains("last line"), "output before the crash is not lost");
    checker.check(Result.output.contains("CRASH") && Result.output.contains("(crash-test)"),
                  "the report names the thread");
    checker.check(removeDump(Result.output), "there is a minidump");
    checker.check(Result.output.contains("util_crash_test.exe+0x"), "the report has the stack");

    for (const dakt::string_view Text : item.texts) {
      checker.check(Result.output.contains(Text), Text);
    }

#ifdef _DEBUG
    checker.check(Result.output.contains("dieOnPurpose"), "with names of functions");
#endif
  }

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    const dakt::string Kind = dakt::swvk::env::getEnvVar(dakt::swvk::kCrash);
    return Kind.empty() ? dakt::swvk::run() : dakt::swvk::runChild(Kind);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
