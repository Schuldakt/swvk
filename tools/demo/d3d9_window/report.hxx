/// @file report.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Counts and prints calls that fail
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TOOLS_DEMO_D3D9_WINDOW_REPORT_HXX
#define SWVK_TOOLS_DEMO_D3D9_WINDOW_REPORT_HXX

#include <core/config>

#include <algorithm>
#include <format>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace demo {

/// @brief Remembers which calls failed
class Report {

  public:
    /// @brief Prints a call the first time that it fails, and counts it every time
    /// @param result What the call returned
    /// @param call Name of the call, which has to stay valid
    /// @returns Whether the call succeeded
    auto check(HRESULT result, dakt::string_view call) -> bool {
      if (SUCCEEDED(result)) [[likely]] {
        return true;
      }

      fail(call, dakt::format("0x{:08X}", static_cast<uint32t>(result)));
      return false;
    }

    /// @brief Like @ref check for something that has no result code
    auto require(bool condition, dakt::string_view what) -> bool {
      if (!condition) {
        fail(what, dakt::format("error {}", ::GetLastError()));
      }

      return condition;
    }

    [[nodiscard]] auto failures() const noexcept -> usize { return m_failures; }

  private:
    dakt::vector<dakt::string_view> m_calls;
    usize                           m_failures = 0U;

    void                            fail(dakt::string_view call, const dakt::string& reason) {
      m_failures += 1U;

      // Most calls are made in every frame
      if (!dakt::ranges::contains(m_calls, call)) {
        m_calls.push_back(call);
        dakt::cerr << "FAILED: " << call << ": " << reason << '\n';
      }
    }
};

} // namespace demo

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TOOLS_DEMO_D3D9_WINDOW_REPORT_HXX
