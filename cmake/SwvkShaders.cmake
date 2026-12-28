# Targets for the built-in shaders. Their SPIR-V is checked in as C++ headers, so nothing in the
# build depends on these targets and a host without glslang can build everything:
#
#   swvk-shaders        compiles the GLSL sources and rewrites the headers that changed
#   swvk-shaders-check  fails if a checked-in header does not match its GLSL source
#
# Neither target exists when glslang or Python is not found.

include_guard(GLOBAL)

find_program(
  SWVK_GLSLANG
  NAMES glslang glslangValidator
  HINTS ENV VULKAN_SDK
  PATH_SUFFIXES Bin bin
  DOC "GLSL compiler for the swvk-shaders targets")
find_package(Python3 QUIET COMPONENTS Interpreter)

if(NOT SWVK_GLSLANG OR NOT Python3_Interpreter_FOUND)
  return()
endif()

set(_swvk_gen_shaders ${CMAKE_CURRENT_LIST_DIR}/../tools/port/shaders/gen_shaders.py)
cmake_path(NORMAL_PATH _swvk_gen_shaders)

add_custom_target(
  swvk-shaders
  COMMAND ${Python3_EXECUTABLE} ${_swvk_gen_shaders} --glslang ${SWVK_GLSLANG}
  COMMENT "Compiling the built-in shaders"
  VERBATIM)

add_custom_target(
  swvk-shaders-check
  COMMAND ${Python3_EXECUTABLE} ${_swvk_gen_shaders} --check --glslang ${SWVK_GLSLANG}
  COMMENT "Checking the built-in shaders"
  VERBATIM)

unset(_swvk_gen_shaders)
