include_guard(GLOBAL)

if (UNIX AND NOT APPLE AND NOT TARGET CloverWeakenSym)
    add_executable(CloverWeakenSym "${CMAKE_CURRENT_LIST_DIR}/../tools/WeakenV8Imports.cpp")
endif ()

function(clovernt_target_enable_shim target)
    if (WIN32)
        target_link_libraries(${target} PRIVATE delayimp)
        target_link_options(${target} PRIVATE
                "/DELAYLOAD:QQNT.dll"
                "/DELAYLOAD:QQ.exe"
                "/ignore:4199")
    elseif (UNIX AND NOT APPLE)
        target_link_options(${target} PRIVATE "LINKER:-z,lazy")
        add_custom_command(TARGET ${target} POST_BUILD
                COMMAND CloverWeakenSym "$<TARGET_FILE:${target}>"
                COMMENT "Weakening V8/Node dynamic imports in $<TARGET_FILE_NAME:${target}> for CloverNT::Shim"
                VERBATIM)
    endif ()
endfunction()
