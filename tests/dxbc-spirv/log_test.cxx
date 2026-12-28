/// @file log_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the shader name in front of log messages
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <ostream>
#include <string_view>

#include <dxbc-spirv/util/log.hxx>
#include <log/log.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace dxbc_spv {

namespace {

/// @brief Counts how often it is printed
struct Printed {
    int* count = nullptr;
};

auto operator<<(dakt::ostream& os, const Printed& value) -> dakt::ostream& {
  ++*value.count;
  return os << *value.count;
}

void checkContext(test::Checker& checker) {
  checker.check(util::LogContext::current().empty(), "no shader at first");

  {
    const util::LogContext Outer("outer");
    checker.check(util::LogContext::current() == "outer", "context applies");

    {
      const util::LogContext Inner("inner");
      checker.check(util::LogContext::current() == "inner", "contexts nest");
    }

    checker.check(util::LogContext::current() == "outer", "the outer context applies again");
  }

  checker.check(util::LogContext::current().empty(), "no shader at the end");
}

void checkLevels(test::Checker& checker) {
  const util::LogContext Context("shader");
  int                    count = 0;

  util::logError("test error ", 1U, ' ', Printed{&count});
  util::logWarn("test warning ", Printed{&count});
  checker.check(count == 2, "messages are printed");

  util::logDebug("test debug ", Printed{&count});
  checker.check(count == (Logger::logLevel() <= LogLevel::kDebug ? 3 : 2),
                "messages below the level are not formatted");
}

auto run() -> int {
  test::Checker checker;

  checkContext(checker);
  checkLevels(checker);

  return checker.exitCode();
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::dxbc_spv::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
