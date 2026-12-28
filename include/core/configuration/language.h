/// @file language.h
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief
/// @version 0.1
/// @date 2026-06-04
#ifndef DAKTLIB_CONFIGURATION_LANGUAGE_H
#define DAKTLIB_CONFIGURATION_LANGUAGE_H

#include <core/configuration/compiler.h>
#include <core/configuration/platform.h>

#ifndef DAKTLIB_HAS_NO_PRAGMA_SYSTEM_HEADER
  #pragma GCC system_header
#endif

// *** Language Extension Support ***
// The compiler and architecture macros are always defined, so test their value.
#if defined(_MSC_EXTENSIONS) || DAKTLIB_COMPILER_CLANG || (DAKTLIB_COMPILER_GCC && DAKTLIB_ARCH_SIMD)
  #define DAKTLIB_LANG_EXT 1
#else
  #define DAKTLIB_LANG_EXT 0
#endif

// *** Resolve Active Standard Version ***
#ifdef _MSVC_LANG
  #define DAKTLIB_ACTIVE_CPP_VER _MSVC_LANG
#elifdef __cplusplus
  #define DAKTLIB_ACTIVE_CPP_VER __cplusplus
#else
  #define DAKTLIB_ACTIVE_CPP_VER 0L
#endif

// *** Standard Feature Macros ***
// DAKTLIB_LANG_CXXnn is 1 when the active standard is C++nn or newer.
#ifdef DAKTLIB_FORCE_CXX_UNKNOWN
  #define DAKTLIB_LANG_CXX23 0
  #define DAKTLIB_LANG_CXX20 0
  #define DAKTLIB_LANG_CXX17 0
  #define DAKTLIB_LANG_CXX14 0
  #define DAKTLIB_LANG_CXX11 0
  #define DAKTLIB_LANG_CXX03 0
  #define DAKTLIB_LANG_CXX98 0
#else

  // C++23
  #if DAKTLIB_ACTIVE_CPP_VER >= 202302L
    #define DAKTLIB_LANG_CXX23 1
  #else
    #define DAKTLIB_LANG_CXX23 0
  #endif

  // C++20
  #if DAKTLIB_ACTIVE_CPP_VER >= 202002L
    #define DAKTLIB_LANG_CXX20 1
  #else
    #define DAKTLIB_LANG_CXX20 0
  #endif

  // C++17
  #if DAKTLIB_ACTIVE_CPP_VER >= 201703L
    #define DAKTLIB_LANG_CXX17 1
  #else
    #define DAKTLIB_LANG_CXX17 0
  #endif

  // C++14
  #if DAKTLIB_ACTIVE_CPP_VER >= 201402L
    #define DAKTLIB_LANG_CXX14 1
  #else
    #define DAKTLIB_LANG_CXX14 0
  #endif

  // C++11
  #if DAKTLIB_ACTIVE_CPP_VER >= 201103L
    #define DAKTLIB_LANG_CXX11 1
  #else
    #define DAKTLIB_LANG_CXX11 0
  #endif

  // C++03 / C++98
  #if DAKTLIB_ACTIVE_CPP_VER >= 199711L
    #define DAKTLIB_LANG_CXX03 1
    #define DAKTLIB_LANG_CXX98 1
  #else
    #define DAKTLIB_LANG_CXX03 0
    #define DAKTLIB_LANG_CXX98 0
  #endif

#endif

#endif // DAKTLIB_CONFIGURATION_LANGUAGE_H
