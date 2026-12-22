include_guard(GLOBAL)

add_library(CloverLibcxx INTERFACE)
add_library(CloverNT::Libcxx ALIAS CloverLibcxx)

if (APPLE)
    function(target_use_libcxx target)
    endfunction()
    return()
endif ()

if (NOT DEFINED LIBCXX_GITHUB_REPO)
    set(LIBCXX_GITHUB_REPO "CloverNT/libcxx-build")
endif ()
if (NOT DEFINED LIBCXX_ABI_NAMESPACE)
    set(LIBCXX_ABI_NAMESPACE "__Cr")
endif ()
if (NOT DEFINED LIBCXX_ARCH)
    set(LIBCXX_ARCH "${CLOVER_ARCH_SLUG}")
endif ()
if (NOT DEFINED LIBCXX_LINK_TYPE)
    set(LIBCXX_LINK_TYPE "static")
endif ()

function(_libcxx_query_github_release repo version arch abi_ns out_url out_tag)
    if ("${version}" STREQUAL "" OR "${version}" STREQUAL "latest")
        set(_api "https://api.github.com/repos/${repo}/releases/latest")
    else ()
        set(_api "https://api.github.com/repos/${repo}/releases/tags/${version}")
    endif ()

    set(_libcxx_token "")
    if (DEFINED LIBCXX_GITHUB_TOKEN AND NOT "${LIBCXX_GITHUB_TOKEN}" STREQUAL "")
        set(_libcxx_token "${LIBCXX_GITHUB_TOKEN}")
    elseif (DEFINED ENV{GITHUB_TOKEN} AND NOT "$ENV{GITHUB_TOKEN}" STREQUAL "")
        set(_libcxx_token "$ENV{GITHUB_TOKEN}")
    elseif (DEFINED ENV{GH_TOKEN} AND NOT "$ENV{GH_TOKEN}" STREQUAL "")
        set(_libcxx_token "$ENV{GH_TOKEN}")
    endif ()

    set(_libcxx_headers HTTPHEADER "Accept: application/vnd.github.v3+json")
    if (_libcxx_token)
        list(APPEND _libcxx_headers HTTPHEADER "Authorization: Bearer ${_libcxx_token}")
    endif ()

    set(_json_file "${LIBCXX_DOWNLOAD_DIR}/_release_info.json")
    file(DOWNLOAD "${_api}" "${_json_file}"
            STATUS _st
            TLS_VERIFY ON
            ${_libcxx_headers}
    )
    list(GET _st 0 _code)
    if (NOT _code EQUAL 0)
        list(GET _st 1 _msg)
        message(FATAL_ERROR "[Libc++] GitHub API error (${_api}): ${_msg}")
    endif ()

    file(READ "${_json_file}" _json)
    string(JSON _tag GET "${_json}" "tag_name")

    string(JSON _n LENGTH "${_json}" "assets")
    if (_n EQUAL 0)
        message(FATAL_ERROR "[Libc++] Release ${_tag} has no assets")
    endif ()
    if (CMAKE_SYSTEM_NAME STREQUAL "Windows")
        set(_platform "windows")
        set(_archive_pat "\\.zip$")
    else ()
        set(_platform "linux")
        set(_archive_pat "(\\.tar\\.gz|\\.tar\\.xz|\\.zip)$")
    endif ()

    math(EXPR _last "${_n} - 1")
    set(_found FALSE)
    foreach (_i RANGE 0 ${_last})
        string(JSON _name GET "${_json}" "assets" ${_i} "name")
        if (_name MATCHES "${_platform}-${arch}-${abi_ns}${_archive_pat}")
            string(JSON _dl GET "${_json}" "assets" ${_i} "browser_download_url")
            set(${out_url} "${_dl}" PARENT_SCOPE)
            set(${out_tag} "${_tag}" PARENT_SCOPE)
            set(_found TRUE)
            break()
        endif ()
    endforeach ()
    if (NOT _found)
        message(FATAL_ERROR
                "[Libc++] No asset matching platform '${_platform}' arch '${arch}' namespace '${abi_ns}' in release ${_tag}.\n"
                "Available assets can be viewed at:\n"
                "  https://github.com/${repo}/releases/tag/${_tag}")
    endif ()
endfunction()

