cmake_minimum_required(VERSION 4.0)
include(FetchContent)
include(cmake/Version.cmake)

set(CLOVER_RUNTIME_MODE "desktop" CACHE STRING "CloverCore target runtime mode (desktop or headless)")
set_property(CACHE CLOVER_RUNTIME_MODE PROPERTY STRINGS desktop headless)
if (NOT CLOVER_RUNTIME_MODE STREQUAL "desktop" AND NOT CLOVER_RUNTIME_MODE STREQUAL "headless")
    message(FATAL_ERROR "Invalid CLOVER_RUNTIME_MODE='${CLOVER_RUNTIME_MODE}' (expected 'desktop' or 'headless')")
endif ()

if (CLOVER_RUNTIME_MODE STREQUAL "headless" AND WIN32)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif ()

project(CloverCore VERSION ${CLOVERNT_VERSION})
message(STATUS "CloverCore ${CLOVERNT_VERSION_STRING} (mode=${CLOVER_RUNTIME_MODE}, numeric=${CLOVERNT_VERSION})")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    add_compile_options(
            $<$<COMPILE_LANGUAGE:CXX>:/EHsc>
            $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
            $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>)
endif ()

add_compile_definitions(CLOVERNT_VERSION_STRING="${CLOVERNT_VERSION_STRING}")
add_compile_definitions(CLOVERNT_VERSION_FULL="${CLOVERNT_VERSION_FULL}")

if (CLOVER_RUNTIME_MODE STREQUAL "headless")
    add_compile_definitions(CloverNT_HEADLESS_MODE=1)
endif ()

if (WIN32)
    set(CloverNT_SYSTEM_MACRO CloverNT_SYSTEM_WINDOWS)
elseif (APPLE)
    set(CloverNT_SYSTEM_MACRO CloverNT_SYSTEM_MACOS)
else ()
    set(CloverNT_SYSTEM_MACRO CloverNT_SYSTEM_LINUX)
endif ()

if (MSVC AND CMAKE_GENERATOR_PLATFORM)
    set(_clovernt_arch_raw "${CMAKE_GENERATOR_PLATFORM}")
elseif (APPLE AND CMAKE_OSX_ARCHITECTURES)
    list(LENGTH CMAKE_OSX_ARCHITECTURES _clovernt_osx_arch_count)
    if (_clovernt_osx_arch_count GREATER 1)
        message(FATAL_ERROR
                "CloverCore builds one architecture at a time; CMAKE_OSX_ARCHITECTURES='${CMAKE_OSX_ARCHITECTURES}'. "
                "Configure separate x86_64 and arm64 build dirs and lipo the outputs if a universal binary is needed.")
    endif ()
    set(_clovernt_arch_raw "${CMAKE_OSX_ARCHITECTURES}")
elseif (CMAKE_SYSTEM_PROCESSOR)
    set(_clovernt_arch_raw "${CMAKE_SYSTEM_PROCESSOR}")
else ()
    set(_clovernt_arch_raw "${CMAKE_HOST_SYSTEM_PROCESSOR}")
endif ()
string(TOLOWER "${_clovernt_arch_raw}" _clovernt_arch_raw_lower)
if (_clovernt_arch_raw_lower MATCHES "arm64|aarch64")
    set(CloverNT_ARCH_MACRO CloverNT_ARCH_ARM64)
else ()
    set(CloverNT_ARCH_MACRO CloverNT_ARCH_X64)
endif ()

set(LIBCXX_GITHUB_REPO "CloverNT/libcxx-build")
set(LIBCXX_ABI_NAMESPACE "__Cr")
include(cmake/Libc++.cmake)
use_libcxx_globally()

if (WIN32 AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"
        AND NOT EXISTS "${LIBCXX_ROOT}/include/c++/v1/generator")
    file(WRITE "${CMAKE_BINARY_DIR}/_libcxx_guard/generator" "// \n")
    include_directories(SYSTEM "${CMAKE_BINARY_DIR}/_libcxx_guard")
endif ()

