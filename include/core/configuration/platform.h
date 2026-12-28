/// @file platform.h
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Robust platform and architecture detection and configuration for DaktLib.
/// @version 0.1
/// @date 2026-06-01
#ifndef DAKTLIB_CONFIGURATION_PLATFORM_H
#define DAKTLIB_CONFIGURATION_PLATFORM_H

#include <core/configuration/compiler.h>

#ifndef DAKTLIB_HAS_NO_PRAGMA_SYSTEM_HEADER
  #pragma GCC system_header
#endif

// *** Architecture Detection ***
// Every macro below is always defined, to 0 or 1. Test them with #if.

// x86, 32 or 64 bit. ARM64EC presents itself as x86-64 to the preprocessor but
// is ARM64 code, so it is excluded here and counted as ARM64 below.
#if (defined(__x86_64__) && !defined(__arm64ec__)) \
  || (defined(_M_X64) && !defined(_M_ARM64EC))     \
  || defined(__i386__)                             \
  || defined(_M_IX86)                              \
  || defined(__e2k__)
  #define DAKTLIB_ARCH_X86 1
#else
  #define DAKTLIB_ARCH_X86 0
#endif

#if DAKTLIB_ARCH_X86 && (defined(__x86_64__) || defined(_M_X64) || defined(__e2k__))
  #define DAKTLIB_ARCH_X86_64 1
#else
  #define DAKTLIB_ARCH_X86_64 0
#endif

#if !DAKTLIB_ARCH_X86 \
  && (defined(__aarch64__) || defined(__arm64ec__) || defined(_M_ARM64) || defined(_M_ARM64EC))
  #define DAKTLIB_ARCH_ARM64 1
#else
  #define DAKTLIB_ARCH_ARM64 0
#endif

// ARM, 32 or 64 bit.
#if DAKTLIB_ARCH_ARM64 || (!DAKTLIB_ARCH_X86 && (defined(__arm__) || defined(_M_ARM) || defined(__ARM_ARCH)))
  #define DAKTLIB_ARCH_ARM 1
#else
  #define DAKTLIB_ARCH_ARM 0
#endif

// *** Instruction Set Detection ***
// Each x86 level implies the ones below it.

#if defined(__AVX2__) || defined(DAKTLIB_FORCE_AVX2)
  #define DAKTLIB_ARCH_AVX2 1
#else
  #define DAKTLIB_ARCH_AVX2 0
#endif

#if DAKTLIB_ARCH_AVX2 || defined(__AVX__) || defined(DAKTLIB_FORCE_AVX)
  #define DAKTLIB_ARCH_AVX 1
#else
  #define DAKTLIB_ARCH_AVX 0
#endif

#if DAKTLIB_ARCH_AVX || defined(__SSE4_2__) || defined(DAKTLIB_FORCE_SSE42)
  #define DAKTLIB_ARCH_SSE42 1
#else
  #define DAKTLIB_ARCH_SSE42 0
#endif

#if DAKTLIB_ARCH_SSE42 || defined(__SSE4_1__) || defined(DAKTLIB_FORCE_SSE41)
  #define DAKTLIB_ARCH_SSE41 1
#else
  #define DAKTLIB_ARCH_SSE41 0
#endif

#if DAKTLIB_ARCH_SSE41 || defined(__SSSE3__) || defined(DAKTLIB_FORCE_SSSE3)
  #define DAKTLIB_ARCH_SSSE3 1
#else
  #define DAKTLIB_ARCH_SSSE3 0
#endif

#if DAKTLIB_ARCH_SSSE3 || defined(__SSE3__) || defined(DAKTLIB_FORCE_SSE3)
  #define DAKTLIB_ARCH_SSE3 1
#else
  #define DAKTLIB_ARCH_SSE3 0
#endif