macro(_libcxx_auto_download)
    if (NOT DEFINED LIBCXX_DOWNLOAD_DIR)
        if (DEFINED ENV{LIBCXX_CACHE_DIR})
            set(LIBCXX_DOWNLOAD_DIR "$ENV{LIBCXX_CACHE_DIR}")
        elseif (WIN32 AND DEFINED ENV{LOCALAPPDATA})
            set(LIBCXX_DOWNLOAD_DIR "$ENV{LOCALAPPDATA}/libcxx-build")
        elseif (DEFINED ENV{XDG_CACHE_HOME})
            set(LIBCXX_DOWNLOAD_DIR "$ENV{XDG_CACHE_HOME}/libcxx-build")
        elseif (DEFINED ENV{HOME})
            set(LIBCXX_DOWNLOAD_DIR "$ENV{HOME}/.cache/libcxx-build")
        else ()
            set(LIBCXX_DOWNLOAD_DIR "${CMAKE_BINARY_DIR}/_deps/libcxx")
        endif ()
    endif ()
    if (NOT DEFINED LIBCXX_UPDATE)
        set(LIBCXX_UPDATE OFF)
    endif ()
    file(MAKE_DIRECTORY "${LIBCXX_DOWNLOAD_DIR}")

    set(_cache_key "${LIBCXX_ARCH}-${LIBCXX_ABI_NAMESPACE}")
    set(_tag_file "${LIBCXX_DOWNLOAD_DIR}/_resolved_${_cache_key}.tag")
    set(_need_query TRUE)

    if (NOT LIBCXX_UPDATE AND DEFINED LIBCXX_VERSION AND NOT "${LIBCXX_VERSION}" STREQUAL "" AND NOT "${LIBCXX_VERSION}" STREQUAL "latest"
            AND EXISTS "${LIBCXX_DOWNLOAD_DIR}/${LIBCXX_VERSION}-${_cache_key}/include/c++/v1/__config")
        set(LIBCXX_ROOT "${LIBCXX_DOWNLOAD_DIR}/${LIBCXX_VERSION}-${_cache_key}")
        set(_need_query FALSE)
    elseif (NOT LIBCXX_UPDATE AND (NOT DEFINED LIBCXX_VERSION OR "${LIBCXX_VERSION}" STREQUAL "" OR "${LIBCXX_VERSION}" STREQUAL "latest")
            AND EXISTS "${_tag_file}")
        file(READ "${_tag_file}" _cached_tag)
        string(STRIP "${_cached_tag}" _cached_tag)
        set(_cache "${LIBCXX_DOWNLOAD_DIR}/${_cached_tag}-${_cache_key}")
        if (EXISTS "${_cache}/include/c++/v1/__config")
            set(LIBCXX_ROOT "${_cache}")
            set(_need_query FALSE)
        endif ()
    endif ()

    if (_need_query)
        _libcxx_query_github_release(
                "${LIBCXX_GITHUB_REPO}" "${LIBCXX_VERSION}"
                "${LIBCXX_ARCH}" "${LIBCXX_ABI_NAMESPACE}" _dl_url _dl_tag)

        set(_cache "${LIBCXX_DOWNLOAD_DIR}/${_dl_tag}-${_cache_key}")

        if (NOT EXISTS "${_cache}/include/c++/v1/__config")
            set(_zip "${LIBCXX_DOWNLOAD_DIR}/_libcxx_${_dl_tag}-${_cache_key}.zip")
            file(DOWNLOAD "${_dl_url}" "${_zip}" STATUS _st TLS_VERIFY ON SHOW_PROGRESS)
            list(GET _st 0 _code)
            if (NOT _code EQUAL 0)
                list(GET _st 1 _msg)
                file(REMOVE "${_zip}")
                message(FATAL_ERROR "[Libc++] Download failed: ${_msg}")
            endif ()
            file(ARCHIVE_EXTRACT INPUT "${_zip}" DESTINATION "${_cache}")
            file(REMOVE "${_zip}")
        endif ()

        file(WRITE "${_tag_file}" "${_dl_tag}\n")
        set(LIBCXX_ROOT "${_cache}")
    endif ()
endmacro()

if ((NOT DEFINED LIBCXX_ROOT OR NOT EXISTS "${LIBCXX_ROOT}/include/c++/v1/__config")
        AND DEFINED LIBCXX_GITHUB_REPO)
    _libcxx_auto_download()
endif ()

if (NOT DEFINED LIBCXX_ROOT OR NOT EXISTS "${LIBCXX_ROOT}/include/c++/v1/__config")
    message(FATAL_ERROR
            "[Libc++] LIBCXX_ROOT is not set or invalid.\n"
            "Either:\n"
            "  -DLIBCXX_ROOT=path/to/libcxx-<platform>-x64\n"
            "  -DLIBCXX_GITHUB_REPO=owner/repo")
