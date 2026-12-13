# Requirements:
#   CMake version 3.25+
#
# Build:
#   cmake -S . -B build/release
#   cmake --build build/release -j
#
# Debug build with a sanitizer (thread | address | undefined):
#   cmake -S . -B build/tsan -DCMAKE_BUILD_TYPE=Debug -DVGC_SANITIZE=thread
#
# Profiling build (vgc_profile, against the scheduler-augmentation fork in
# external/schedaug; README.md, "Profiling"):
#   git submodule update --init external/schedaug
#   cmake -S . -B build/profile -DVGC_PROFILE=ON
#
# A target is only created once its source file exists, so re-run the first
# command after adding apps/bench.cpp, apps/gen.cpp, or tests/test_small.cpp.

cmake_minimum_required(VERSION 3.25)
project(vgc_bfs LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type(Debug Release)" FORCE)
endif()
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---- ParlayLib (git submodule) ---------------------------------------------

set(PARLAY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/parlaylib")
if(NOT EXISTS "${PARLAY_DIR}/CMakeLists.txt")
  message(FATAL_ERROR
    "ParlayLib not found at ${PARLAY_DIR}. "
    "Run: git submodule update --init external/parlaylib")
endif()
# Make the parlay target require C++20 rather than C++17. A normal variable,
# so it also overrides an OFF cached by an older configure (policy CMP0077).
set(PARLAY_USE_CXX_20 ON)
add_subdirectory("${PARLAY_DIR}" EXCLUDE_FROM_ALL SYSTEM)

# ---- Options shared by every target ----------------------------------------

option(VGC_NATIVE "Compile with -march=native" ON)
option(VGC_WERROR "Treat compiler warnings as errors (used by CI)" OFF)
set(VGC_SANITIZE "" CACHE STRING "Sanitizer to enable: thread, address, or undefined")

option(VGC_PROFILE "Build vgc_profile against the scheduler-augmentation fork (external/schedaug)" OFF)

# Compiler flags and src/, without a ParlayLib: vgc_options adds the
# unmodified ParlayLib (every target but vgc_profile), vgc_profile the fork.
add_library(vgc_flags INTERFACE)
target_include_directories(vgc_flags INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(vgc_flags INTERFACE -Wall -Wextra)

if(VGC_NATIVE)
  target_compile_options(vgc_flags INTERFACE -march=native)
endif()

if(VGC_WERROR)
  target_compile_options(vgc_flags INTERFACE -Werror)
endif()

if(VGC_SANITIZE)
  target_compile_options(vgc_flags INTERFACE
    -fsanitize=${VGC_SANITIZE} -fno-omit-frame-pointer -g -O1)
  target_link_options(vgc_flags INTERFACE -fsanitize=${VGC_SANITIZE})
  # Exact-size allocations, so the sanitizer sees overruns of parlay sequences.
  target_compile_definitions(vgc_flags INTERFACE PARLAY_USE_STD_ALLOC)
  message(STATUS "Sanitizer: ${VGC_SANITIZE}")
endif()

add_library(vgc_options INTERFACE)
target_link_libraries(vgc_options INTERFACE vgc_flags parlay)

# ---- Targets ---------------------------------------------------------------

enable_testing()

# vgc_add_executable(<name> <source>): adds the target if the source exists
function(vgc_add_executable name source)
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${source}")
    message(STATUS "Skipping target '${name}': ${source} does not exist yet")
    return()
  endif()

  add_executable(${name} "${source}")
  target_link_libraries(${name} PRIVATE vgc_options)

  if(name MATCHES "^test_")
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    add_test(NAME ${name} COMMAND ${name})
  endif()
endfunction()

vgc_add_executable(bench apps/bench.cpp)

# bench --version prints the git revision it was built from, so that a sweep
# can refuse a binary built from another commit. The header is regenerated on
# every build (git rev-parse and status: tens of milliseconds) but rewritten
# only when the revision changes.
set(VGC_BUILD_REV_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
# Also at configure time, so that tools that only configure (scripts/lint.sh)
# find the header.
execute_process(COMMAND "${CMAKE_COMMAND}" -DSRC=${CMAKE_CURRENT_SOURCE_DIR}
                -DOUT=${VGC_BUILD_REV_DIR}/vgc_build_rev.h
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_rev.cmake")
add_custom_target(vgc_build_rev
  COMMAND "${CMAKE_COMMAND}" -DSRC=${CMAKE_CURRENT_SOURCE_DIR}
          -DOUT=${VGC_BUILD_REV_DIR}/vgc_build_rev.h
          -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_rev.cmake"
  BYPRODUCTS "${VGC_BUILD_REV_DIR}/vgc_build_rev.h"
  VERBATIM)
if(TARGET bench)
  add_dependencies(bench vgc_build_rev)
  target_include_directories(bench PRIVATE "${VGC_BUILD_REV_DIR}")
endif()
vgc_add_executable(gen apps/gen.cpp)
vgc_add_executable(test_generators tests/test_generators.cpp)
vgc_add_executable(test_benchmark tests/test_benchmark.cpp)
vgc_add_executable(test_small tests/test_small.cpp)
vgc_add_executable(test_graph_io tests/test_graph_io.cpp)
vgc_add_executable(test_bfs_seq tests/test_bfs_seq.cpp)
vgc_add_executable(test_checker tests/test_checker.cpp)
vgc_add_executable(test_testing tests/test_testing.cpp)
vgc_add_executable(test_bfs_frontier tests/test_bfs_frontier.cpp)
vgc_add_executable(test_bfs_vgc tests/test_bfs_vgc.cpp)
vgc_add_executable(test_bench tests/test_bench.cpp)
vgc_add_executable(test_reach_vgc tests/test_reach_vgc.cpp)
vgc_add_executable(test_reach_seq tests/test_reach_seq.cpp)
vgc_add_executable(test_reach_frontier tests/test_reach_frontier.cpp)

# Tests that run a tool from the build directory need it built first.
if(TARGET gen AND TARGET test_generators)
  add_dependencies(test_generators gen)
endif()
if(TARGET bench AND TARGET test_bench)
  add_dependencies(test_bench bench)
endif()

# ---- Profiling build (off by default) --------------------------------------
#
# vgc_profile is the only target built against the scheduler-augmentation
# fork of ParlayLib (external/schedaug, pinned to a commit of
# https://github.com/nyu-parcour/scheduler-augmentation); bench and the tests
# never see it, and src/profile_hooks.h fails their build if they did. Its
# nested submodules (spdlog, PBBS, PAM) are not needed: only include/ is used.

if(VGC_PROFILE)
  set(SCHEDAUG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/schedaug")
  if(NOT EXISTS "${SCHEDAUG_DIR}/include/parlay/vertex.h")
    message(FATAL_ERROR
      "VGC_PROFILE: the scheduler-augmentation fork is not at ${SCHEDAUG_DIR}. "
      "Run: git submodule update --init external/schedaug")
  endif()
  find_package(Threads REQUIRED)
  add_library(vgc_profile_options INTERFACE)
  target_link_libraries(vgc_profile_options INTERFACE vgc_flags Threads::Threads)
  target_include_directories(vgc_profile_options SYSTEM INTERFACE
    "${SCHEDAUG_DIR}/include")
  # The fork turns elastic parallelism off by default; bench's ParlayLib has it
  # on (its CMake option PARLAY_ELASTIC_PARALLELISM, default On), so the
  # profiled scheduler sleeps and wakes its workers as bench's does.
  target_compile_definitions(vgc_profile_options INTERFACE
    PARLAY_ELASTIC_PARALLELISM=true)
  # profile_vertex.h selects the scheduler's vertex type, so it must come
  # before any ParlayLib header: included ahead of every source file.
  target_compile_options(vgc_profile_options INTERFACE
    -include "${CMAKE_CURRENT_SOURCE_DIR}/src/profile_vertex.h")
  message(STATUS "Profiling build: vgc_profile against ${SCHEDAUG_DIR}")

  add_executable(vgc_profile apps/profile.cpp)
  target_link_libraries(vgc_profile PRIVATE vgc_profile_options)
  # Checks profile_vertex.h on dags of known work and span.
  add_executable(test_profile_vertex tests/test_profile_vertex.cpp)
  target_link_libraries(test_profile_vertex PRIVATE vgc_profile_options)
  target_include_directories(test_profile_vertex PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  add_test(NAME test_profile_vertex COMMAND test_profile_vertex)

  # A target built against stock ParlayLib must never get the fork's include
  # directory (profile_hooks.h checks this at compile time too).
  foreach(t IN ITEMS vgc_flags vgc_options parlay)
    get_target_property(dirs ${t} INTERFACE_INCLUDE_DIRECTORIES)
    if(dirs MATCHES "schedaug")
      message(FATAL_ERROR "${t} must not include ${SCHEDAUG_DIR}")
    endif()
  endforeach()

  vgc_add_executable(test_profile tests/test_profile.cpp)
  if(TARGET test_profile)
    add_dependencies(test_profile vgc_profile)
    if(TARGET bench)
      add_dependencies(test_profile bench)
    endif()
  endif()
endif()
