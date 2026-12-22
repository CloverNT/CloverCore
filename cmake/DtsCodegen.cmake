include_guard(GLOBAL)

set(_clover_default_generate_dts ON)
if (CMAKE_CROSSCOMPILING)
    set(_clover_default_generate_dts OFF)
elseif (APPLE AND CMAKE_OSX_ARCHITECTURES AND CMAKE_HOST_SYSTEM_PROCESSOR)
    list(GET CMAKE_OSX_ARCHITECTURES 0 _clover_dts_osx_arch)
    if (NOT "${_clover_dts_osx_arch}" STREQUAL "${CMAKE_HOST_SYSTEM_PROCESSOR}")
        set(_clover_default_generate_dts OFF)
    endif ()
endif ()

option(CLOVERNT_GENERATE_DTS "Generate clovernt.gen.d.ts from Alka bindings into the build tree" ${_clover_default_generate_dts})
set(CLOVERNT_DTS_SYNC_PATH "${PROJECT_SOURCE_DIR}/framework/packages/protocol/src/clovernt.gen.d.ts"
        CACHE FILEPATH "Protocol source-tree path updated by the explicit CloverSyncDts target")
set(CLOVERNT_SDK_DTS_SYNC_PATH "${PROJECT_SOURCE_DIR}/framework/packages/sdk/src/clovernt.gen.d.ts"
        CACHE FILEPATH "SDK source-tree path updated by the explicit CloverSyncDts target")

if (CLOVERNT_GENERATE_DTS)
    add_executable(CloverDtsGen "${PROJECT_SOURCE_DIR}/tools/GenCloverntDts.cpp")
    clover_configure_target_visibility(CloverDtsGen)
    target_include_directories(CloverDtsGen PRIVATE
            "${PROJECT_SOURCE_DIR}/include")
    target_compile_definitions(CloverDtsGen PRIVATE CloverNT_API_STATIC)
    target_link_libraries(CloverDtsGen PRIVATE
            CloverNT::CompileOptions
            CloverNT::Libcxx
            Alka::Alka
            CloverNT::Runtime)

    set(_clovernt_dts_generated "${CMAKE_CURRENT_BINARY_DIR}/generated/clovernt.gen.d.ts")
    add_custom_command(
            OUTPUT "${_clovernt_dts_generated}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
            COMMAND CloverDtsGen "${_clovernt_dts_generated}"
            DEPENDS CloverDtsGen
            COMMENT "Generating build-tree clovernt.gen.d.ts from Alka bindings"
            VERBATIM)
    add_custom_target(CloverDts ALL DEPENDS "${_clovernt_dts_generated}")

    add_custom_target(CloverSyncDts
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_clovernt_dts_generated}" "${CLOVERNT_DTS_SYNC_PATH}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_clovernt_dts_generated}" "${CLOVERNT_SDK_DTS_SYNC_PATH}"
            DEPENDS CloverDts
            COMMENT "Syncing generated clovernt.gen.d.ts to ${CLOVERNT_DTS_SYNC_PATH} and ${CLOVERNT_SDK_DTS_SYNC_PATH}"
            VERBATIM)
endif ()
