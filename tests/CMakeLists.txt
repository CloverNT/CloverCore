set(_test_sys_libs "")
if (WIN32)
    list(APPEND _test_sys_libs LLVMDemangle dbghelp)
elseif (NOT APPLE)
    list(APPEND _test_sys_libs dl)
endif ()

set(_test_http_libs "")
if (WIN32)
    list(APPEND _test_http_libs winhttp)
elseif (APPLE)
    list(APPEND _test_http_libs curl)
elseif (CURL_FOUND)
    list(APPEND _test_http_libs CURL::libcurl)
endif ()

set(_base_test_modules CloverFoundation CloverUtils CloverStorage CloverEvent)
set(_base_test_deps nlohmann_json::nlohmann_json CloverNT::Sqlite3 CloverNT::Runtime ${_test_sys_libs} ${_test_http_libs})

clover_add_test(CloverEventTests
        SOURCES EventAndReflectTests.cpp
        MODULES ${_base_test_modules}
        DEPS ${_base_test_deps}
)

clover_add_test(CloverBridgeTests
        SOURCES BridgeAndTransportTests.cpp
        MODULES ${_base_test_modules} CloverBridge
        DEPS ${_base_test_deps}
)

clover_add_test(CloverPluginTests
        SOURCES MixedPluginTests.cpp
        MODULES ${_base_test_modules} CloverPluginModel
        DEPS ${_base_test_deps}
)

clover_add_test(CloverStorageTests
        SOURCES StorageTests.cpp
        MODULES ${_base_test_modules}
        DEPS ${_base_test_deps}
)

clover_add_test(CloverEsmResolverTests
        SOURCES EsmResolverTests.cpp
        MODULES ${_base_test_modules} CloverEsmResolver
        DEPS ${_base_test_deps}
)

clover_add_test(CloverNtProtocolTests
        SOURCES NtProtocolTests.cpp
        MODULES ${_base_test_modules} CloverNtProtocol
        DEPS ${_base_test_deps}
)

clover_add_test(CloverHookTests
        SOURCES HookTests.cpp
        MODULES ${_base_test_modules} CloverHook
        DEPS ${_base_test_deps} libhat Mortis $<$<PLATFORM_ID:Windows>:delayimp>
)
if (WIN32)
    target_link_options(CloverHookTests PRIVATE /DELAYLOAD:CloverLoader.dll)
endif ()

if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
    clover_add_test(CloverShimTests
            SOURCES ShimTests.cpp
            MODULES ${_base_test_modules} CloverShim
            DEPS ${_base_test_deps} Mortis $<$<PLATFORM_ID:Windows>:delayimp>
    )
    target_include_directories(CloverShimTests PRIVATE
            $<TARGET_PROPERTY:QQNT::QQNT,INTERFACE_INCLUDE_DIRECTORIES>)
    target_compile_definitions(CloverShimTests PRIVATE
            $<TARGET_PROPERTY:QQNT::QQNT,INTERFACE_COMPILE_DEFINITIONS>)
endif ()
