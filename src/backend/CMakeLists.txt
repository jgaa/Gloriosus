add_library(gloriosus-backend STATIC
    execution/execution_registry.cpp
    inference/accounting.cpp
    inference/http/http_transport.cpp
    inference/http/sse_parser.cpp
    inference/inference_service.cpp
    inference/openai_compatible/chat_request.cpp
    inference/openai_compatible/chat_response.cpp
    inference/openai_compatible/model_discovery.cpp
    inference/openai_compatible/openai_provider.cpp
    models/catalog_values.cpp
    models/model_service.cpp
    storage/database.cpp
)
target_include_directories(gloriosus-backend INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-backend
    PUBLIC gloriosus-api
    PRIVATE SQLite::SQLite3 QCoro6::Core QCoro6::Network Qt6::Network logfault::logfault
)
