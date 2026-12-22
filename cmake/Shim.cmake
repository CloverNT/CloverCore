include_guard(GLOBAL)

if (UNIX AND NOT TARGET CloverWeakenSym)
    add_executable(CloverWeakenSym "${PROJECT_SOURCE_DIR}/tools/WeakenV8Imports.cpp")
    target_include_directories(CloverWeakenSym PRIVATE "${PROJECT_SOURCE_DIR}/include")
    target_link_libraries(CloverWeakenSym PRIVATE CloverNT::CompileOptions CloverNT::Libcxx)
    if (APPLE AND CMAKE_HOST_SYSTEM_PROCESSOR)
        set_target_properties(CloverWeakenSym PROPERTIES
                OSX_ARCHITECTURES "${CMAKE_HOST_SYSTEM_PROCESSOR}")
    endif ()
endif ()

function(clovernt_target_enable_shim target)
    if (WIN32)
        target_link_libraries(${target} PRIVATE delayimp)
        target_link_options(${target} PRIVATE
                "/DELAYLOAD:QQNT.dll"
                "/DELAYLOAD:QQ.exe"
                "/ignore:4199")
    elseif (APPLE)
        target_link_options(${target} PRIVATE "LINKER:-undefined,dynamic_lookup")
        add_custom_command(TARGET ${target} POST_BUILD
                COMMAND CloverWeakenSym "$<TARGET_FILE:${target}>"
                COMMAND /usr/bin/codesign --force --sign - --timestamp=none "$<TARGET_FILE:${target}>"
                COMMENT "Weakening V8/Node Mach-O imports and signing $<TARGET_FILE_NAME:${target}> for CloverNT::Shim"
                VERBATIM)
    elseif (UNIX)
        target_link_options(${target} PRIVATE "LINKER:-z,lazy")
        add_custom_command(TARGET ${target} POST_BUILD
                COMMAND CloverWeakenSym "$<TARGET_FILE:${target}>"
                COMMENT "Weakening V8/Node dynamic imports in $<TARGET_FILE_NAME:${target}> for CloverNT::Shim"
                VERBATIM)
    endif ()
endfunction()