endif ()

file(TO_CMAKE_PATH "${LIBCXX_ROOT}" LIBCXX_ROOT)

if (NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR
            "[Libc++] libc++ requires Clang (current: ${CMAKE_CXX_COMPILER_ID}).\n"
            "Use -DCMAKE_CXX_COMPILER=clang-cl (Windows) or clang++ (Linux).")
endif ()

set(_LIBCXX_CFG "$<IF:$<CONFIG:Debug>,Debug,Release>")

if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(CloverLibcxx INTERFACE
            $<$<COMPILE_LANGUAGE:CXX>:SHELL:/clang:-nostdinc++>
            "$<$<COMPILE_LANGUAGE:CXX>:/I${LIBCXX_ROOT}/include/c++/v1>")
    if (WIN32 AND NOT EXISTS "${LIBCXX_ROOT}/include/c++/v1/generator")
        file(WRITE "${CMAKE_BINARY_DIR}/_libcxx_guard/generator" "// <generator> unavailable in prebuilt libc++\n")
        target_include_directories(CloverLibcxx SYSTEM INTERFACE "${CMAKE_BINARY_DIR}/_libcxx_guard")
    endif ()
    target_compile_definitions(CloverLibcxx INTERFACE
            $<$<COMPILE_LANGUAGE:CXX>:_LIBCPP_NO_AUTO_LINK>
            $<$<COMPILE_LANGUAGE:CXX>:_CRT_STDIO_ISO_WIDE_SPECIFIERS>)
    target_link_directories(CloverLibcxx INTERFACE "${LIBCXX_ROOT}/lib/${_LIBCXX_CFG}")
    target_link_options(CloverLibcxx INTERFACE "/DEFAULTLIB:msvcprt$<$<CONFIG:Debug>:d>")
    if (LIBCXX_LINK_TYPE STREQUAL "shared")
        target_link_libraries(CloverLibcxx INTERFACE libc++.lib)
    else ()
        target_compile_definitions(CloverLibcxx INTERFACE
                $<$<COMPILE_LANGUAGE:CXX>:_LIBCPP_DISABLE_VISIBILITY_ANNOTATIONS>)
        target_link_libraries(CloverLibcxx INTERFACE libc++_static.lib)
    endif ()
else ()
    target_compile_options(CloverLibcxx INTERFACE
            $<$<COMPILE_LANGUAGE:CXX>:-nostdinc++>
            "$<$<COMPILE_LANGUAGE:CXX>:-I${LIBCXX_ROOT}/include/c++/v1>")
    target_compile_definitions(CloverLibcxx INTERFACE
            $<$<COMPILE_LANGUAGE:CXX>:_LIBCPP_NO_AUTO_LINK>)
    target_link_directories(CloverLibcxx INTERFACE "${LIBCXX_ROOT}/lib/${_LIBCXX_CFG}")
    target_link_options(CloverLibcxx INTERFACE -nostdlib++)
    if (LIBCXX_LINK_TYPE STREQUAL "shared")
        target_link_libraries(CloverLibcxx INTERFACE c++ c++abi)
        target_link_options(CloverLibcxx INTERFACE "LINKER:-rpath,${LIBCXX_ROOT}/lib/${_LIBCXX_CFG}")
    else ()
        target_compile_definitions(CloverLibcxx INTERFACE
                $<$<COMPILE_LANGUAGE:CXX>:_LIBCPP_DISABLE_VISIBILITY_ANNOTATIONS>)
        target_link_libraries(CloverLibcxx INTERFACE
                "${LIBCXX_ROOT}/lib/${_LIBCXX_CFG}/libc++.a"
                "${LIBCXX_ROOT}/lib/${_LIBCXX_CFG}/libc++abi.a")
    endif ()
    target_link_libraries(CloverLibcxx INTERFACE pthread dl)
endif ()

function(target_use_libcxx target)
    if (TARGET ${target})
        get_target_property(_tgt_type ${target} TYPE)
        if (_tgt_type STREQUAL "INTERFACE_LIBRARY")
            target_link_libraries(${target} INTERFACE CloverNT::Libcxx)
        else ()
            target_link_libraries(${target} PUBLIC CloverNT::Libcxx)
        endif ()
    endif ()
endfunction()
