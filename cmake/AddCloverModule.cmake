include_guard(GLOBAL)

function(clover_add_module target)
    cmake_parse_arguments(ARG "" "" "SOURCES;PUBLIC_DEPS;PRIVATE_DEPS;COMPILE_DEFINITIONS" ${ARGN})

    add_library(${target} OBJECT ${ARG_SOURCES})
    clover_configure_target_visibility(${target})

    target_include_directories(${target}
            PUBLIC
            $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
    )

    target_compile_definitions(${target} PRIVATE
            CloverNT_EXPORTS
            CloverNT_CORE_BUILD
            ${ARG_COMPILE_DEFINITIONS}
    )

    target_link_libraries(${target}
            PUBLIC
            CloverNT::CompileOptions
            CloverNT::Libcxx
            ${ARG_PUBLIC_DEPS}
            PRIVATE
            ${ARG_PRIVATE_DEPS}
    )
endfunction()

function(clover_add_test target)
    cmake_parse_arguments(ARG "" "" "SOURCES;MODULES;DEPS" ${ARGN})

    set(_obj_inputs "")
    foreach (_mod IN LISTS ARG_MODULES)
        list(APPEND _obj_inputs "$<TARGET_OBJECTS:${_mod}>")
    endforeach ()

    add_executable(${target} ${ARG_SOURCES} ${_obj_inputs})
    clover_configure_target_visibility(${target})

    target_include_directories(${target} PRIVATE
            "${PROJECT_SOURCE_DIR}/include"
            "${PROJECT_SOURCE_DIR}/tests"
    )

    target_compile_definitions(${target} PRIVATE CloverNT_API_STATIC)

    target_link_libraries(${target} PRIVATE
            CloverNT::CompileOptions
            CloverNT::Libcxx
            ${ARG_MODULES}
            ${ARG_DEPS}
    )

    add_test(NAME ${target} COMMAND ${target})
endfunction()
