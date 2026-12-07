add_library(gloriosus-backend STATIC
    models/catalog_values.cpp
    models/model_service.cpp
    models/openai_discovery.cpp
    storage/database.cpp
)
target_include_directories(gloriosus-backend INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-backend
    PUBLIC gloriosus-api
    PRIVATE SQLite::SQLite3 QCoro6::Core QCoro6::Network Qt6::Network logfault::logfault
)
