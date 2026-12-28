/// @file luid.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Adapter LUID lookup
/// @version 0.1
/// @date 2026-12-24

#ifndef SWVK_UTIL_LUID_HXX
#define SWVK_UTIL_LUID_HXX

#include <core/config>

#include <com/include.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// @brief Retrieves an adapter LUID
///
/// Note that this only works reliably within the module this function was compiled into.
/// @param [in] adapter The adapter index
/// @returns LUID an LUID for that adapter
[[nodiscard]] auto getAdapterLUID(UINT adapter) -> LUID;

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_UTIL_LUID_HXX