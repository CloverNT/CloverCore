include_guard(GLOBAL)

add_library(CloverCompileOptions INTERFACE)
add_library(CloverNT::CompileOptions ALIAS CloverCompileOptions)

target_compile_features(CloverCompileOptions INTERFACE cxx_std_23)

if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(CloverCompileOptions INTERFACE
            $<$<COMPILE_LANGUAGE:CXX>:/EHsc>
            $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
            $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>
            $<$<COMPILE_LANGUAGE:CXX>:/bigobj>
            $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:Clang>>:/clang:-Werror=return-type>
            $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:Clang>>:/clang:-Werror=infinite-recursion>
            $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:MSVC>>:/we4715>
            $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:MSVC>>:/we4717>)
else ()
    target_compile_options(CloverCompileOptions INTERFACE
            $<$<COMPILE_LANGUAGE:CXX>:-Werror=return-type>
            $<$<COMPILE_LANGUAGE:CXX>:-Werror=infinite-recursion>)
endif ()

target_compile_definitions(CloverCompileOptions INTERFACE
        CLOVERNT_VERSION_STRING="${CLOVERNT_VERSION_STRING}"
        CLOVERNT_VERSION_FULL="${CLOVERNT_VERSION_FULL}"
        ${CloverNT_SYSTEM_MACRO}
        ${CloverNT_ARCH_MACRO}
        $<$<NOT:$<PLATFORM_ID:Windows>>:CloverNT_SYSTEM_POSIX>
        $<$<PLATFORM_ID:Windows>:WIN32_LEAN_AND_MEAN>
        $<$<PLATFORM_ID:Windows>:NOMINMAX>
        $<$<CONFIG:Debug>:CloverNT_DEBUG>
        $<$<STREQUAL:${CLOVER_RUNTIME_MODE},headless>:CloverNT_HEADLESS_MODE=1>
)

function(clover_configure_target_visibility target)
    set_target_properties(${target} PROPERTIES
            POSITION_INDEPENDENT_CODE ON
            C_VISIBILITY_PRESET hidden
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN ON)
endfunction()
