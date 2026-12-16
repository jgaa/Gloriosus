add_subdirectory(tools/luau)

add_library(gloriosus-backend STATIC
    agent/runtime.cpp
    assistant/service.cpp
    conversation/conversation_service.cpp
    conversation/history.cpp
    context/manager.cpp
    context/compactor.cpp
    execution/execution_registry.cpp
    inference/accounting.cpp
    inference/http/http_transport.cpp
    inference/http/sse_parser.cpp
    inference/inference_service.cpp
    inference/openai_compatible/chat_request.cpp
    inference/openai_compatible/chat_response.cpp
    inference/openai_compatible/model_discovery.cpp
    inference/openai_compatible/openai_provider.cpp
    media/attachments.cpp
    media/transcript_cleanup.cpp
    models/catalog_values.cpp
    models/hugging_face_repository.cpp
    models/hugging_face_metadata.cpp
    models/inference_options.cpp
    models/model_service.cpp
    models/package_store.cpp
    models/package_transfer.cpp
    models/download_queue.cpp
    prompts/expansion.cpp
    storage/database.cpp
    translation/service.cpp
    tools/approvals.cpp
    tools/call_log.cpp
    tools/controlled_http.cpp
    tools/gateway.cpp
    tools/luau_provider.cpp
    tools/mcp/client.cpp
    tools/mcp/service.cpp
    tools/native.cpp
    tools/network_proxy.cpp
    tools/schema.cpp
    tools/search_sources.cpp
    tools/web.cpp
    tools/web_content.cpp
)
target_compile_definitions(gloriosus-backend PRIVATE GLORIOSUS_DEFAULT_SEARCH_PROVIDER="${GLORIOSUS_DEFAULT_SEARCH_PROVIDER}")
target_include_directories(gloriosus-backend INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-backend
    PUBLIC gloriosus-api logfault::logfault
    PRIVATE gloriosus-model-artifact Qt6::Concurrent SQLite::SQLite3 QCoro6::Core QCoro6::Network Qt6::Network
)

qt_add_resources(gloriosus-backend assistant_personalities
    PREFIX "/assistants" BASE assistant FILES assistant/personalities.json
)

if(GLORIOSUS_LOCAL_LLAMA)
    target_sources(gloriosus-backend PRIVATE inference/embedded_llama_provider.cpp)
    target_compile_definitions(gloriosus-backend PRIVATE GLORIOSUS_LOCAL_LLAMA=1)
    target_include_directories(gloriosus-backend PRIVATE ../local-llama)
    target_link_libraries(gloriosus-backend PRIVATE gloriosus-llama-discovery gloriosus-llama-chat)
endif()
