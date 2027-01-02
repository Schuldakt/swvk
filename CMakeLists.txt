# swtor-vk SPDX-License-Identifier: Zlib
#
# Targets:
#

cmake_minimum_required(VERSION 4.4)

project(Swtor-Vk VERSION 2.0.0 LANGUAGES C CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The C and C++ run-time libraries are linked statically, so d3d9.dll needs no
# Visual C++
# redistributable. Tests and tools get the same ones, since they link the same
# objects.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(SWVK_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(SWVK_BUILD_TESTS "Build the unit tests" ${PROJECT_IS_TOP_LEVEL})
option(SWVK_BUILD_D3D9 "Build the Direct3D 9 frontend in src/d3d9" ON)

add_library(Swtor-Vk)

# Optional targets that regenerate and check the built-in shaders, if glslang is
# installed.
include(cmake/SwvkShaders.cmake)

# DLAA, if NVIDIA's DLSS SDK is there: the submodule NVIDIADLSS
include(cmake/SwvkNgx.cmake)

# Optimization when linking and with a profile, both off by default
include(cmake/SwvkOptimize.cmake)
swvk_optimize(Swtor-Vk)

# Third-party headers: SYSTEM keeps their diagnostics out of the build and out
# of clang-tidy.
add_subdirectory(include/vulkan SYSTEM)
add_subdirectory(include/spirv SYSTEM)

target_link_libraries(
  Swtor-Vk
  PUBLIC Vulkan::Headers SPIRV-Headers::SPIRV-Headers)

# DaktLib-Core, kept in-tree. Its headers are included as <core/...>, so the
# base directory is include/ and never include/core: a header named after a
# standard one would shadow it there.
target_sources(
  Swtor-Vk
  PUBLIC
  FILE_SET dakt_core_headers
    TYPE HEADERS
    BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include
    FILES
      include/core/config
      include/core/config_site
      include/core/configuration/compiler.h
      include/core/configuration/language.h
      include/core/configuration/platform.h
      include/core/configuration/types.h
      include/core/error
      include/core/flags
      include/core/not_null
      include/core/result
      include/core/scope_guard
      include/core/string_utils.h)

# MSVC does not understand `#pragma GCC system_header`; tell the core headers to
# skip it.
target_compile_definitions(
  Swtor-Vk
  PUBLIC $<$<CXX_COMPILER_ID:MSVC>:DAKTLIB_HAS_NO_PRAGMA_SYSTEM_HEADER>)

target_include_directories(Swtor-Vk PUBLIC $<INSTALL_INTERFACE:include>)

# Target Windows 10 and keep <windows.h> from defining the min and max macros.
target_compile_definitions(Swtor-Vk PUBLIC NOMINMAX _WIN32_WINNT=0x0A00)

# Window and display management, and GDI device contexts.
target_link_libraries(Swtor-Vk PUBLIC user32 gdi32 winmm)

# Same warning level on every compiler, so a warning seen on one platform is
# seen on all.
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  target_compile_options(
    Swtor-Vk
    PRIVATE /W4 $<$<BOOL:${SWVK_WARNINGS_AS_ERRORS}>:/WX>)
else()
  target_compile_options(
    Swtor-Vk
    PRIVATE -Wall -Wextra $<$<BOOL:${SWVK_WARNINGS_AS_ERRORS}>:-Werror>)
endif()

add_subdirectory(src/util)
add_subdirectory(src/vulkan)
add_subdirectory(src/spirv)
add_subdirectory(src/wsi)
add_subdirectory(src/swtor-vk)
add_subdirectory(src/dxbc-spirv)

if(SWVK_BUILD_D3D9)
  add_subdirectory(src/d3d9)
  add_subdirectory(tools/demo/d3d9_window)

  # Uses the fake driver of the tests, but is no test
  add_subdirectory(tools/bench/d3d9_setters)
endif()

target_include_directories(
  Swtor-Vk
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/util ${CMAKE_CURRENT_SOURCE_DIR}/src/vulkan)

if(SWVK_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
