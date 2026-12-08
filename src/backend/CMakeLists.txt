add_subdirectory(tools/luau)

add_library(gloriosus-backend STATIC
    agent/runtime.cpp
    conversation/conversation_service.cpp
    conversation/history.cpp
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
    prompts/expansion.cpp
    storage/database.cpp
    tools/approvals.cpp
    tools/call_log.cpp
    tools/gateway.cpp
    tools/luau_provider.cpp
    tools/mcp/client.cpp
    tools/mcp/service.cpp
    tools/native.cpp
    tools/schema.cpp
    tools/web.cpp
)
target_include_directories(gloriosus-backend INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-backend
    PUBLIC gloriosus-api logfault::logfault
    PRIVATE SQLite::SQLite3 QCoro6::Core QCoro6::Network Qt6::Network
)
