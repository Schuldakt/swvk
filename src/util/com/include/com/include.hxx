/// @file include.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Windows and COM base headers with the compiler setup they need
/// @version 0.1
/// @date 2026-12-21

#ifndef SWVK_COM_INCLUDE_HXX
#define SWVK_COM_INCLUDE_HXX

#include <core/config>

// GCC and Clang complain about the COM interfaces not having virtual destructors
#if DAKTLIB_COMPILER_GCC || DAKTLIB_COMPILER_CLANG
  #pragma GCC diagnostic ignored "-Wnon-virtual-dtor"
#endif

// This header stands for the Windows headers: whoever includes it gets their declarations.
#define WIN32_LEAN_AND_MEAN
#include <unknwn.h>  // IWYU pragma: export
#include <windows.h> // IWYU pragma: export

// include-cleaner follows an export one level deep only, and windows.h declares next to nothing
// itself, so the headers behind it that declare what the project uses are exported here by name.
// IWYU pragma: begin_exports
#include <basetsd.h>
#include <fileapi.h>
#include <guiddef.h>
#include <handleapi.h>
#include <libloaderapi.h>
#include <minwinbase.h>
#include <minwindef.h>
#include <processenv.h>
#include <processthreadsapi.h>
#include <securitybaseapi.h>
#include <synchapi.h>
#include <sysinfoapi.h>
#include <unknwnbase.h>
#include <winbase.h>
#include <windef.h>
#include <winerror.h>
#include <wingdi.h>
#include <winnt.h>
#include <winuser.h>
// IWYU pragma: end_exports

#endif // SWVK_COM_INCLUDE_HXX