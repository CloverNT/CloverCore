cmake_minimum_required(VERSION 4.0)

include(cmake/Version.cmake)

set(CLOVER_RUNTIME_MODE "desktop" CACHE STRING "CloverCore target runtime mode (desktop or headless)")
set_property(CACHE CLOVER_RUNTIME_MODE PROPERTY STRINGS desktop headless)
if (NOT CLOVER_RUNTIME_MODE STREQUAL "desktop" AND NOT CLOVER_RUNTIME_MODE STREQUAL "headless")
    message(FATAL_ERROR "Invalid CLOVER_RUNTIME_MODE='${CLOVER_RUNTIME_MODE}' (expected 'desktop' or 'headless')")
endif ()

if (CLOVER_RUNTIME_MODE STREQUAL "headless" AND WIN32)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif ()

project(CloverCore VERSION ${CLOVERNT_VERSION} LANGUAGES C CXX)
include(cmake/Platform.cmake)
message(STATUS "CloverCore ${CLOVERNT_VERSION_STRING} (mode=${CLOVER_RUNTIME_MODE}, platform=${CLOVER_PLATFORM_SLUG}-${CLOVER_ARCH_SLUG}, numeric=${CLOVERNT_VERSION})")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

include(cmake/CompilerOptions.cmake)
include(cmake/Libc++.cmake)
include(cmake/HostRuntime.cmake)
include(cmake/Dependencies.cmake)
include(cmake/AddCloverModule.cmake)

add_subdirectory(src)
include(cmake/DtsCodegen.cmake)

option(CLOVERNT_BUILD_TESTS "Build CloverCore native unit tests" ON)
if (CLOVERNT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif ()
