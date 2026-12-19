# Fixes dependent template member disambiguation in Alka headers required by AppleClang 21+.
# Invoked as FetchContent PATCH_COMMAND in the populated Alka source directory (or with -DSOURCE_DIR=<dir>).

if (NOT DEFINED SOURCE_DIR OR "${SOURCE_DIR}" STREQUAL "")
    set(SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
endif ()

function(_clover_patch_file rel_path old_str new_str)
    set(_target "${SOURCE_DIR}/${rel_path}")
    if (NOT EXISTS "${_target}")
        return()
    endif ()
    file(READ "${_target}" _content)
    string(FIND "${_content}" "${old_str}" _pos)
    if (NOT _pos EQUAL -1)
        string(REPLACE "${old_str}" "${new_str}" _patched "${_content}")
        file(WRITE "${_target}" "${_patched}")
    endif ()
endfunction()

_clover_patch_file(
    "include/Alka/Js/Task.hpp"
    "local.As<v8::Promise>()"
    "local.template As<v8::Promise>()"
)

_clover_patch_file(
    "include/Alka/Binding/Overridable.hpp"
    "state->mValue.Get(isolate).As<v8::Object>()"
    "state->mValue.Get(isolate).template As<v8::Object>()"
)