if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
    set(QQNT_SDK_REPO "CloverNT/qqnt-sdk")
    if (NOT DEFINED QQNT_SDK_VERSION)
        set(QQNT_SDK_VERSION "9.9.38-55723")
    endif ()
    if (NOT WIN32)
        set(QQNT_SDK_LINK_LIBS OFF)
    endif ()
    include(cmake/QQNTSdk.cmake)
    include(cmake/Shim.cmake)
    set(CLOVER_NODE_TARGET QQNT::QQNT)
else ()
    include(cmake/LibNode.cmake)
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
    FetchContent_Declare(
            CloverLoaderSDK
            GIT_REPOSITORY https://github.com/CloverNT/CloverLoader-Release.git
            GIT_TAG main
            GIT_SHALLOW TRUE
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

set(SQLITE3_SOURCE_DIR "" CACHE PATH "Optional path to a local SQLite amalgamation directory containing sqlite3.c and sqlite3.h")
if (NOT "${SQLITE3_SOURCE_DIR}" STREQUAL "")
    file(TO_CMAKE_PATH "${SQLITE3_SOURCE_DIR}" _sqlite3_src_dir)
    if (NOT EXISTS "${_sqlite3_src_dir}/sqlite3.c" OR NOT EXISTS "${_sqlite3_src_dir}/sqlite3.h")
        message(FATAL_ERROR "SQLITE3_SOURCE_DIR='${_sqlite3_src_dir}' does not contain sqlite3.c and sqlite3.h")
    endif ()
else ()
    FetchContent_Declare(
            sqlite3_amalgamation
            URL https://www.sqlite.org/2025/sqlite-amalgamation-3490100.zip
            URL_HASH SHA256=6cebd1d8403fc58c30e93939b246f3e6e58d0765a5cd50546f16c00fd805d2c3
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(sqlite3_amalgamation)
    set(_sqlite3_src_dir "${sqlite3_amalgamation_SOURCE_DIR}")
endif ()

add_library(clover_sqlite3 STATIC "${_sqlite3_src_dir}/sqlite3.c")
target_include_directories(clover_sqlite3 SYSTEM PUBLIC "${_sqlite3_src_dir}")
set_target_properties(clover_sqlite3 PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
target_compile_definitions(clover_sqlite3 PRIVATE
        SQLITE_THREADSAFE=1
        SQLITE_ENABLE_FTS5
        SQLITE_ENABLE_JSON1
        SQLITE_ENABLE_MATH_FUNCTIONS
        SQLITE_ENABLE_STAT4
        SQLITE_DEFAULT_MEMSTATUS=0
        SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
        SQLITE_LIKE_DOESNT_MATCH_BLOBS
        SQLITE_MAX_EXPR_DEPTH=0
        SQLITE_OMIT_DEPRECATED
        SQLITE_OMIT_LOAD_EXTENSION
        SQLITE_OMIT_SHARED_CACHE
        SQLITE_USE_ALLOCA)
if (WIN32)
    target_compile_definitions(clover_sqlite3 PRIVATE "SQLITE_API=")
else ()
    target_compile_definitions(clover_sqlite3 PRIVATE "SQLITE_API=__attribute__((visibility(\"hidden\")))")
endif ()
if (CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(clover_sqlite3 PRIVATE /w -Wno-unused-command-line-argument)
else ()
    target_compile_options(clover_sqlite3 PRIVATE -w)
endif ()

FetchContent_Declare(
        libhat
        GIT_REPOSITORY https://github.com/BasedInc/libhat.git
        GIT_TAG v0.11.1
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL
)
FetchContent_Declare(
        nlohmann_json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG v3.12.0
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL
)
set(MORTIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MORTIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
        Mortis
        GIT_REPOSITORY https://github.com/SingerBallad/Mortis.git
        GIT_TAG main
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL
)
set(ALKA_V8_TARGET ${CLOVER_NODE_TARGET})
set(ALKA_BUILD_ENGINE OFF)
FetchContent_Declare(
        Alka
        GIT_REPOSITORY https://github.com/SingerBallad/Alka.git
        GIT_TAG develop
        GIT_SHALLOW TRUE
        PATCH_COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/PatchAlka.cmake"
        UPDATE_DISCONNECTED TRUE
        EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(libhat nlohmann_json Mortis Alka)
target_compile_definitions(Alka PUBLIC ALKA_CONTEXT_EMBEDDER_SLOT=30 ALKA_HAS_CPPGC=0)
if (APPLE)
    foreach (_dep_tgt IN ITEMS libhat Mortis Alka)
        if (TARGET ${_dep_tgt})
            set_target_properties(${_dep_tgt} PROPERTIES
                    C_VISIBILITY_PRESET hidden
                    CXX_VISIBILITY_PRESET hidden
                    VISIBILITY_INLINES_HIDDEN ON)
        endif ()
    endforeach ()
endif ()

if (WIN32)
    find_package(Git REQUIRED)
    FetchContent_Declare(
            LLVMDemangle
            DOWNLOAD_COMMAND ${CMAKE_COMMAND} -E rm -rf <SOURCE_DIR>
            COMMAND ${GIT_EXECUTABLE} clone --depth 1 --filter=blob:none --sparse --branch llvmorg-22.1.8
            https://github.com/llvm/llvm-project.git <SOURCE_DIR>
            COMMAND ${GIT_EXECUTABLE} -C <SOURCE_DIR> sparse-checkout set llvm/include/llvm/Demangle llvm/lib/Demangle
    )
    FetchContent_MakeAvailable(LLVMDemangle)
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/_llvm_demangle/llvm/Config/llvm-config.h" CONTENT "")
    add_library(LLVMDemangle STATIC
            "${llvmdemangle_SOURCE_DIR}/llvm/lib/Demangle/ItaniumDemangle.cpp"
            "${llvmdemangle_SOURCE_DIR}/llvm/lib/Demangle/MicrosoftDemangle.cpp"
            "${llvmdemangle_SOURCE_DIR}/llvm/lib/Demangle/MicrosoftDemangleNodes.cpp"
    )
    target_include_directories(LLVMDemangle SYSTEM PUBLIC
            "${llvmdemangle_SOURCE_DIR}/llvm/include"
            "${CMAKE_BINARY_DIR}/_llvm_demangle"
    )
endif ()

if (WIN32)
    add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX)
endif ()

include_directories(include)

set(CLOVER_API_SOURCES
        src/API/Buffer.cpp
        src/API/Exception.cpp
        src/API/HostEnv.cpp
        src/API/Logger.cpp
        src/API/Nt/MessageBuilder.cpp
        src/API/Nt/ServicesCore.cpp
        src/API/Nt/ServicesExtended.cpp
        src/API/Storage/Collection.cpp
        src/API/Storage/DocumentEngine.cpp
        src/API/Storage/JsonStorageBackend.cpp
        src/API/Storage/PluginConfig.cpp
        src/API/Storage/PluginStorage.cpp
        src/API/Storage/SqliteDatabase.cpp
        src/API/Storage/SqliteStorageBackend.cpp
        src/API/Storage/StorageMigrator.cpp
        src/API/Utils/DynamicLibrary.cpp
        src/API/Utils/System.cpp
        $<$<PLATFORM_ID:Windows>:src/API/Exception.Windows.cpp>
        $<$<PLATFORM_ID:Linux>:src/API/Exception.Linux.cpp>
        $<$<PLATFORM_ID:Darwin>:src/API/Exception.Darwin.cpp>
        $<$<PLATFORM_ID:Windows>:src/API/Utils/DynamicLibrary.Windows.cpp>
        $<$<PLATFORM_ID:Linux>:src/API/Utils/DynamicLibrary.Linux.cpp>
        $<$<PLATFORM_ID:Darwin>:src/API/Utils/DynamicLibrary.Darwin.cpp>
        $<$<PLATFORM_ID:Windows>:src/API/Utils/System.Windows.cpp>
        $<$<PLATFORM_ID:Linux>:src/API/Utils/System.Linux.cpp>
        $<$<PLATFORM_ID:Darwin>:src/API/Utils/System.Darwin.cpp>
)

set(CLOVER_SHIM_SOURCES
        src/Core/Shim/Registry.cpp
        src/Core/Shim/BuiltinRules.cpp
        $<$<PLATFORM_ID:Windows>:src/Core/Shim/Binder.Windows.cpp>
        $<$<PLATFORM_ID:Linux>:src/Core/Shim/Binder.Linux.cpp>
        $<$<PLATFORM_ID:Darwin>:src/Core/Shim/Binder.Darwin.cpp>
)

set(CLOVER_BINDINGS_SOURCES
        src/Core/Bindings/Registry.cpp
        src/Core/Bindings/RuntimeBinding.cpp
        src/Core/Bindings/EventBinding.cpp
        src/Core/Bindings/BridgeBinding.cpp
        src/Core/Bindings/PacketBinding.cpp
        src/Core/Bindings/StorageBinding.cpp
        src/Core/Bindings/Nt/CommonBinding.cpp
        src/Core/Bindings/Nt/AuthBinding.cpp
        src/Core/Bindings/Nt/MsgBinding.cpp
        src/Core/Bindings/Nt/GroupBinding.cpp
        src/Core/Bindings/Nt/FriendBinding.cpp
        src/Core/Bindings/Nt/FileBinding.cpp
        src/Core/Bindings/Nt/UserBinding.cpp
        src/Core/Bindings/Nt/RecentBinding.cpp
        src/Core/Bindings/Nt/EmojiBinding.cpp
        src/Core/Bindings/Nt/ExtendedBinding.cpp
        src/Core/Bindings/Nt/VasBinding.cpp
        src/Core/Bindings/Nt/SystemBinding.cpp
)

set(CLOVER_NT_PURE_SOURCES
        src/Core/Nt/Protocol/ProtoWire.cpp
        src/Core/Nt/Protocol/MultiForwardWire.cpp
        src/Core/Nt/Protocol/VasWireCodec.cpp
        src/Core/Nt/Protocol/MediaInspector.cpp
        src/Core/Nt/Store/NtStore.cpp
        src/Core/Nt/Store/ResourceResolver.cpp
)

set(CLOVER_NT_SOURCES
        ${CLOVER_NT_PURE_SOURCES}
        src/Core/Nt/Protocol/KernelPacketFallback.cpp
        src/Core/Nt/Protocol/DomainPacketFallback.cpp
        src/Core/Nt/Protocol/MessageCodec.cpp
        src/Core/Nt/Session/O3Controller.cpp
        src/Core/Nt/Session/NtSessionBridge.cpp
        src/Core/Nt/Session/NtKernelDispatcher.cpp
        src/Core/Nt/Session/NtEventRouter.cpp
        src/Core/Nt/Session/NtEventRouterWaiters.cpp
        src/Core/Nt/Session/NtEventRouterMsgCallbacks.cpp
        src/Core/Nt/Session/NtEventRouterExtCallbacks.cpp
        src/Core/Nt/Services/AuthAndTicketService.cpp
        src/Core/Nt/Services/UserStatusAvatarService.cpp
        src/Core/Nt/Services/MsgService.cpp
        src/Core/Nt/Services/MsgForwardAndInteractService.cpp
        src/Core/Nt/Services/GroupMemberService.cpp
        src/Core/Nt/Services/GroupContentService.cpp
        src/Core/Nt/Services/FriendService.cpp
        src/Core/Nt/Services/RichMediaService.cpp
        src/Core/Nt/Services/FileService.cpp
        src/Core/Nt/Services/RecentAndEmojiService.cpp
        src/Core/Nt/Services/SystemService.cpp
        src/Core/Nt/Services/SearchAndContentServices.cpp
        src/Core/Nt/Services/SettingRobotGuildServices.cpp
        src/Core/Nt/Services/VasProfileAndMaterialService.cpp
        src/Core/Nt/Services/VasThemeAndGroupService.cpp
)

set(CLOVER_CORE_COMMON_SOURCES
        ${CLOVER_BINDINGS_SOURCES}
        ${CLOVER_NT_SOURCES}
        src/Core/Bootstrap.cpp
        src/Core/Memory.cpp
        src/Core/Modules/EventRuntime.cpp
        src/Core/Modules/BridgeRuntime.cpp
        src/Core/Modules/HookRuntime.cpp
        src/Core/Modules/Manager.cpp
        src/Core/Modules/PluginRuntime/PluginRuntime.cpp
        src/Core/Modules/PluginRuntime/PluginResolver.cpp
        src/Core/Modules/PluginRuntime/JsRuntime.cpp
        src/Core/Modules/PluginRuntime/Bridge/Binding.cpp
        src/Core/Modules/PluginRuntime/Bridge/EsmLoader.cpp
        src/Core/Modules/PluginRuntime/Bridge/EsmResolver.cpp
        src/Core/Modules/PluginRuntime/Bridge/Lifecycle.cpp
        src/Core/Modules/PluginRuntime/Bridge/ModuleResolver.cpp
        src/Core/Modules/PluginRuntime/Bridge/Events.cpp
        src/Core/Modules/PluginRuntime/Bridge/ReflectBridge.cpp
        src/Core/Platform/DllEventSource.cpp
        src/Core/Platform/NodeEnvironment.cpp
        src/Core/Platform/PacketBridge.cpp
        $<$<PLATFORM_ID:Windows>:src/Core/Platform/NativeImage.Windows.cpp>
        $<$<PLATFORM_ID:Linux>:src/Core/Platform/NativeImage.Linux.cpp>
        $<$<PLATFORM_ID:Darwin>:src/Core/Platform/NativeImage.Darwin.cpp>
        src/Core/Plugin/JsPlugin.cpp
        src/Core/Plugin/MixedPlugin.cpp
        src/Core/Plugin/NativePlugin.cpp
        src/Core/Plugin/Plugin.cpp
        src/Core/Plugin/PluginBase.cpp
        src/Core/Plugin/Version.cpp
)

if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
    set(CLOVER_CORE_MODE_SOURCES
            src/Core/Library.cpp
            ${CLOVER_SHIM_SOURCES}
            src/Core/Modules/PluginRuntime/Bridge/Electron.cpp
            src/Core/Platform/NodeEnvironmentGate.cpp
            $<$<PLATFORM_ID:Windows>:src/Core/Platform/NodeEnvironmentGate.Windows.cpp>
            $<$<PLATFORM_ID:Linux>:src/Core/Platform/NodeEnvironmentGate.Linux.cpp>
            $<$<PLATFORM_ID:Darwin>:src/Core/Platform/NodeEnvironmentGate.Darwin.cpp>
    )
else ()
    set(CLOVER_CORE_MODE_SOURCES
            src/Core/HeadlessBoot.cpp
    )
endif ()

add_library(CloverCore SHARED
        ${CLOVER_CORE_MODE_SOURCES}
        ${CLOVER_CORE_COMMON_SOURCES}
        ${CLOVER_API_SOURCES}
)
target_include_directories(CloverCore PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_definitions(CloverCore
        PRIVATE
        CloverNT_EXPORTS
        CloverNT_CORE_BUILD
        PUBLIC
        $<$<CONFIG:Debug>:CloverNT_DEBUG>
        ${CloverNT_SYSTEM_MACRO}
        ${CloverNT_ARCH_MACRO}
        $<$<NOT:$<PLATFORM_ID:Windows>>:CloverNT_SYSTEM_POSIX>
)
target_link_libraries(CloverCore PRIVATE
        libhat Mortis nlohmann_json::nlohmann_json clover_sqlite3 ${CLOVER_NODE_TARGET} Alka::Alka CloverNT::Runtime)
if (WIN32)
    target_link_libraries(CloverCore PRIVATE LLVMDemangle dbghelp winhttp delayimp)
    target_link_options(CloverCore PRIVATE "/DELAYLOAD:dbghelp.dll")
elseif (APPLE)
    target_link_libraries(CloverCore PRIVATE curl)
else ()
    target_link_libraries(CloverCore PRIVATE dl)
endif ()
if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
    clovernt_target_enable_shim(CloverCore)
endif ()
set_target_properties(CloverCore PROPERTIES
        PREFIX "" # libCloverCore.so -> CloverCore.so, libCloverCore.dylib -> CloverCore.dylib
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
if (APPLE)
    set_target_properties(CloverCore PROPERTIES BUILD_RPATH "@loader_path" INSTALL_RPATH "@loader_path")
    target_link_options(CloverCore PRIVATE
            "LINKER:-undefined,dynamic_lookup"
            $<$<NOT:$<CONFIG:Debug>>:LINKER:-dead_strip>)
elseif (NOT WIN32)
    target_link_options(CloverCore PRIVATE
            "LINKER:--exclude-libs,libc++.a:libc++abi.a:libhat.a:libMortis.a:libAlka.a:libclover_sqlite3.a")
endif ()

set(CLOVERCORE_MAIN "CloverCore${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(CLOVERCORE_DIST "${CMAKE_CURRENT_BINARY_DIR}/dist/CloverCore")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/clover.json.in" "${CLOVERCORE_DIST}/clover.json" @ONLY)
set(_clover_stage_script "${CMAKE_CURRENT_BINARY_DIR}/stage_framework.cmake")
file(WRITE "${_clover_stage_script}" [=[
if (CLOVER_RUNTIME_MODE STREQUAL "desktop" AND EXISTS "${FRAMEWORK_DIST_DIR}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different
        "${FRAMEWORK_DIST_DIR}" "${CLOVERCORE_DIST}/framework")
elseif (EXISTS "${FRAMEWORK_DIST_DIR}/clovernt-debug.cjs")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E make_directory "${CLOVERCORE_DIST}/framework")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${FRAMEWORK_DIST_DIR}/clovernt-debug.cjs" "${CLOVERCORE_DIST}/framework/clovernt-debug.cjs")
endif ()
if (EXISTS "${SDK_DIST_DIR}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different
        "${SDK_DIST_DIR}" "${CLOVERCORE_DIST}/framework/sdk")
endif ()
]=])
if (APPLE)
    add_custom_command(TARGET CloverCore POST_BUILD
            COMMAND /usr/bin/codesign --force --sign - --timestamp=none "$<TARGET_FILE:CloverCore>"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CLOVERCORE_DIST}"
            COMMAND ${CMAKE_COMMAND} -E rm -f "${CLOVERCORE_DIST}/${CLOVERCORE_MAIN}"
            COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:CloverCore>" "${CLOVERCORE_DIST}/${CLOVERCORE_MAIN}"
            COMMAND /usr/bin/codesign --force --sign - --timestamp=none "${CLOVERCORE_DIST}/${CLOVERCORE_MAIN}"
            COMMAND ${CMAKE_COMMAND}
            "-DCLOVER_RUNTIME_MODE=${CLOVER_RUNTIME_MODE}"
            "-DFRAMEWORK_DIST_DIR=${CMAKE_CURRENT_SOURCE_DIR}/framework/dist/framework"
            "-DSDK_DIST_DIR=${CMAKE_CURRENT_SOURCE_DIR}/framework/dist/sdk"
            "-DCLOVERCORE_DIST=${CLOVERCORE_DIST}"
            -P "${_clover_stage_script}"
            VERBATIM)
else ()
    add_custom_command(TARGET CloverCore POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CLOVERCORE_DIST}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:CloverCore>" "${CLOVERCORE_DIST}/"
            COMMAND ${CMAKE_COMMAND}
            "-DCLOVER_RUNTIME_MODE=${CLOVER_RUNTIME_MODE}"
            "-DFRAMEWORK_DIST_DIR=${CMAKE_CURRENT_SOURCE_DIR}/framework/dist/framework"
            "-DSDK_DIST_DIR=${CMAKE_CURRENT_SOURCE_DIR}/framework/dist/sdk"
            "-DCLOVERCORE_DIST=${CLOVERCORE_DIST}"
            -P "${_clover_stage_script}"
            VERBATIM)
endif ()

set(_clover_default_generate_dts ON)
if (CMAKE_CROSSCOMPILING)
    set(_clover_default_generate_dts OFF)
elseif (APPLE AND CMAKE_OSX_ARCHITECTURES AND CMAKE_HOST_SYSTEM_PROCESSOR)
    list(GET CMAKE_OSX_ARCHITECTURES 0 _clover_dts_osx_arch)
    if (NOT "${_clover_dts_osx_arch}" STREQUAL "${CMAKE_HOST_SYSTEM_PROCESSOR}")
        set(_clover_default_generate_dts OFF)
    endif ()
endif ()
option(CLOVERNT_GENERATE_DTS "Generate framework/src/clovernt.gen.d.ts from the Alka bindings at build time" ${_clover_default_generate_dts})
if (CLOVERNT_GENERATE_DTS)
    add_executable(CloverDtsGen tools/GenCloverntDts.cpp)
    target_link_libraries(CloverDtsGen PRIVATE Alka::Alka CloverNT::Runtime)
    target_compile_definitions(CloverDtsGen PRIVATE
            CloverNT_API_STATIC ${CloverNT_SYSTEM_MACRO} ${CloverNT_ARCH_MACRO})
    set(_clovernt_dts "${CMAKE_CURRENT_SOURCE_DIR}/framework/src/clovernt.gen.d.ts")
    add_custom_command(
            OUTPUT "${_clovernt_dts}"
            COMMAND CloverDtsGen "${_clovernt_dts}"
            DEPENDS CloverDtsGen
            COMMENT "Generating framework/src/clovernt.gen.d.ts from the Alka bindings"
            VERBATIM)
    add_custom_target(CloverDts ALL DEPENDS "${_clovernt_dts}")
endif ()

option(CLOVERNT_BUILD_TESTS "Build CloverCore native unit tests" ON)
if (CLOVERNT_BUILD_TESTS)
    enable_testing()

    add_library(CloverTestBase OBJECT
            src/Core/Modules/EventRuntime.cpp
            src/Core/Modules/Manager.cpp
            src/Core/Plugin/Plugin.cpp
            src/Core/Plugin/Version.cpp
            ${CLOVER_API_SOURCES}
    )
    target_compile_definitions(CloverTestBase PUBLIC
            CloverNT_API_STATIC
            $<$<CONFIG:Debug>:CloverNT_DEBUG>
            ${CloverNT_SYSTEM_MACRO}
            ${CloverNT_ARCH_MACRO}
    )
    target_include_directories(CloverTestBase SYSTEM PUBLIC
            $<TARGET_PROPERTY:CloverNT::Runtime,INTERFACE_INCLUDE_DIRECTORIES>
    )
    target_link_libraries(CloverTestBase PUBLIC nlohmann_json::nlohmann_json clover_sqlite3)
    if (WIN32)
        target_link_libraries(CloverTestBase PUBLIC LLVMDemangle dbghelp)
    elseif (NOT APPLE)
        target_link_libraries(CloverTestBase PUBLIC dl)
    endif ()

    function(clover_add_core_test target)
        add_executable(${target} ${ARGN} $<TARGET_OBJECTS:CloverTestBase>)
        target_link_libraries(${target} PRIVATE CloverTestBase)
        add_test(NAME ${target} COMMAND ${target})
    endfunction()

    clover_add_core_test(CloverEventTests
            tests/EventAndReflectTests.cpp
    )

    clover_add_core_test(CloverBridgeTests
            tests/BridgeAndTransportTests.cpp
            src/Core/Modules/BridgeRuntime.cpp
    )

    clover_add_core_test(CloverPluginTests
            tests/MixedPluginTests.cpp
            src/Core/Modules/PluginRuntime/PluginResolver.cpp
            src/Core/Plugin/JsPlugin.cpp
            src/Core/Plugin/MixedPlugin.cpp
            src/Core/Plugin/NativePlugin.cpp
            src/Core/Plugin/PluginBase.cpp
    )

    clover_add_core_test(CloverStorageTests
            tests/StorageTests.cpp
    )

    clover_add_core_test(CloverEsmResolverTests
            tests/EsmResolverTests.cpp
            src/Core/Modules/PluginRuntime/Bridge/EsmResolver.cpp
    )

    clover_add_core_test(CloverNtProtocolTests
            tests/NtProtocolTests.cpp
            ${CLOVER_NT_PURE_SOURCES}
    )
    if (WIN32)
        target_link_libraries(CloverNtProtocolTests PRIVATE winhttp)
    elseif (APPLE)
        target_link_libraries(CloverNtProtocolTests PRIVATE curl)
    endif ()

    if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
        clover_add_core_test(CloverShimTests
                tests/ShimTests.cpp
                ${CLOVER_SHIM_SOURCES}
        )
        target_include_directories(CloverShimTests PRIVATE
                $<TARGET_PROPERTY:QQNT::QQNT,INTERFACE_INCLUDE_DIRECTORIES>)
        target_link_libraries(CloverShimTests PRIVATE Mortis)
        if (WIN32)
            target_link_libraries(CloverShimTests PRIVATE delayimp)
        endif ()
        target_compile_definitions(CloverShimTests PRIVATE
                $<TARGET_PROPERTY:QQNT::QQNT,INTERFACE_COMPILE_DEFINITIONS>)
    endif ()
endif ()
