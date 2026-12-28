/// @file dialogs.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Keeps the C++ run-time library from opening message boxes
/// @version 0.1
/// @date 2026-12-26

#include <core/config>

#include <array>
#include <csignal>
#include <string_view>

#include <com/include.hxx>
#include <corecrt_startup.h>
#include <crtdbg.h>
#include <util/dialogs.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Ends the process like @c abort, but without telling Windows about it first
void onAbort(int /*signal*/) {
  constexpr dakt::string_view kMessage  = "SWVK: abort() has been called\r\n";
  constexpr UINT              kExitCode = 3U;

  DWORD                       written   = 0U;
  ::WriteFile(::GetStdHandle(STD_ERROR_HANDLE),
              kMessage.data(),
              static_cast<DWORD>(kMessage.size()),
              &written,
              nullptr);
  ::TerminateProcess(::GetCurrentProcess(), kExitCode);
}

} // namespace

void util::disableDialogs() noexcept {
  dakt::array<char, 2U> value{};

  if (::GetEnvironmentVariableA("SWVK_NO_DIALOGS", value.data(), static_cast<DWORD>(value.size()))
      != 1U
      || value.front()
      != '1') {
    return;
  }

  // Macros without any effect in release builds
  for ([[maybe_unused]] const int iReportType : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
    _CrtSetReportMode(iReportType, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(iReportType, _CRTDBG_FILE_STDERR);
  }

  // The assert macro does not look at that. It writes to the error stream in a console program, and
  // the run-time library of a DLL does not know what program it is in.
  _set_app_type(_crt_console_app);

  static_cast<void>(dakt::signal(SIGABRT, &onAbort));
}

DAKTLIB_END_NAMESPACE_SWVK
