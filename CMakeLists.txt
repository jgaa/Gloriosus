cmake_minimum_required(VERSION 3.24)
project(Gloriosus VERSION 0.1.0 LANGUAGES CXX)

find_package(Qt6 6.8 REQUIRED COMPONENTS Quick QuickControls2)
qt_standard_project_setup(REQUIRES 6.8)

if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/externals/logfault/CMakeLists.txt")
    message(FATAL_ERROR "Initialize the logfault submodule with: git submodule update --init externals/logfault")
endif()
add_subdirectory(externals/logfault EXCLUDE_FROM_ALL)
add_subdirectory(src)

install(FILES io.github.jgaa.Gloriosus.desktop DESTINATION share/applications)
