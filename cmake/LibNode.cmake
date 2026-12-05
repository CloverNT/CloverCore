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

if (NOT DEFINED LIBNODE_GIT_TAG)
    set(LIBNODE_GIT_TAG "main")
endif ()

FetchContent_Declare(
        libnode
        GIT_REPOSITORY https://github.com/CloverNT/libnode.git
        GIT_TAG ${LIBNODE_GIT_TAG}
        GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(libnode)
