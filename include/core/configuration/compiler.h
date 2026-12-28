/// @file compiler.h
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Robust compiler detection and configuration for DaktLib.
/// @version 0.1
/// @date 2026-06-01
#ifndef DAKTLIB_CONFIGURATION_COMPILER_H
#define DAKTLIB_CONFIGURATION_COMPILER_H

#ifndef DAKTLIB_HAS_NO_PRAGMA_SYSTEM_HEADER
  #pragma GCC system_header
#endif

// *** Compiler Detection ***

#ifdef __clang__
  #define DAKTLIB_COMPILER_CLANG 1
#else
  #define DAKTLIB_COMPILER_CLANG 0
#endif

#if defined(_MSC_VER) && !defined(__clang__)
  #define DAKTLIB_COMPILER_MSVC 1
#else
  #define DAKTLIB_COMPILER_MSVC 0
#endif

#if (defined(__GNUC__) || defined(__MINGW32__)) && !defined(__clang__)
  #define DAKTLIB_COMPILER_GCC 1
#else
  #define DAKTLIB_COMPILER_GCC 0
#endif

#if !DAKTLIB_COMPILER_CLANG && !DAKTLIB_COMPILER_MSVC && !DAKTLIB_COMPILER_GCC
  #define DAKTLIB_COMPILER_UNKNOWN 1
#else
  #define DAKTLIB_COMPILER_UNKNOWN 0
#endif

// *** Compiler Version Detection ***

// --- MSVC ---
#if DAKTLIB_COMPILER_MSVC && (_MSC_VER >= 1930)
  #define DAKTLIB_COMPILER_MSVC17 1
#else
  #define DAKTLIB_COMPILER_MSVC17 0
#endif

#if DAKTLIB_COMPILER_MSVC17 || (DAKTLIB_COMPILER_MSVC && _MSC_VER >= 1920)
  #define DAKTLIB_COMPILER_MSVC16 1
#else
  #define DAKTLIB_COMPILER_MSVC16 0
#endif

#if DAKTLIB_COMPILER_MSVC16 || (DAKTLIB_COMPILER_MSVC && _MSC_VER >= 1910)
  #define DAKTLIB_COMPILER_MSVC15 1
#else
  #define DAKTLIB_COMPILER_MSVC15 0
#endif

#if DAKTLIB_COMPILER_MSVC15 || (DAKTLIB_COMPILER_MSVC && _MSC_VER >= 1900)
  #define DAKTLIB_COMPILER_MSVC14 1
#else
  #define DAKTLIB_COMPILER_MSVC14 0
#endif

#if DAKTLIB_COMPILER_MSVC14 || (DAKTLIB_COMPILER_MSVC && _MSC_VER >= 1800)
  #define DAKTLIB_COMPILER_MSVC12 1
#else
  #define DAKTLIB_COMPILER_MSVC12 0
#endif

// --- GCC ---
#if DAKTLIB_COMPILER_GCC && (__GNUC__ >= 14)
  #define DAKTLIB_COMPILER_GCC14 1
#else
  #define DAKTLIB_COMPILER_GCC14 0
#endif

#if DAKTLIB_COMPILER_GCC14 || (DAKTLIB_COMPILER_GCC && __GNUC__ >= 13)
  #define DAKTLIB_COMPILER_GCC13 1
#else
  #define DAKTLIB_COMPILER_GCC13 0
#endif

#if DAKTLIB_COMPILER_GCC13 || (DAKTLIB_COMPILER_GCC && __GNUC__ >= 12)
  #define DAKTLIB_COMPILER_GCC12 1
#else
  #define DAKTLIB_COMPILER_GCC12 0
#endif

#if DAKTLIB_COMPILER_GCC12 || (DAKTLIB_COMPILER_GCC && __GNUC__ >= 11)
  #define DAKTLIB_COMPILER_GCC11 1
#else
  #define DAKTLIB_COMPILER_GCC11 0
#endif

#if DAKTLIB_COMPILER_GCC11 || (DAKTLIB_COMPILER_GCC && __GNUC__ >= 10)
  #define DAKTLIB_COMPILER_GCC10 1
#else
  #define DAKTLIB_COMPILER_GCC10 0
#endif

#if DAKTLIB_COMPILER_GCC10 || (DAKTLIB_COMPILER_GCC && __GNUC__ >= 9)
  #define DAKTLIB_COMPILER_GCC9 1
#else
  #define DAKTLIB_COMPILER_GCC9 0
#endif

#if DAKTLIB_COMPILER_GCC9 || (DAKTLIB_COMPILER_GCC && __GNUC__ >= 8)
  #define DAKTLIB_COMPILER_GCC8 1
#else
  #define DAKTLIB_COMPILER_GCC8 0
#endif

#if DAKTLIB_COMPILER_GCC8 || (DAKTLIB_COMPILER_GCC && __GNUC__ >= 7)
  #define DAKTLIB_COMPILER_GCC7 1
#else
  #define DAKTLIB_COMPILER_GCC7 0
#endif

#if DAKTLIB_COMPILER_GCC7 || (DAKTLIB_COMPILER_GCC && __GNUC__ >= 6)
  #define DAKTLIB_COMPILER_GCC6 1
#else
  #define DAKTLIB_COMPILER_GCC6 0
#endif

#if DAKTLIB_COMPILER_GCC6 || (DAKTLIB_COMPILER_GCC && __GNUC__ >= 5)
  #define DAKTLIB_COMPILER_GCC5 1
#else
  #define DAKTLIB_COMPILER_GCC5 0
#endif

#if DAKTLIB_COMPILER_GCC5 || (DAKTLIB_COMPILER_GCC && __GNUC__ == 4 && __GNUC_MINOR__ >= 6)
  #define DAKTLIB_COMPILER_GCC46 1
#else
  #define DAKTLIB_COMPILER_GCC46 0
#endif

// --- Clang (Simplified Version Logic Example) ---
#if DAKTLIB_COMPILER_CLANG && !defined(__apple_build_version__) && (__clang_major__ >= 22)
  #define DAKTLIB_COMPILER_CLANG22 1
#else
  #define DAKTLIB_COMPILER_CLANG22 0
#endif

#if DAKTLIB_COMPILER_CLANG22 || (DAKTLIB_COMPILER_CLANG && !defined(__apple_build_version__) && __clang_major__ >= 21)
  #define DAKTLIB_COMPILER_CLANG21 1
#else
  #define DAKTLIB_COMPILER_CLANG21 0
#endif

#endif // DAKTLIB_CONFIGURATION_COMPILER_H