// SSE2 is part of the x86-64 baseline, so it is on there whatever the flags say.
#if DAKTLIB_ARCH_SSE3 || defined(__SSE2__) || defined(DAKTLIB_FORCE_SSE2) || DAKTLIB_ARCH_X86_64 || defined(_M_IX86_FP)
  #define DAKTLIB_ARCH_SSE2 1
#else
  #define DAKTLIB_ARCH_SSE2 0
#endif

#if DAKTLIB_ARCH_SSE2 || defined(__SSE__) || defined(DAKTLIB_FORCE_SSE)
  #define DAKTLIB_ARCH_SSE 1
#else
  #define DAKTLIB_ARCH_SSE 0
#endif

#if (DAKTLIB_ARCH_ARM && defined(__ARM_ARCH) && (__ARM_ARCH >= 8)) || defined(DAKTLIB_FORCE_NEON)
  #define DAKTLIB_ARCH_ARMV8 1
#else
  #define DAKTLIB_ARCH_ARMV8 0
#endif

#if DAKTLIB_ARCH_ARMV8 || defined(__ARM_NEON) || defined(DAKTLIB_FORCE_NEON)
  #define DAKTLIB_ARCH_NEON 1
#else
  #define DAKTLIB_ARCH_NEON 0
#endif

// Global SIMD flag. Must stay below the SSE and NEON detection it reads.
#if DAKTLIB_ARCH_SSE || DAKTLIB_ARCH_NEON
  #define DAKTLIB_ARCH_SIMD 1
#else
  #define DAKTLIB_ARCH_SIMD 0
#endif

// *** Platform Detection ***

#ifdef __APPLE__
  #define DAKTLIB_PLATFORM_APPLE 1
#else
  #define DAKTLIB_PLATFORM_APPLE 0
#endif

#ifdef _WIN32
  #define DAKTLIB_PLATFORM_WINDOWS 1
#else
  #define DAKTLIB_PLATFORM_WINDOWS 0
#endif

#ifdef __linux__
  #define DAKTLIB_PLATFORM_LINUX 1
#else
  #define DAKTLIB_PLATFORM_LINUX 0
#endif

#ifdef __unix__
  #define DAKTLIB_PLATFORM_UNIX 1
#else
  #define DAKTLIB_PLATFORM_UNIX 0
#endif

// *** Data Model (32-bit vs 64-bit) ***

#ifdef __wasm__
  #define DAKTLIB_ARCH_MODEL_WASM 1
#else
  #define DAKTLIB_ARCH_MODEL_WASM 0
#endif

// 64-bit Windows is LLP64, so __LP64__ is not set there: _WIN64 and the
// architecture macros cover it.
#if defined(__LP64__) || defined(_WIN64) || DAKTLIB_ARCH_X86_64 || DAKTLIB_ARCH_ARM64 || defined(__ppc64__)
  #define DAKTLIB_ARCH_MODEL_64 1
  #define DAKTLIB_ARCH_MODEL_32 0
#else
  #define DAKTLIB_ARCH_MODEL_64 0
  #define DAKTLIB_ARCH_MODEL_32 1
#endif

#if !DAKTLIB_ARCH_MODEL_64 && !DAKTLIB_ARCH_MODEL_32 && !DAKTLIB_ARCH_MODEL_WASM && !DAKTLIB_COMPILER_UNKNOWN
  #error "DAKTLIB Data Model undefined, your compiler may not be supported. Define DAKTLIB_ARCH_MODEL_32 1 to ignore."
#endif

// _BitScanForward and _BitScanReverse, which only MSVC on x86 provides.
#if defined(DAKTLIB_FORCE_INTRINSICS) && DAKTLIB_PLATFORM_WINDOWS && DAKTLIB_COMPILER_MSVC14 && DAKTLIB_ARCH_X86
  #define DAKTLIB_HAS_BITSCAN_WINDOWS 1
#else
  #define DAKTLIB_HAS_BITSCAN_WINDOWS 0
#endif

#endif // DAKTLIB_CONFIGURATION_PLATFORM_H
