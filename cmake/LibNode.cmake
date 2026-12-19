include_guard(GLOBAL)
include(FetchContent)

if (NOT DEFINED LIBNODE_CACHE_DIR OR "${LIBNODE_CACHE_DIR}" STREQUAL "")
    if (DEFINED ENV{LIBNODE_CACHE_DIR} AND NOT "$ENV{LIBNODE_CACHE_DIR}" STREQUAL "")
        file(TO_CMAKE_PATH "$ENV{LIBNODE_CACHE_DIR}" _libnode_default_cache)
    elseif (WIN32 AND DEFINED ENV{LOCALAPPDATA} AND NOT "$ENV{LOCALAPPDATA}" STREQUAL "")
        file(TO_CMAKE_PATH "$ENV{LOCALAPPDATA}/libnode" _libnode_default_cache)
    elseif (DEFINED ENV{XDG_CACHE_HOME} AND NOT "$ENV{XDG_CACHE_HOME}" STREQUAL "")
        file(TO_CMAKE_PATH "$ENV{XDG_CACHE_HOME}/libnode" _libnode_default_cache)
    elseif (DEFINED ENV{HOME} AND NOT "$ENV{HOME}" STREQUAL "")
        file(TO_CMAKE_PATH "$ENV{HOME}/.cache/libnode" _libnode_default_cache)
    else ()
        set(_libnode_default_cache "${CMAKE_BINARY_DIR}/_deps/libnode-prebuilt")
    endif ()
    set(LIBNODE_CACHE_DIR "${_libnode_default_cache}" CACHE PATH
            "Directory used to cache downloaded and extracted libnode prebuilds." FORCE)
endif ()

if (NOT DEFINED LIBNODE_COPY_LINUX_RUNTIME)
    set(LIBNODE_COPY_LINUX_RUNTIME ON CACHE BOOL
            "Also copy libnode.so.<ABI> next to target executables on Linux (in addition to RPATH)." FORCE)
endif ()

if (APPLE AND CMAKE_OSX_ARCHITECTURES AND (NOT DEFINED LIBNODE_TRIPLET OR "${LIBNODE_TRIPLET}" STREQUAL ""))
    list(GET CMAKE_OSX_ARCHITECTURES 0 _libnode_osx_arch)
    if (_libnode_osx_arch MATCHES "[Aa][Rr][Mm]64|aarch64")
        set(LIBNODE_TRIPLET "darwin-arm64" CACHE STRING
                "Target libnode prebuild triplet inferred from CMAKE_OSX_ARCHITECTURES." FORCE)
    else ()
        set(LIBNODE_TRIPLET "darwin-x64" CACHE STRING
                "Target libnode prebuild triplet inferred from CMAKE_OSX_ARCHITECTURES." FORCE)
    endif ()
endif ()

if (NOT DEFINED LIBNODE_VERSION OR "${LIBNODE_VERSION}" STREQUAL "")
    set(LIBNODE_VERSION "v26.15.0" CACHE STRING
            "Prebuilt libnode release version to download from CloverNT/libnode." FORCE)
endif ()

if (NOT DEFINED LIBNODE_GIT_TAG)
    set(LIBNODE_GIT_TAG "v26.15.0")
endif ()

FetchContent_Declare(
        libnode
        GIT_REPOSITORY https://github.com/CloverNT/libnode.git
        GIT_TAG ${LIBNODE_GIT_TAG}
        GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(libnode)
