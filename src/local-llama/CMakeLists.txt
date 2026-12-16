include(FetchContent)

# server-context is a private upstream API. Retest the in-memory boundary on updates.
set(llama_revision 5acd922cd4bfe0322bdfb310bdab9cb07e5db035)
FetchContent_Declare(gloriosus_llama_upstream
    URL "https://codeload.github.com/ggml-org/llama.cpp/tar.gz/${llama_revision}"
    URL_HASH SHA256=06dba0bc92b246c0bd258170d86dc64a993f8f1970044620056005fa4196f65b
    DOWNLOAD_EXTRACT_TIMESTAMP OFF
)

function(add_local_llama_dependencies)
    # The root build already defines ggml. Both upstream libraries must use that one target.
    set(BUILD_SHARED_LIBS OFF)
    set(LLAMA_USE_SYSTEM_GGML OFF)
    set(LLAMA_BUILD_COMMON ON)
    set(LLAMA_BUILD_SERVER ON)
    set(LLAMA_BUILD_TOOLS ON)
    set(LLAMA_BUILD_APP OFF)
    set(LLAMA_BUILD_EXAMPLES OFF)
    set(LLAMA_BUILD_TESTS OFF)
    set(LLAMA_BUILD_UI OFF)
    set(LLAMA_USE_PREBUILT_UI OFF)
    set(LLAMA_OPENSSL OFF)
    set(LLAMA_SUBPROCESS OFF)
    set(LLAMA_CONNECT OFF)
    set(LLAMA_LLGUIDANCE OFF)
    set(LLAMA_TOOLS_INSTALL OFF)
    # Keep upstream executables and installation rules outside the default build.
    FetchContent_GetProperties(gloriosus_llama_upstream)
    if(NOT gloriosus_llama_upstream_POPULATED)
        cmake_policy(PUSH)
        if(POLICY CMP0169)
            cmake_policy(SET CMP0169 OLD)
        endif()
        FetchContent_Populate(gloriosus_llama_upstream)
        cmake_policy(POP)
        add_subdirectory("${gloriosus_llama_upstream_SOURCE_DIR}"
                         "${gloriosus_llama_upstream_BINARY_DIR}" EXCLUDE_FROM_ALL)
    endif()
endfunction()

add_local_llama_dependencies()
# GNU as in the Flatpak SDK crashes on DWARF from these bundled amalgamations.
# Limit the workaround to the affected translation units.
target_compile_options(vendor-wuffs PRIVATE "$<$<C_COMPILER_ID:GNU>:-g0>")
target_compile_options(cpp-httplib PRIVATE "$<$<CXX_COMPILER_ID:GNU>:-g0>")
FetchContent_GetProperties(gloriosus_llama_upstream SOURCE_DIR llama_source_dir)
find_package(Threads REQUIRED)

add_library(gloriosus-llama-runtime STATIC llama_runtime.cpp)
target_include_directories(gloriosus-llama-runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-llama-runtime PRIVATE llama-common)

add_library(gloriosus-llama-discovery STATIC
    gguf_discovery.cpp
    llama_fit.cpp
    local_profile.cpp
)
target_compile_features(gloriosus-llama-discovery PRIVATE cxx_std_20)
target_include_directories(gloriosus-llama-discovery PRIVATE "${llama_source_dir}/src")
# Read the projector registry from the same pinned source used by the loader.
file(STRINGS "${llama_source_dir}/tools/mtmd/mtmd-impl.h" llama_projector_entries
    REGEX "^[ 	]*[{] PROJECTOR_TYPE_[A-Z0-9_]+,[ 	]+\"[A-Za-z0-9_.-]+\"")
set(llama_projectors "|")
foreach(entry IN LISTS llama_projector_entries)
    string(REGEX REPLACE "^.*\"([A-Za-z0-9_.-]+)\".*$" "\\1" projector "${entry}")
    string(APPEND llama_projectors "${projector}|")
endforeach()
target_compile_definitions(gloriosus-llama-discovery PRIVATE
    GLORIOSUS_LLAMA_PROJECTORS="${llama_projectors}"
    GLORIOSUS_LLAMA_REVISION="${llama_revision}"
)
target_link_libraries(gloriosus-llama-discovery
    PUBLIC gloriosus-api
    PRIVATE gloriosus-llama-runtime llama-common ggml Qt6::Concurrent QCoro6::Core logfault::logfault
)

add_library(gloriosus-llama-chat STATIC local_chat.cpp)
target_compile_features(gloriosus-llama-chat PRIVATE cxx_std_20)
target_include_directories(gloriosus-llama-chat PRIVATE "${llama_source_dir}/tools/server")
target_link_libraries(gloriosus-llama-chat
    PUBLIC gloriosus-api
    PRIVATE gloriosus-llama-runtime gloriosus-llama-discovery server-context Qt6::Concurrent QCoro6::Core Threads::Threads logfault::logfault
)

if(BUILD_TESTING)
    add_executable(gloriosus_local_llama_boundary_test
        boundary_test.cpp
        ../backend/inference/http/sse_parser.cpp
    )
    set_target_properties(gloriosus_local_llama_boundary_test PROPERTIES AUTOMOC OFF AUTOUIC OFF)
    target_compile_features(gloriosus_local_llama_boundary_test PRIVATE cxx_std_20)
    target_include_directories(gloriosus_local_llama_boundary_test PRIVATE
        "${llama_source_dir}/tools/server"
        ../backend/inference/http
    )
    target_link_libraries(gloriosus_local_llama_boundary_test PRIVATE
        gloriosus-llama-runtime server-context vendor::nlohmann whisper Threads::Threads Qt6::Core
    )

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_link_options(gloriosus_local_llama_boundary_test PRIVATE
            "LINKER:-Map,${CMAKE_CURRENT_BINARY_DIR}/local-llama-boundary.map")
    endif()

    set(GLORIOSUS_LLAMA_TEST_GGUF "" CACHE FILEPATH "Local stories260K-f32.gguf fixture for the route probe")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_NM)
        add_test(NAME local_llama_symbols COMMAND ${CMAKE_COMMAND}
            "-Dnm=${CMAKE_NM}" "-Dbinary=$<TARGET_FILE:gloriosus_local_llama_boundary_test>"
            -P "${PROJECT_SOURCE_DIR}/tests/check_local_llama_symbols.cmake")
        set_tests_properties(local_llama_symbols PROPERTIES TIMEOUT 10)
    endif()
    foreach(mode IN ITEMS llama-first whisper-first log-isolation)
        add_test(NAME local_llama_${mode} COMMAND gloriosus_local_llama_boundary_test
            "${mode}" "${GLORIOSUS_LLAMA_TEST_GGUF}"
            "${PROJECT_SOURCE_DIR}/externals/whisper.cpp/models/for-tests-ggml-tiny.en.bin")
        set_tests_properties(local_llama_${mode} PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
    endforeach()
endif()
