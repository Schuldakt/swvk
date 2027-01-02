# Looks for a local checkout of NVIDIA's DLSS SDK (NGX), which DLAA needs. The SDK is not a part of
# this repository and must not become one, see docs/DLAA_NGX_DESIGN.md. Without it everything builds
# as if this file did not exist.
#
# Input:
#
#   SWVK_ENABLE_NGX   OFF ignores an SDK that is there, for builds without any code of NVIDIA
#   SWVK_NGX_SDK_DIR  The checkout. Taken from the environment variable of the same name if it is
#                     empty, and then from NVIDIADLSS in the source directory.
#
# Result:
#
#   SWVK_HAVE_NGX     Whether the SDK can be used
#   SWVK_NGX_DLL_DIR  Directory with the nvngx_dlss.dll of the SDK, for local tests only. Empty if it
#                     is not there. Never install or package it.
#   swvk-ngx          Headers, static library and the system libraries that it needs. Only exists if
#                     SWVK_HAVE_NGX is ON.

include_guard(GLOBAL)

option(SWVK_ENABLE_NGX "Build DLAA if NVIDIA's DLSS SDK is found" ON)

# An empty value is looked up again each time, so an SDK that is added later is found
if(NOT SWVK_NGX_SDK_DIR)
  set(_swvk_ngx_default "")

  if(NOT "$ENV{SWVK_NGX_SDK_DIR}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{SWVK_NGX_SDK_DIR}" _swvk_ngx_default)
  elseif(IS_DIRECTORY "${CMAKE_SOURCE_DIR}/NVIDIADLSS")
    set(_swvk_ngx_default "${CMAKE_SOURCE_DIR}/NVIDIADLSS")
  endif()

  set(SWVK_NGX_SDK_DIR
      "${_swvk_ngx_default}"
      CACHE PATH "Local checkout of NVIDIA's DLSS SDK" FORCE)
  unset(_swvk_ngx_default)
endif()

set(SWVK_HAVE_NGX OFF)
set(SWVK_NGX_DLL_DIR "")

# The reason why there is no DLAA, empty if there is none
set(_swvk_ngx_problem "")

# The libraries for the static run-time library, which the whole project uses. Those in x64/ are for
# Visual Studio 2015 and later. "s" is /MT and "s_dbg" is /MTd.
set(_swvk_ngx_lib_dir "${SWVK_NGX_SDK_DIR}/lib/Windows_x86_64")
set(_swvk_ngx_release "${_swvk_ngx_lib_dir}/x64/nvsdk_ngx_s.lib")
set(_swvk_ngx_debug "${_swvk_ngx_lib_dir}/x64/nvsdk_ngx_s_dbg.lib")

if(NOT SWVK_ENABLE_NGX)
  set(_swvk_ngx_problem "SWVK_ENABLE_NGX is OFF")
elseif(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(_swvk_ngx_problem "only for 64-bit Windows")
elseif(NOT MSVC AND NOT CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
  set(_swvk_ngx_problem "needs Microsoft's C++ library")
elseif(NOT SWVK_NGX_SDK_DIR)
  set(_swvk_ngx_problem "no DLSS SDK, set SWVK_NGX_SDK_DIR to use one")
else()
  foreach(
    _swvk_ngx_file IN
    ITEMS "${SWVK_NGX_SDK_DIR}/include/nvsdk_ngx_defs.h"
          "${SWVK_NGX_SDK_DIR}/include/nvsdk_ngx_defs_vk.h"
          "${SWVK_NGX_SDK_DIR}/include/nvsdk_ngx_params.h"
          "${SWVK_NGX_SDK_DIR}/include/nvsdk_ngx_vk.h"
          "${SWVK_NGX_SDK_DIR}/include/nvsdk_ngx_helpers_vk.h"
          "${_swvk_ngx_release}"
          "${_swvk_ngx_debug}")
    if(NOT EXISTS "${_swvk_ngx_file}")
      set(_swvk_ngx_problem "${_swvk_ngx_file} is missing")
      break()
    endif()
  endforeach()
  unset(_swvk_ngx_file)
endif()

if(_swvk_ngx_problem STREQUAL "")
  set(SWVK_HAVE_NGX ON)

  add_library(swvk-ngx INTERFACE)

  # SYSTEM keeps the diagnostics of the headers out of the build and out of clang-tidy
  target_include_directories(swvk-ngx SYSTEM INTERFACE "${SWVK_NGX_SDK_DIR}/include")
  target_link_libraries(
    swvk-ngx INTERFACE "$<IF:$<CONFIG:Debug>,${_swvk_ngx_debug},${_swvk_ngx_release}>" advapi32
                       user32)

  # The release DLL. The one in dev/ draws a watermark, but has the overlays for debugging.
  if(EXISTS "${_swvk_ngx_lib_dir}/rel/nvngx_dlss.dll")
    set(SWVK_NGX_DLL_DIR "${_swvk_ngx_lib_dir}/rel")
  endif()

  message(STATUS "DLAA: on, with the DLSS SDK in ${SWVK_NGX_SDK_DIR}")
else()
  message(STATUS "DLAA: off (${_swvk_ngx_problem})")
endif()

unset(_swvk_ngx_problem)
unset(_swvk_ngx_lib_dir)
unset(_swvk_ngx_release)
unset(_swvk_ngx_debug)
