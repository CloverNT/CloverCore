include_guard(GLOBAL)
include(FetchContent)

if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
    set(QQNT_SDK_REPO "CloverNT/qqnt-sdk")
    if (NOT DEFINED QQNT_SDK_VERSION)
        set(QQNT_SDK_VERSION "9.9.38-55723")
    endif ()
    set(QQNT_SDK_ARCH "${CLOVER_ARCH_SLUG}")
    if (NOT WIN32)
        set(QQNT_SDK_LINK_LIBS OFF)
    endif ()
    include("${CMAKE_CURRENT_LIST_DIR}/QQNTSdk.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/Shim.cmake")
    set(CLOVER_NODE_TARGET QQNT::QQNT)
else ()
    include("${CMAKE_CURRENT_LIST_DIR}/LibNode.cmake")
    set(CLOVER_NODE_TARGET libnode::libnode)
endif ()

set(CLOVERLOADER_SDK_DIR "" CACHE PATH "Optional path to a locally installed CloverLoader SDK prefix")
if (NOT "${CLOVERLOADER_SDK_DIR}" STREQUAL "")
    file(TO_CMAKE_PATH "${CLOVERLOADER_SDK_DIR}" _cloverloader_sdk_norm)
    if (NOT EXISTS "${_cloverloader_sdk_norm}/include/CloverNT/Runtime/Kernel.h")
        message(FATAL_ERROR "CLOVERLOADER_SDK_DIR='${_cloverloader_sdk_norm}' does not contain include/CloverNT/Runtime/Kernel.h")
    endif ()
    add_library(CloverNT_Runtime_Local INTERFACE)
    target_include_directories(CloverNT_Runtime_Local SYSTEM INTERFACE "${_cloverloader_sdk_norm}/include")
    target_compile_definitions(CloverNT_Runtime_Local INTERFACE
            ${CloverNT_SYSTEM_MACRO}
            ${CloverNT_ARCH_MACRO}
            $<$<NOT:$<PLATFORM_ID:Windows>>:CloverNT_SYSTEM_POSIX>)
    if (WIN32)
        target_link_libraries(CloverNT_Runtime_Local INTERFACE "${_cloverloader_sdk_norm}/lib/CloverLoader.lib")
    elseif (APPLE AND EXISTS "${_cloverloader_sdk_norm}/lib/libCloverLoader.dylib")
        target_link_libraries(CloverNT_Runtime_Local INTERFACE "${_cloverloader_sdk_norm}/lib/libCloverLoader.dylib")
    endif ()
    add_library(CloverNT::Runtime ALIAS CloverNT_Runtime_Local)
else ()
    set(CLOVERLOADER_SDK_GIT_TAG "9cd700263f310a9b6c8355ea9072d9052e4c150c" CACHE STRING "Pinned CloverLoader-Release git commit")
    FetchContent_Declare(
            CloverLoaderSDK
            GIT_REPOSITORY https://github.com/CloverNT/CloverLoader-Release.git
            GIT_TAG ${CLOVERLOADER_SDK_GIT_TAG}
            EXCLUDE_FROM_ALL
    )
    if (NOT WIN32)
        add_library(CloverNT_Runtime_Local INTERFACE)
        target_compile_definitions(CloverNT_Runtime_Local INTERFACE
                ${CloverNT_SYSTEM_MACRO}
                ${CloverNT_ARCH_MACRO}
                CloverNT_SYSTEM_POSIX)
        add_library(CloverNT::Runtime ALIAS CloverNT_Runtime_Local)
    endif ()
    FetchContent_MakeAvailable(CloverLoaderSDK)
    if (NOT WIN32)
        target_include_directories(CloverNT_Runtime_Local SYSTEM INTERFACE "${cloverloadersdk_SOURCE_DIR}/include")
    endif ()
endif ()
