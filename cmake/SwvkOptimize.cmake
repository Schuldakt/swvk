# Optimization across source files and with a profile, for Release builds of d3d9.dll. Everything is
# off by default. What it gains is in docs/PORT_HANDOFF.md, "Deliberate differences from upstream".
#
# Input:
#
#   SWVK_ENABLE_LTO    Optimize across source files when linking (ThinLTO)
#   SWVK_PGO_GENERATE  Build a DLL that counts how often its code runs. For measuring only, never give
#                      it to anyone: it is slow, and writes its counts to a file when the program ends
#                      (to pgo/raw in the build directory, or where LLVM_PROFILE_FILE says).
#   SWVK_PGO_PROFILE   Counts of such a DLL, merged with llvm-profdata. Empty builds without them.
#                      How to make one is in docs/PORT_HANDOFF.md.
#
# Result:
#
#   swvk_optimize(<target>...)  Applies the options to targets with code of the project

include_guard(GLOBAL)

option(SWVK_ENABLE_LTO "Optimize Release builds across source files" OFF)
option(SWVK_PGO_GENERATE "Build a Release DLL that writes a profile" OFF)
set(SWVK_PGO_PROFILE
    ""
    CACHE FILEPATH "Merged profile to optimize Release builds with")

if(SWVK_ENABLE_LTO)
  include(CheckIPOSupported)
  check_ipo_supported(LANGUAGES CXX)
endif()

if((SWVK_PGO_GENERATE OR SWVK_PGO_PROFILE) AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  message(FATAL_ERROR "SWVK_PGO_GENERATE and SWVK_PGO_PROFILE need Clang")
endif()

if(SWVK_PGO_GENERATE AND SWVK_PGO_PROFILE)
  message(FATAL_ERROR "SWVK_PGO_GENERATE and SWVK_PGO_PROFILE exclude each other")
endif()

if(SWVK_PGO_PROFILE)
  if(NOT EXISTS "${SWVK_PGO_PROFILE}")
    message(FATAL_ERROR "SWVK_PGO_PROFILE: ${SWVK_PGO_PROFILE} does not exist")
  endif()

  # The name has the hash of the contents, so another profile compiles everything again
  file(SHA256 "${SWVK_PGO_PROFILE}" _swvk_pgo_hash)
  string(SUBSTRING "${_swvk_pgo_hash}" 0 16 _swvk_pgo_hash)
  set(SWVK_PGO_PROFILE_COPY "${CMAKE_BINARY_DIR}/pgo/${_swvk_pgo_hash}.profdata")
  configure_file("${SWVK_PGO_PROFILE}" "${SWVK_PGO_PROFILE_COPY}" COPYONLY)
  unset(_swvk_pgo_hash)
endif()

# Clang names a function of one file after the path of that file as it stands on the command line, and
# an unnamed namespace after a hash of that path. CMake writes the whole path there, so a profile
# would hold the name of the user's folder and not match in another directory. No option changes the
# hash. Therefore Clang's driver is told to replace the source directory with "..", with an
# environment variable that it has for editing its command line (applyOverrideOptions in its sources).
if(SWVK_PGO_GENERATE OR SWVK_PGO_PROFILE)
  cmake_path(GET CMAKE_BINARY_DIR PARENT_PATH _swvk_build_parent)
  if(NOT _swvk_build_parent STREQUAL CMAKE_SOURCE_DIR)
    message(FATAL_ERROR "A build with a profile has to be in a folder directly in ${CMAKE_SOURCE_DIR}, "
                        "like build/: names in the profile depend on it")
  endif()
  unset(_swvk_build_parent)

  # A regular expression that may have neither spaces nor slashes
  string(REGEX REPLACE "[^A-Za-z0-9]" "." _swvk_source_pattern "${CMAKE_SOURCE_DIR}")
  set(SWVK_PGO_LAUNCHER "${CMAKE_COMMAND}" -E env
                        "CCC_OVERRIDE_OPTIONS=# s/^${_swvk_source_pattern}(.src.)/..\\1/")
  unset(_swvk_source_pattern)
endif()

function(swvk_optimize)
  foreach(target IN LISTS ARGN)
    if(SWVK_PGO_GENERATE OR SWVK_PGO_PROFILE)
      set_target_properties(${target} PROPERTIES CXX_COMPILER_LAUNCHER "${SWVK_PGO_LAUNCHER}")
    endif()

    if(SWVK_ENABLE_LTO)
      set_target_properties(${target} PROPERTIES INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)

      # Clang does not hand its -O3 to lld, which would optimize with level 2 then
      if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        target_link_options(${target} PRIVATE $<$<CONFIG:Release>:LINKER:/opt:lldlto=3>)
      endif()
    endif()

    if(SWVK_PGO_GENERATE)
      # Atomic, because many threads count. PUBLIC: whatever links the library needs the run-time part
      set(generate "-fprofile-generate=${CMAKE_BINARY_DIR}/pgo/raw")
      target_compile_options(
        ${target} PRIVATE $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:${generate}>
                          $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:-fprofile-update=atomic>)
      target_link_options(${target} PUBLIC $<$<CONFIG:Release>:${generate}>)
    endif()

    # A function that has changed since the profile was made is compiled without it. Never an error.
    if(SWVK_PGO_PROFILE)
      target_compile_options(
        ${target}
        PRIVATE
          $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:-fprofile-use=${SWVK_PGO_PROFILE_COPY}>
          $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:-Wno-error=profile-instr-out-of-date>
          $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:-Wno-error=backend-plugin>)
    endif()
  endforeach()
endfunction()
