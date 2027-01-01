set(_test_sys_libs "")
if (WIN32)
    list(APPEND _test_sys_libs LLVMDemangle dbghelp advapi32)
elseif (NOT APPLE)
    list(APPEND _test_sys_libs dl)
endif ()

set(_base_test_modules CloverFoundation CloverUtils CloverStorage CloverEvent)
set(_base_test_deps nlohmann_json::nlohmann_json CloverNT::Sqlite3 CloverNT::Runtime ${_test_sys_libs} ${CLOVER_HTTP_SYS_LIBS})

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

clover_add_test(CloverCommandTests
        SOURCES CommandTests.cpp
        MODULES ${_base_test_modules} CloverNtProtocol CloverCommand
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

if (CLOVER_RUNTIME_MODE STREQUAL "headless")
    clover_add_test(CloverJsHookTests
            SOURCES JsHookTests.cpp
            MODULES ${_base_test_modules} CloverBridge CloverBridgeV8 CloverHook CloverJsHook
            DEPS ${_base_test_deps} libhat Mortis ${CLOVER_NODE_TARGET} $<$<PLATFORM_ID:Windows>:delayimp>
    )
    if (WIN32)
        target_link_options(CloverJsHookTests PRIVATE /DELAYLOAD:CloverLoader.dll)
        add_custom_command(TARGET CloverJsHookTests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_RUNTIME_DLLS:CloverJsHookTests>"
                "$<TARGET_FILE_DIR:CloverJsHookTests>"
                COMMAND_EXPAND_LISTS)
    endif ()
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

    add_library(TestRendererPluginFixture SHARED TestRendererPluginFixture.cpp)
    clover_configure_target_visibility(TestRendererPluginFixture)
    set_target_properties(TestRendererPluginFixture PROPERTIES PREFIX "")
    target_link_libraries(TestRendererPluginFixture PRIVATE CloverNT::Renderer CloverNT::Libcxx)

    add_executable(CloverRendererPluginTests RendererPluginTests.cpp)
    clover_configure_target_visibility(CloverRendererPluginTests)
    target_include_directories(CloverRendererPluginTests PRIVATE
            "${PROJECT_SOURCE_DIR}/include"
            "${PROJECT_SOURCE_DIR}/tests"
            $<TARGET_PROPERTY:${CLOVER_NODE_TARGET},INTERFACE_INCLUDE_DIRECTORIES>)
    target_compile_definitions(CloverRendererPluginTests PRIVATE
            $<TARGET_PROPERTY:${CLOVER_NODE_TARGET},INTERFACE_COMPILE_DEFINITIONS>)
    target_link_libraries(CloverRendererPluginTests PRIVATE CloverNT::Renderer CloverNT::Libcxx)
    add_dependencies(CloverRendererPluginTests TestRendererPluginFixture)
    if (WIN32)
        add_custom_command(TARGET CloverRendererPluginTests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:CloverRenderer>"
                "$<TARGET_FILE_DIR:CloverRendererPluginTests>"
                VERBATIM)
    endif ()
    add_test(NAME CloverRendererPluginTests COMMAND CloverRendererPluginTests)
endif ()
