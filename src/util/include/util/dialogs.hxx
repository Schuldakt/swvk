/// @file dialogs.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Keeps the C++ run-time library from opening message boxes
/// @version 0.1
/// @date 2026-12-26

#ifndef SWVK_UTIL_DIALOGS_HXX
#define SWVK_UTIL_DIALOGS_HXX

#include <core/config>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace util {

/// @brief Sends what the run-time library reports to the standard error stream, if that is wanted
///
/// Does nothing unless the environment variable @c SWVK_NO_DIALOGS is 1. A failed assertion or a
/// call of @c abort otherwise opens a message box in debug builds, and a test that nobody watches
/// waits forever. With the variable the message is written, and the process ends.
///
/// The run-time library is linked statically, so this only affects the program or DLL that calls
/// it.
void disableDialogs() noexcept;

} // namespace util

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_DIALOGS_HXX
