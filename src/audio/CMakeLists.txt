function(build_whisper_with_shared_logging source_dir)
    # The application owns the GGML logger when both engines are present. Keep
    # Whisper's own logger, but remove its two writes to the shared GGML logger.
    # Verify both call sites before compiling a patched build-tree copy.
    set(original "${source_dir}/src/whisper.cpp")
    set(patched "${CMAKE_CURRENT_BINARY_DIR}/shared-ggml/whisper.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
    file(READ "${original}" source)
    string(REGEX MATCHALL "ggml_log_set[(]" ggml_setters "${source}")
    list(LENGTH ggml_setters setter_count)
    set(init_log "static ggml_backend_t whisper_backend_init_gpu(const whisper_context_params & params) {\n    ggml_log_set(g_state.log_callback, g_state.log_callback_user_data);")
    set(api_log "    g_state.log_callback_user_data = user_data;\n    ggml_log_set(g_state.log_callback, g_state.log_callback_user_data);")
    string(FIND "${source}" "${init_log}" init_position)
    string(FIND "${source}" "${api_log}" api_position)
    if(NOT setter_count EQUAL 2 OR init_position LESS 0 OR api_position LESS 0)
        message(FATAL_ERROR "Retest the pinned Whisper logging patch against the current source")
    endif()
    string(REPLACE "\n    ggml_log_set(g_state.log_callback, g_state.log_callback_user_data);" "" source "${source}")
    if(EXISTS "${patched}")
        file(READ "${patched}" existing)
    endif()
    if(NOT source STREQUAL existing)
        file(WRITE "${patched}" "${source}")
    endif()

    get_target_property(sources whisper SOURCES)
    if(NOT "whisper.cpp" IN_LIST sources)
        message(FATAL_ERROR "Retest the pinned Whisper source list")
    endif()
    list(REMOVE_ITEM sources whisper.cpp)
    set_property(TARGET whisper PROPERTY SOURCES "${sources};${patched}")
endfunction()

function(add_whisper_dependencies)
    if(NOT TARGET ggml)
        message(FATAL_ERROR "Configure the shared GGML target before Whisper")
    endif()
    if(NOT EXISTS "${PROJECT_SOURCE_DIR}/externals/whisper.cpp/CMakeLists.txt")
        message(FATAL_ERROR "Initialize the submodule with: git submodule update --init externals/whisper.cpp")
    endif()
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_STATIC_LIBS ON)
    set(WHISPER_USE_SYSTEM_GGML OFF)
    set(WHISPER_BUILD_IS_DEV OFF)
    set(WHISPER_BUILD_TESTS OFF)
    set(WHISPER_BUILD_EXAMPLES OFF)
    set(WHISPER_BUILD_SERVER OFF)
    set(source_dir "${PROJECT_SOURCE_DIR}/externals/whisper.cpp")
    add_subdirectory("${source_dir}" whisper EXCLUDE_FROM_ALL)
    if(GLORIOSUS_LOCAL_LLAMA)
        build_whisper_with_shared_logging("${source_dir}")
    endif()
endfunction()

add_whisper_dependencies()

add_library(gloriosus-model-artifact STATIC model_download.cpp)
target_include_directories(gloriosus-model-artifact PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-model-artifact PUBLIC gloriosus-api)

add_library(gloriosus-audio STATIC
    local_transcriber.cpp
    microphone_recorder.cpp
    transcript_capture.cpp
    transcript_store.cpp
)
target_include_directories(gloriosus-audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-audio
    PUBLIC gloriosus-api Qt6::Multimedia gloriosus-model-artifact
    PRIVATE SQLite::SQLite3 Qt6::Concurrent QCoro6::Core whisper logfault::logfault
)

if(GLORIOSUS_LOCAL_LLAMA)
    target_compile_definitions(gloriosus-audio PRIVATE GLORIOSUS_LOCAL_LLAMA=1)
    target_link_libraries(gloriosus-audio PRIVATE gloriosus-llama-runtime)
endif()
