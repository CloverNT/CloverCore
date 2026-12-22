execute_process(COMMAND "${CMAKE_COMMAND}" -E make_directory "${CLOVERCORE_DIST}")

if (APPLE)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E rm -f "${CLOVERCORE_DIST}/${CLOVERCORE_MAIN}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy "${CLOVERCORE_BIN}" "${CLOVERCORE_DIST}/${CLOVERCORE_MAIN}")
    execute_process(COMMAND /usr/bin/codesign --force --sign - --timestamp=none "${CLOVERCORE_DIST}/${CLOVERCORE_MAIN}")
else ()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CLOVERCORE_BIN}" "${CLOVERCORE_DIST}/")
endif ()

if (CLOVER_RUNTIME_MODE STREQUAL "desktop" AND EXISTS "${FRAMEWORK_DIST_DIR}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different
            "${FRAMEWORK_DIST_DIR}" "${CLOVERCORE_DIST}/framework")
else ()
    foreach (_headless_file IN ITEMS clovernt-debug.cjs electron-headless.js)
        if (EXISTS "${FRAMEWORK_DIST_DIR}/${_headless_file}")
            execute_process(COMMAND "${CMAKE_COMMAND}" -E make_directory "${CLOVERCORE_DIST}/framework")
            execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${FRAMEWORK_DIST_DIR}/${_headless_file}" "${CLOVERCORE_DIST}/framework/${_headless_file}")
        endif ()
    endforeach ()
endif ()

if (EXISTS "${SDK_DIST_DIR}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different
            "${SDK_DIST_DIR}" "${CLOVERCORE_DIST}/framework/sdk")
endif ()
