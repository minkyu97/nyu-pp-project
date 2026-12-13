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
    "Run: git submodule update --init --recursive")
endif()
# Make the parlay target require C++20 rather than C++17. A normal variable,
# so it also overrides an OFF cached by an older configure (policy CMP0077).
set(PARLAY_USE_CXX_20 ON)
add_subdirectory("${PARLAY_DIR}" EXCLUDE_FROM_ALL SYSTEM)

# ---- Options shared by every target ----------------------------------------

option(VGC_NATIVE "Compile with -march=native" ON)
option(VGC_WERROR "Treat compiler warnings as errors (used by CI)" OFF)
set(VGC_SANITIZE "" CACHE STRING "Sanitizer to enable: thread, address, or undefined")

add_library(vgc_options INTERFACE)
target_include_directories(vgc_options INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(vgc_options INTERFACE parlay)
target_compile_options(vgc_options INTERFACE -Wall -Wextra)

if(VGC_NATIVE)
  target_compile_options(vgc_options INTERFACE -march=native)
endif()

if(VGC_WERROR)
  target_compile_options(vgc_options INTERFACE -Werror)
endif()

if(VGC_SANITIZE)
  target_compile_options(vgc_options INTERFACE
    -fsanitize=${VGC_SANITIZE} -fno-omit-frame-pointer -g -O1)
  target_link_options(vgc_options INTERFACE -fsanitize=${VGC_SANITIZE})
  # Exact-size allocations, so the sanitizer sees overruns of parlay sequences.
  target_compile_definitions(vgc_options INTERFACE PARLAY_USE_STD_ALLOC)
  message(STATUS "Sanitizer: ${VGC_SANITIZE}")
endif()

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

# bfs_vgc_edges (src/bfs_vgc_edges.h) is compiled on its own, so that it
# does not change how bfs_vgc is compiled in the programs that use both.
add_library(vgc_edges STATIC src/bfs_vgc_edges.cpp)
target_link_libraries(vgc_edges PRIVATE vgc_options)

vgc_add_executable(bench apps/bench.cpp)
target_link_libraries(bench PRIVATE vgc_edges)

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
target_link_libraries(test_bfs_vgc PRIVATE vgc_edges)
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
