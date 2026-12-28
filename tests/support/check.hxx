/// @file check.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Minimal check counter for the unit tests
/// @version 0.1
/// @date 2026-12-23

#ifndef SWVK_TESTS_SUPPORT_CHECK_HXX
#define SWVK_TESTS_SUPPORT_CHECK_HXX

#include <core/config>

#include <cstdlib>
#include <iostream>
#include <source_location>
#include <string_view>

#include <com/include.hxx>
#include <support/crash.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test {

/// @brief Counts checks and reports the ones that fail.
///
/// A test creates one Checker, calls check() for every expectation and returns
/// exitCode() from main, so CTest sees a failure as a non-zero exit code.
class Checker {

  public:
    /// @brief Makes a crash say where it was, and writes all output at once
    ///
    /// Output that waits in a buffer is lost if the program dies.
    Checker() {
      crash::install();
      dakt::cout << dakt::unitbuf;

      // One line per program, so that a log without any output is one of a program that never ran
      static const bool kStarted = [] -> bool {
        dakt::cout << "test process " << ::GetCurrentProcessId() << " started\n";
        return true;
      }();
      static_cast<void>(kStarted);
    }

    /// @brief Writes a line that says what comes next
    static void phase(dakt::string_view name) { dakt::cout << "- " << name << '\n'; }

    /// @brief Records one expectation.
    /// @param condition The expectation; false counts as a failure
    /// @param what Description printed when the expectation fails
    /// @param where Call site, filled in automatically
    void check(bool                         condition,
               dakt::string_view            what,
               const dakt::source_location& where = dakt::source_location::current()) {
      ++m_total;

      if (condition) {
        return;
      }

      ++m_failed;

      // Print only the first few failures: an exhaustive test can produce millions.
      if (m_failed <= kMaxReported) {
        dakt::cerr
          << where.file_name()
          << ':'
          << where.line()
          << ": check failed: "
          << what
          << '\n';
      }
    }

    /// @brief Prints a summary line.
    /// @returns EXIT_SUCCESS when every check passed, EXIT_FAILURE otherwise
    [[nodiscard]] auto exitCode() const -> int {
      crash::holdWhileReporting();
      dakt::cout << (m_total - m_failed) << " of " << m_total << " checks passed\n";
      return m_failed == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
    }

  private:
    static constexpr uint64t kMaxReported = 10U;

    uint64t                  m_total      = 0U;
    uint64t                  m_failed     = 0U;
};

} // namespace test

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_CHECK_HXX
