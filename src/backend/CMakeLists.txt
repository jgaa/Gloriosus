add_library(gloriosus-backend STATIC storage/database.cpp)
target_include_directories(gloriosus-backend INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-backend
    PUBLIC gloriosus-api
    PRIVATE SQLite::SQLite3 QCoro6::Core logfault::logfault
)
