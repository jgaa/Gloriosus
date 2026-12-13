include(FetchContent)

# server-context is a private upstream API. Retest the in-memory boundary on updates.
set(llama_revision 5acd922cd4bfe0322bdfb310bdab9cb07e5db035)
FetchContent_Declare(gloriosus_llama_upstream
    URL "https://codeload.github.com/ggml-org/llama.cpp/tar.gz/${llama_revision}"
    URL_HASH SHA256=06dba0bc92b246c0bd258170d86dc64a993f8f1970044620056005fa4196f65b
    DOWNLOAD_EXTRACT_TIMESTAMP OFF
)

function(add_local_llama_dependencies)
    # Audio already defines ggml. Both upstream libraries must use that one target.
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
FetchContent_GetProperties(gloriosus_llama_upstream SOURCE_DIR llama_source_dir)
find_package(Threads REQUIRED)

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
    server-context vendor::nlohmann whisper Threads::Threads Qt6::Core
)

set(GLORIOSUS_LLAMA_TEST_GGUF "" CACHE FILEPATH "Local stories260K-f32.gguf fixture for the route probe")
if(BUILD_TESTING)
    foreach(mode IN ITEMS llama-first whisper-first log-isolation)
        add_test(NAME local_llama_${mode} COMMAND gloriosus_local_llama_boundary_test
            "${mode}" "${GLORIOSUS_LLAMA_TEST_GGUF}"
            "${PROJECT_SOURCE_DIR}/externals/whisper.cpp/models/for-tests-ggml-tiny.en.bin")
        set_tests_properties(local_llama_${mode} PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
    endforeach()
endif()
