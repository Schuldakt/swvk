/// @file crash.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Makes a test program that dies say where, and leave a minidump
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_TESTS_SUPPORT_CRASH_HXX
#define SWVK_TESTS_SUPPORT_CRASH_HXX

#include <core/config>

#include <array>
#include <atomic>
#include <bit>
#include <csignal>
#include <exception>
#include <format>
#include <string>
#include <string_view>

#include <com/include.hxx>
#include <crtdbg.h>
#include <dbghelp.h>
#include <errhandlingapi.h>
#include <excpt.h>
#include <minidumpapiset.h>
#include <util/thread.hxx>

#pragma comment(lib, "dbghelp.lib")

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Reports of crashes
///
/// A program that is started by Git Bash inherits an error mode in which Windows neither records
/// a crash nor writes a dump, and what is still in the buffer of the standard output is lost. So
/// the program reports a crash itself: the reason, the address, the stack of the thread and the
/// name of the minidump, which is next to the program. The dump has the stacks of all threads:
///
///     cdb -z <file>.dmp -c ".ecxr; kn; ~*kn; q"
///
/// Damage to the heap and other errors that end a process at once never get here. For those the
/// error mode is reset, so that Windows writes a dump to %LOCALAPPDATA%\\CrashDumps.
namespace test::crash {

namespace detail {

/// Exit code of @c abort
inline constexpr UINT kAbortCode     = 3U;
/// Code of a C++ exception that nobody catches
inline constexpr DWORD kCxxException = 0xE06D7363U;

/// @brief Writes a line to the standard error stream, past the buffers of the run-time library
inline void writeLine(dakt::string_view text) noexcept {
  constexpr dakt::string_view kEnd  = "\r\n";
  HANDLE                      hFile = ::GetStdHandle(STD_ERROR_HANDLE);

  for (const dakt::string_view Part : {text, kEnd}) {
    DWORD written = 0U;
    ::WriteFile(hFile, Part.data(), static_cast<DWORD>(Part.size()), &written, nullptr);
  }
}

/// @brief Path of a loaded module, or of the program for null
[[nodiscard]] inline auto modulePath(HMODULE module) -> dakt::string {
  constexpr DWORD kMaxPath = 1'024U;
  dakt::string    path(kMaxPath, '\0');
  path.resize(::GetModuleFileNameA(module, path.data(), kMaxPath));
  return path;
}

/// @returns "module+offset", which is the same in every run
[[nodiscard]] inline auto describeModule(uint64t address) -> dakt::string {
  constexpr DWORD kFlags =
    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
  HMODULE Module = nullptr;

  if (::GetModuleHandleExA(kFlags, dakt::bit_cast<const char*>(address), &Module) == 0) {
    return "no module";
  }

  const dakt::string Path = modulePath(Module);
  return dakt::format(
    "{}+0x{:x}", Path.substr(Path.rfind('\\') + 1U), address - dakt::bit_cast<uint64t>(Module));
}

/// @returns Function, file and line of an address, as far as there are symbols
[[nodiscard]] inline auto describeAddress(HANDLE process, uint64t address) -> dakt::string {
  constexpr usize kMaxName = 512U;

  // The name goes on after the end of the structure
  struct Symbol {
      SYMBOL_INFO                 info{};
      dakt::array<char, kMaxName> rest{};
  };

  dakt::string result = describeModule(address);
  Symbol       symbol;
  symbol.info.SizeOfStruct = sizeof(SYMBOL_INFO);
  symbol.info.MaxNameLen   = ULONG{kMaxName};

  if (DWORD64 offset = 0U; ::SymFromAddr(process, address, &offset, &symbol.info) != 0) {
    result += dakt::format("  {}+0x{:x}", &symbol.info.Name[0U], offset);
  }

  IMAGEHLP_LINE64 line{};
  line.SizeOfStruct = sizeof(IMAGEHLP_LINE64);

  if (DWORD column = 0U; ::SymGetLineFromAddr64(process, address, &column, &line) != 0) {
    result += dakt::format("  {}:{}", line.FileName, line.LineNumber);
  }

  return result;
}

/// @brief Writes the stack that led to a context of the calling thread
inline void writeStack(CONTEXT context) {
  constexpr uint32t kMaxFrames = 64U;

  HANDLE            hProcess   = ::GetCurrentProcess();
  ::SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
  ::SymInitialize(hProcess, nullptr, TRUE);

  STACKFRAME64 frame{};
  frame.AddrPC.Offset    = context.Rip;
  frame.AddrPC.Mode      = AddrModeFlat;
  frame.AddrFrame.Offset = context.Rbp;
  frame.AddrFrame.Mode   = AddrModeFlat;
  frame.AddrStack.Offset = context.Rsp;
  frame.AddrStack.Mode   = AddrModeFlat;

  for (uint32t i = 0U; i < kMaxFrames; i++) {
    if (::StackWalk64(IMAGE_FILE_MACHINE_AMD64,
                      hProcess,
                      ::GetCurrentThread(),
                      &frame,
                      &context,
                      nullptr,
                      &::SymFunctionTableAccess64,
                      &::SymGetModuleBase64,
                      nullptr)
        == 0
        || frame.AddrPC.Offset
        == 0U) {
      break;
    }

    // A return address belongs to the line after the call
    const uint64t Address = frame.AddrPC.Offset - (i == 0U ? 0U : 1U);
    writeLine(dakt::format("  #{:<2} {}", i, describeAddress(hProcess, Address)));
  }
}

inline void writeDump(EXCEPTION_POINTERS* exception) {
  constexpr auto kType = dakt::bit_cast<MINIDUMP_TYPE>(
    MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithUnloadedModules);

  const dakt::string Path = dakt::format("{}.{}.dmp", modulePath(nullptr), ::GetCurrentProcessId());
  HANDLE             hFile = ::CreateFileA(
    Path.c_str(), GENERIC_WRITE, 0U, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

  if (hFile == INVALID_HANDLE_VALUE) {
    writeLine(dakt::format("cannot create the minidump {}: error {}", Path, ::GetLastError()));
    return;
  }

  MINIDUMP_EXCEPTION_INFORMATION info{};
  info.ThreadId          = ::GetCurrentThreadId();
  info.ExceptionPointers = exception;

  const BOOL bWritten    = ::MiniDumpWriteDump(
    ::GetCurrentProcess(), ::GetCurrentProcessId(), hFile, kType, &info, nullptr, nullptr);
  writeLine(bWritten != 0 ? dakt::format("minidump: {}", Path)
                          : dakt::format("no minidump: error 0x{:x}", ::GetLastError()));
  ::CloseHandle(hFile);
}

/// @returns The name that the calling thread was given
[[nodiscard]] inline auto threadName() -> dakt::string {
  PWSTR        Name = nullptr;
  dakt::string result;

  if (SUCCEEDED(::GetThreadDescription(::GetCurrentThread(), &Name)) && Name != nullptr) {
    for (const wchar_t wcLetter : dakt::wstring_view(Name)) {
      result.push_back(static_cast<char>(wcLetter));
    }

    ::LocalFree(Name);
  }

  return result.empty() ? "no name" : result;
}

/// @returns The thread that reports a crash, or 0
[[nodiscard]] inline auto reporter() noexcept -> dakt::atomic<uint32t>& {
  static dakt::atomic<uint32t> instance = {0U};
  return instance;
}

/// @brief Reports the first crash. Any other thread that crashes meanwhile has to wait.
/// @param exception The exception and the state of the calling thread
/// @param reason What happened
inline void report(EXCEPTION_POINTERS* exception, dakt::string_view reason) noexcept {
  uint32t       expected = 0U;
  const uint32t Self     = this_thread::getId();

  if (!reporter().compare_exchange_strong(expected, Self)) {
    if (expected == Self) {
      // The report itself crashed
      ::TerminateProcess(::GetCurrentProcess(), kAbortCode);
    }

    ::Sleep(INFINITE);
  }

  // Without memory first, which may be what is broken
  writeLine("CRASH:");
  writeLine(reason);

  try {
    const EXCEPTION_RECORD& record = *exception->ExceptionRecord;

    writeLine(dakt::format("code 0x{:08x}, thread {} ({}), process {}",
                           record.ExceptionCode,
                           Self,
                           threadName(),
                           ::GetCurrentProcessId()));

    if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
      // Reads are 0, writes 1 and code that is not executable 8
      writeLine(dakt::format("access of type {} to address 0x{:x}",
                             record.ExceptionInformation[0U],
                             record.ExceptionInformation[1U]));
    }

    writeDump(exception);
    writeStack(*exception->ContextRecord);
  } catch (...) {
    writeLine("the report is not complete");
  }
}

inline auto WINAPI onException(EXCEPTION_POINTERS* exception) noexcept -> LONG {
  report(exception,
         exception->ExceptionRecord->ExceptionCode == kCxxException
           ? "a C++ exception that nobody catches"
           : "an exception of the processor or the system");

  // Ends the process with the code of the exception
  return EXCEPTION_EXECUTE_HANDLER;
}

/// @brief Writes the text of the exception that is being handled, if there is one
inline void writeCurrentException() noexcept {
  const dakt::exception_ptr Current = dakt::current_exception();

  if (Current == nullptr) {
    return;
  }

  writeLine("While handling this exception:");

  try {
    dakt::rethrow_exception(Current);
  } catch (const dakt::exception& error) {
    writeLine(error.what());
  } catch (...) {
    writeLine("not a standard exception");
  }
}

/// @c abort gets here, and with that @c terminate and calls of pure virtual functions, no matter
/// on which thread
inline void onAbort(int /*signal*/) {
  CONTEXT context{};
  ::RtlCaptureContext(&context);

  EXCEPTION_RECORD record{};
  record.ExceptionCode    = STATUS_FATAL_APP_EXIT;
  record.ExceptionAddress = dakt::bit_cast<void*>(context.Rip);

  EXCEPTION_POINTERS exception{.ExceptionRecord = &record, .ContextRecord = &context};
  writeCurrentException();
  report(&exception, "abort() or terminate() was called");
  ::TerminateProcess(::GetCurrentProcess(), kAbortCode);
}

} // namespace detail

/// @brief Waits for the end of the program if another thread has crashed
///
/// Otherwise the program could end without an error while that thread writes its report.
inline void holdWhileReporting() noexcept {
  if (detail::reporter().load() != 0U) {
    ::Sleep(INFINITE);
  }
}

/// @brief Reports crashes from here on, and never opens a message box
///
/// A failed assertion of the debug run-time library, such as a vector index out of range, would
/// otherwise open a message box and block the test until somebody closes it. The release run-time
/// library has no such reports: the functions are macros there that ignore their arguments.
///
/// This is for the run-time library of the program. A DLL has its own, see @c SWVK_NO_DIALOGS.
inline void install() noexcept {
  for ([[maybe_unused]] const int iReportType : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
    _CrtSetReportMode(iReportType, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(iReportType, _CRTDBG_FILE_STDERR);
  }

  // For a d3d9.dll that the test loads, see util::disableDialogs()
  ::SetEnvironmentVariableA("SWVK_NO_DIALOGS", "1");

  ::SetErrorMode(SEM_FAILCRITICALERRORS);
  ::SetUnhandledExceptionFilter(&detail::onException);
  static_cast<void>(dakt::signal(SIGABRT, &detail::onAbort));
}

} // namespace test::crash

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_CRASH_HXX
