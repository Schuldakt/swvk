/// @file types.h
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief
/// @version 0.1
/// @date 2026-06-03
#ifndef DAKTLIB_CONFIGURATION_TYPES_H
#define DAKTLIB_CONFIGURATION_TYPES_H

#include <cstddef>
#include <cstdint>

#ifndef DAKTLIB_HAS_NO_PRAGMA_SYSTEM_HEADER
  #pragma GCC system_header
#endif

using int8t   = int8_t;
using int16t  = int16_t;
using int32t  = int32_t;
using int64t  = int64_t;

using uint8t  = uint8_t;
using uint16t = uint16_t;
using uint32t = uint32_t;
using uint64t = uint64_t;

#ifdef __SIZEOF_INT128__
using int128t  = __int128_t;
using uint128t = __uint128_t;
#endif

using uintmaxt  = uintmax_t;
using intmaxt   = intmax_t;

using uintptrt  = uintptr_t;
using intptrt   = intptr_t;

using ileast8t  = int_least8_t;
using ileast16t = int_least16_t;
using ileast32t = int_least32_t;
using ileast64t = int_least64_t;

using uleast8t  = uint_least8_t;
using uleast16t = uint_least16_t;
using uleast32t = uint_least32_t;
using uleast64t = uint_least64_t;

using ifast8t   = int_fast8_t;
using ifast16t  = int_fast16_t;
using ifast32t  = int_fast32_t;
using ifast64t  = int_fast64_t;

using ufast8t   = uint_fast8_t;
using ufast16t  = uint_fast16_t;
using ufast32t  = uint_fast32_t;
using ufast64t  = uint_fast64_t;

using usize     = size_t;
using ptrdifft  = ptrdiff_t;

#endif // DAKTLIB_CONFIGURATION_TYPES_H
