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
    add_subdirectory("${PROJECT_SOURCE_DIR}/externals/whisper.cpp" whisper EXCLUDE_FROM_ALL)
endfunction()

add_whisper_dependencies()

add_library(gloriosus-audio STATIC
    local_transcriber.cpp
    microphone_recorder.cpp
    model_download.cpp
)
target_include_directories(gloriosus-audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-audio
    PUBLIC gloriosus-api Qt6::Multimedia
    PRIVATE Qt6::Concurrent Qt6::Network QCoro6::Core QCoro6::Network whisper logfault::logfault
)
