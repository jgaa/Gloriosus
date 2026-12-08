if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
   NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64)$")
    return()
endif()

if(NOT EXISTS "${PROJECT_SOURCE_DIR}/externals/luau/CMakeLists.txt")
    message(FATAL_ERROR "Initialize the Luau submodule with: git submodule update --init externals/luau")
endif()

set(LUAU_BUILD_CLI OFF)
set(LUAU_BUILD_TESTS OFF)
set(LUAU_BUILD_WEB OFF)
set(LUAU_BUILD_SHARED OFF)
add_subdirectory("${PROJECT_SOURCE_DIR}/externals/luau" luau EXCLUDE_FROM_ALL)

add_executable(gloriosus-luau-worker worker.cpp sandbox.cpp)
target_compile_features(gloriosus-luau-worker PRIVATE cxx_std_20)
target_link_libraries(gloriosus-luau-worker PRIVATE Qt6::Core Luau.Compiler Luau.VM)
set_target_properties(gloriosus-luau-worker PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
install(TARGETS gloriosus-luau-worker RUNTIME DESTINATION bin)
