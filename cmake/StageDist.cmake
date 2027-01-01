include_guard(GLOBAL)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CLOVERCORE_MAIN "CloverCore${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(CLOVERCORE_DIST "${PROJECT_BINARY_DIR}/dist/CloverCore")

configure_file("${PROJECT_SOURCE_DIR}/clover.json.in" "${CLOVERCORE_DIST}/clover.json" @ONLY)

set(_clover_stage_renderer_args "")
if (TARGET CloverRenderer)
    list(APPEND _clover_stage_renderer_args
            "-DCLOVERRENDERER_BIN=$<TARGET_FILE:CloverRenderer>"
            "-DCLOVERRENDERER_MAIN=CloverRenderer${CMAKE_SHARED_LIBRARY_SUFFIX}")
    add_dependencies(CloverCore CloverRenderer)
endif ()

add_custom_command(TARGET CloverCore POST_BUILD
        COMMAND ${CMAKE_COMMAND}
        "-DCLOVER_RUNTIME_MODE=${CLOVER_RUNTIME_MODE}"
        "-DCLOVERCORE_BIN=$<TARGET_FILE:CloverCore>"
        "-DCLOVERCORE_MAIN=${CLOVERCORE_MAIN}"
        ${_clover_stage_renderer_args}
        "-DCLOVERCORE_DIST=${CLOVERCORE_DIST}"
        "-DFRAMEWORK_DIST_DIR=${PROJECT_SOURCE_DIR}/framework/dist/framework"
        "-DSDK_DIST_DIR=${PROJECT_SOURCE_DIR}/framework/dist/sdk"
        -P "${CMAKE_CURRENT_LIST_DIR}/StageFrameworkScript.cmake"
        COMMENT "Staging CloverCore distribution into ${CLOVERCORE_DIST}"
        VERBATIM)

set(_clover_install_targets CloverCore CloverCompileOptions)
if (TARGET CloverRenderer)
    list(APPEND _clover_install_targets CloverRenderer)
endif ()

install(TARGETS ${_clover_install_targets}
        EXPORT CloverCoreTargets
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")

install(DIRECTORY "${PROJECT_SOURCE_DIR}/include/CloverNT"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        PATTERN "Core" EXCLUDE)

set(_clover_cmakedir "${CMAKE_INSTALL_LIBDIR}/cmake/CloverCore")
install(EXPORT CloverCoreTargets
        FILE CloverCoreTargets.cmake
        NAMESPACE CloverNT::
        DESTINATION "${_clover_cmakedir}")

configure_package_config_file(
        "${CMAKE_CURRENT_LIST_DIR}/CloverCoreConfig.cmake.in"
        "${PROJECT_BINARY_DIR}/CloverCoreConfig.cmake"
        INSTALL_DESTINATION "${_clover_cmakedir}")

write_basic_package_version_file(
        "${PROJECT_BINARY_DIR}/CloverCoreConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMinorVersion)

install(FILES
        "${PROJECT_BINARY_DIR}/CloverCoreConfig.cmake"
        "${PROJECT_BINARY_DIR}/CloverCoreConfigVersion.cmake"
        DESTINATION "${_clover_cmakedir}")
