/// @file run_again.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Lets a test run itself again in another process, which may crash
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_SUPPORT_RUN_AGAIN_HXX
#define SWVK_TESTS_SUPPORT_RUN_AGAIN_HXX

#include <core/config>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <com/include.hxx>
#include <util/env.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test {

/// @brief What became of the program
struct Outcome {
    bool         ended    = false;
    DWORD        exitCode = 0U;
    dakt::string output;
};

/// @brief Runs this program again, with an environment variable that tells it what to do
/// @param variable Name of the variable
/// @param value Its value. Also a part of the name of the file that the output goes to.
[[nodiscard]] inline auto runAgain(const char* variable, const char* value) -> Outcome {
  // Far more than it takes. A message box waits forever.
  constexpr DWORD              kTimeout = 120'000U;

  const dakt::filesystem::path Log =
    dakt::filesystem::path(env::getExePath() + "." + value + ".txt");
  SECURITY_ATTRIBUTES security{};
  security.nLength        = sizeof(security);
  security.bInheritHandle = TRUE;

  HANDLE hFile            = ::CreateFileW(
    Log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security, CREATE_ALWAYS, 0U, nullptr);

  STARTUPINFOW startup{};
  startup.cb         = sizeof(startup);
  startup.dwFlags    = STARTF_USESTDHANDLES;
  startup.hStdError  = hFile;
  startup.hStdOutput = hFile;

  PROCESS_INFORMATION process{};
  Outcome             result;
  dakt::wstring       command = dakt::filesystem::path(env::getExePath()).wstring();
  command                     = L'"' + command + L'"';

  ::SetEnvironmentVariableA(variable, value);
  const bool bStarted =
    ::CreateProcessW(
      nullptr, command.data(), nullptr, nullptr, TRUE, 0U, nullptr, nullptr, &startup, &process)
    != 0;
  ::SetEnvironmentVariableA(variable, nullptr);
  ::CloseHandle(hFile);

  if (!bStarted) {
    return result;
  }

  result.ended = ::WaitForSingleObject(process.hProcess, kTimeout) == WAIT_OBJECT_0;

  if (!result.ended) {
    ::TerminateProcess(process.hProcess, EXIT_FAILURE);
    ::WaitForSingleObject(process.hProcess, INFINITE);
  }

  ::GetExitCodeProcess(process.hProcess, &result.exitCode);
  ::CloseHandle(process.hThread);
  ::CloseHandle(process.hProcess);

  dakt::ifstream stream(Log);
  result.output.assign(dakt::istreambuf_iterator<char>(stream), {});
  return result;
}

} // namespace test

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_RUN_AGAIN_HXX
