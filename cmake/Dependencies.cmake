include_guard(GLOBAL)
include(FetchContent)

set(SQLITE3_SOURCE_DIR "" CACHE PATH "Optional path to a local SQLite amalgamation directory containing sqlite3.c and sqlite3.h")
if (NOT "${SQLITE3_SOURCE_DIR}" STREQUAL "")
    file(TO_CMAKE_PATH "${SQLITE3_SOURCE_DIR}" _sqlite3_src_dir)
    if (NOT EXISTS "${_sqlite3_src_dir}/sqlite3.c" OR NOT EXISTS "${_sqlite3_src_dir}/sqlite3.h")
        message(FATAL_ERROR "SQLITE3_SOURCE_DIR='${_sqlite3_src_dir}' does not contain sqlite3.c and sqlite3.h")
    endif ()
else ()
    FetchContent_Declare(
            sqlite3_amalgamation
            URL https://www.sqlite.org/2025/sqlite-amalgamation-3490100.zip
            URL_HASH SHA256=6cebd1d8403fc58c30e93939b246f3e6e58d0765a5cd50546f16c00fd805d2c3
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(sqlite3_amalgamation)
    set(_sqlite3_src_dir "${sqlite3_amalgamation_SOURCE_DIR}")
endif ()

add_library(clover_sqlite3 STATIC "${_sqlite3_src_dir}/sqlite3.c")
add_library(CloverNT::Sqlite3 ALIAS clover_sqlite3)
target_include_directories(clover_sqlite3 SYSTEM PUBLIC "${_sqlite3_src_dir}")
clover_configure_target_visibility(clover_sqlite3)
target_compile_definitions(clover_sqlite3 PRIVATE
        SQLITE_THREADSAFE=1
        SQLITE_ENABLE_FTS5
        SQLITE_ENABLE_JSON1
        SQLITE_ENABLE_MATH_FUNCTIONS
        SQLITE_ENABLE_STAT4
        SQLITE_DEFAULT_MEMSTATUS=0
        SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
        SQLITE_LIKE_DOESNT_MATCH_BLOBS
        SQLITE_MAX_EXPR_DEPTH=0
        SQLITE_OMIT_DEPRECATED
        SQLITE_OMIT_LOAD_EXTENSION
        SQLITE_OMIT_SHARED_CACHE
        SQLITE_USE_ALLOCA)
if (WIN32)
    target_compile_definitions(clover_sqlite3 PRIVATE "SQLITE_API=")
else ()
    target_compile_definitions(clover_sqlite3 PRIVATE "SQLITE_API=__attribute__((visibility(\"hidden\")))")
endif ()
if (CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(clover_sqlite3 PRIVATE /w -Wno-unused-command-line-argument)
else ()
    target_compile_options(clover_sqlite3 PRIVATE -w)
endif ()

set(LIBHAT_INSTALL_TARGET OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
        libhat
        GIT_REPOSITORY https://github.com/BasedInc/libhat.git
        GIT_TAG v0.11.1
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL
)

FetchContent_Declare(
        nlohmann_json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG v3.12.0
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL
)

set(MORTIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MORTIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(MORTIS_GIT_TAG "19d23e533c84781d06704c8a6a33c0b6fccdce20" CACHE STRING "Pinned Mortis git commit")
FetchContent_Declare(
        Mortis
        GIT_REPOSITORY https://github.com/SingerBallad/Mortis.git
        GIT_TAG ${MORTIS_GIT_TAG}
        EXCLUDE_FROM_ALL
)

set(ALKA_V8_TARGET ${CLOVER_NODE_TARGET})
set(ALKA_BUILD_ENGINE OFF CACHE BOOL "" FORCE)
set(ALKA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ALKA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ALKA_INSTALL OFF CACHE BOOL "" FORCE)

set(_alka_default_local "")
if (EXISTS "${PROJECT_SOURCE_DIR}/../Alka/CMakeLists.txt")
    file(TO_CMAKE_PATH "${PROJECT_SOURCE_DIR}/../Alka" _alka_default_local)
endif ()
set(ALKA_SOURCE_DIR "${_alka_default_local}" CACHE PATH "Optional local path to Alka repository")

FetchContent_MakeAvailable(libhat nlohmann_json Mortis)

if (NOT "${ALKA_SOURCE_DIR}" STREQUAL "" AND EXISTS "${ALKA_SOURCE_DIR}/CMakeLists.txt")
    message(STATUS "CloverCore: using local Alka workspace at ${ALKA_SOURCE_DIR}")
    add_subdirectory("${ALKA_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/_deps/alka-local" EXCLUDE_FROM_ALL)
else ()
    set(ALKA_GIT_TAG "ae3f3e60f15f519bda0a5c39e9839dc9e7001322" CACHE STRING "Pinned Alka git commit")
    FetchContent_Declare(
            Alka
            GIT_REPOSITORY https://github.com/SingerBallad/Alka.git
            GIT_TAG ${ALKA_GIT_TAG}
            EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(Alka)
endif ()

target_compile_definitions(Alka PUBLIC ALKA_CONTEXT_EMBEDDER_SLOT=30 ALKA_HAS_CPPGC=0)

foreach (_cxx_dep_tgt IN ITEMS libhat Mortis Alka)
    if (TARGET ${_cxx_dep_tgt})
        target_use_libcxx(${_cxx_dep_tgt})
        clover_configure_target_visibility(${_cxx_dep_tgt})
    endif ()
endforeach ()

if (WIN32)
    find_package(Git REQUIRED)
    FetchContent_Declare(
            LLVMDemangle
            DOWNLOAD_COMMAND ${CMAKE_COMMAND} -E rm -rf <SOURCE_DIR>
            COMMAND ${GIT_EXECUTABLE} clone --depth 1 --filter=blob:none --sparse --branch llvmorg-22.1.8
            https://github.com/llvm/llvm-project.git <SOURCE_DIR>
            COMMAND ${GIT_EXECUTABLE} -C <SOURCE_DIR> sparse-checkout set llvm/include/llvm/Demangle llvm/lib/Demangle
    )
    FetchContent_MakeAvailable(LLVMDemangle)
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/_llvm_demangle/llvm/Config/llvm-config.h" CONTENT "")
    add_library(LLVMDemangle STATIC
            "${llvmdemangle_SOURCE_DIR}/llvm/lib/Demangle/ItaniumDemangle.cpp"
            "${llvmdemangle_SOURCE_DIR}/llvm/lib/Demangle/MicrosoftDemangle.cpp"
            "${llvmdemangle_SOURCE_DIR}/llvm/lib/Demangle/MicrosoftDemangleNodes.cpp"
    )
    target_include_directories(LLVMDemangle SYSTEM PUBLIC
            "${llvmdemangle_SOURCE_DIR}/llvm/include"
            "${CMAKE_BINARY_DIR}/_llvm_demangle"
    )
    target_use_libcxx(LLVMDemangle)
    clover_configure_target_visibility(LLVMDemangle)
endif ()
