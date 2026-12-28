/// @file guid.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief GUID formatting and bookkeeping for unsupported interface queries
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_COM_GUID_HXX
#define SWVK_COM_GUID_HXX

#include <core/config>

#include <ostream>

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Checks whether an unknown GUID should be logged
///
/// Each pair of GUIDs is reported once, and only if warnings are logged at all.
/// @param objectGuid GUID of the object that QueryInterface is called on
/// @param requestedGuid Requested unsupported GUID
/// @returns @c true if the error should be logged
[[nodiscard]] auto logQueryInterfaceError(REFIID objectGuid, REFIID requestedGuid) -> bool;

DAKTLIB_END_NAMESPACE_SWVK

/// @brief Writes a GUID as xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx, in lower case
///
/// Declared in the global namespace, where @c GUID lives, so that it is found from any namespace.
auto operator<<(dakt::ostream& os, REFIID guid) -> dakt::ostream&;

#endif // SWVK_COM_GUID_HXX
