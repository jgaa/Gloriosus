qt_add_executable(logmodel_test logmodel_test.cpp)
target_link_libraries(logmodel_test PRIVATE gloriosus-ui-models logfault::logfault)
add_test(NAME logmodel COMMAND logmodel_test)
set_tests_properties(logmodel PROPERTIES TIMEOUT 10)

qt_add_executable(status_messages_test status_messages_test.cpp)
target_link_libraries(status_messages_test PRIVATE gloriosus-ui-models Qt6::Gui)
add_test(NAME status_messages COMMAND status_messages_test)
set_tests_properties(status_messages PROPERTIES TIMEOUT 10)

qt_add_executable(themes_test themes_test.cpp)
target_link_libraries(themes_test PRIVATE gloriosus-ui-models Qt6::Quick Qt6::QuickControls2)
if(TARGET gloriosus_kde_colors)
    target_link_libraries(themes_test PRIVATE gloriosus_kde_colors)
endif()

add_test(NAME themes COMMAND themes_test)
set_tests_properties(themes PROPERTIES
    TIMEOUT 10
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software"
)

qt_add_executable(storage_test storage_test.cpp)
target_link_libraries(storage_test PRIVATE gloriosus-backend SQLite::SQLite3)
add_test(NAME storage COMMAND storage_test)
set_tests_properties(storage PROPERTIES TIMEOUT 15)

qt_add_executable(profile_startup_test profile_startup_test.cpp)
target_link_libraries(profile_startup_test PRIVATE Qt6::Core)
add_dependencies(profile_startup_test gloriosus)
add_test(NAME profile_startup COMMAND profile_startup_test "$<TARGET_FILE:gloriosus>")
set_tests_properties(profile_startup PROPERTIES
    TIMEOUT 30
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software"
)

qt_add_executable(model_catalog_test model_catalog_test.cpp)
target_compile_definitions(model_catalog_test PRIVATE GLORIOSUS_TEST_EMBEDDED=$<BOOL:${GLORIOSUS_LOCAL_LLAMA}>)
target_link_libraries(model_catalog_test PRIVATE gloriosus-backend gloriosus-ui-models Qt6::Network QCoro6::Core)
add_test(NAME model_catalog COMMAND model_catalog_test)
set_tests_properties(model_catalog PROPERTIES TIMEOUT 10)

qt_add_executable(sse_parser_test sse_parser_test.cpp)
target_link_libraries(sse_parser_test PRIVATE gloriosus-backend)
add_test(NAME sse_parser COMMAND sse_parser_test)
set_tests_properties(sse_parser PROPERTIES TIMEOUT 5)

qt_add_executable(attachments_test attachments_test.cpp)
target_link_libraries(attachments_test PRIVATE gloriosus-backend QCoro6::Core)
add_test(NAME attachments COMMAND attachments_test)
set_tests_properties(attachments PROPERTIES TIMEOUT 10)

qt_add_executable(inference_test inference_test.cpp)
target_link_libraries(inference_test PRIVATE gloriosus-backend Qt6::Network QCoro6::Core)
add_test(NAME inference COMMAND inference_test)
set_tests_properties(inference PROPERTIES TIMEOUT 15)

qt_add_executable(conversation_test conversation_test.cpp)
target_include_directories(conversation_test PRIVATE "${PROJECT_SOURCE_DIR}/src/app")
target_link_libraries(conversation_test PRIVATE
    gloriosus-backend gloriosus-ui gloriosus-uiplugin QCoro6::Core Qt6::Quick Qt6::QuickControls2 Qt6::Network logfault::logfault)
add_test(NAME conversation COMMAND conversation_test)
set_tests_properties(conversation PROPERTIES
    TIMEOUT 10
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software"
)

qt_add_executable(tools_test tools_test.cpp)
target_link_libraries(tools_test PRIVATE gloriosus-backend QCoro6::Core SQLite::SQLite3 Qt6::Network)
if(TARGET gloriosus-luau-worker)
    add_dependencies(tools_test gloriosus-luau-worker)
    add_test(NAME tools COMMAND tools_test "$<TARGET_FILE:gloriosus-luau-worker>")
else()
    add_test(NAME tools COMMAND tools_test)
endif()
set_tests_properties(tools PROPERTIES TIMEOUT 15)

qt_add_executable(mcp_stdio_fixture mcp_stdio_fixture.cpp)
target_link_libraries(mcp_stdio_fixture PRIVATE Qt6::Core)
target_compile_features(mcp_stdio_fixture PRIVATE cxx_std_20)

qt_add_executable(mcp_test mcp_test.cpp)
target_link_libraries(mcp_test PRIVATE gloriosus-backend Qt6::Network QCoro6::Core)
add_dependencies(mcp_test mcp_stdio_fixture)
add_test(NAME mcp COMMAND mcp_test "$<TARGET_FILE:mcp_stdio_fixture>")
set_tests_properties(mcp PROPERTIES TIMEOUT 20)

qt_add_executable(network_proxy_test network_proxy_test.cpp)
target_compile_definitions(network_proxy_test PRIVATE GLORIOSUS_DEFAULT_SEARCH_PROVIDER="${GLORIOSUS_DEFAULT_SEARCH_PROVIDER}")
target_link_libraries(network_proxy_test PRIVATE gloriosus-backend Qt6::Network QCoro6::Core ${CMAKE_DL_LIBS})
add_test(NAME network_proxy COMMAND network_proxy_test)
set_tests_properties(network_proxy PROPERTIES TIMEOUT 20)

qt_add_executable(model_repository_test model_repository_test.cpp)
target_link_libraries(model_repository_test PRIVATE gloriosus-backend Qt6::Network QCoro6::Core)
add_test(NAME model_repository COMMAND model_repository_test)
set_tests_properties(model_repository PROPERTIES TIMEOUT 15)

qt_add_executable(model_download_test model_download_test.cpp)
target_link_libraries(model_download_test PRIVATE gloriosus-backend SQLite::SQLite3 Qt6::Network QCoro6::Core)
add_test(NAME model_download COMMAND model_download_test)
set_tests_properties(model_download PROPERTIES TIMEOUT 45)

qt_add_executable(model_hub_desktop_test model_hub_desktop_test.cpp)
target_link_libraries(model_hub_desktop_test PRIVATE gloriosus-ui gloriosus-uiplugin gloriosus-backend
    QCoro6::Core Qt6::Quick Qt6::QuickControls2)
add_test(NAME model_hub_desktop COMMAND model_hub_desktop_test)
set_tests_properties(model_hub_desktop PROPERTIES TIMEOUT 20
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")

qt_add_executable(audio_test audio_test.cpp)
target_link_libraries(audio_test PRIVATE gloriosus-audio)
add_test(NAME audio COMMAND audio_test)
set_tests_properties(audio PROPERTIES TIMEOUT 20)

qt_add_executable(transcript_test transcript_test.cpp)
target_link_libraries(transcript_test PRIVATE gloriosus-audio gloriosus-backend QCoro6::Core SQLite::SQLite3)
add_test(NAME transcript COMMAND transcript_test)
set_tests_properties(transcript PROPERTIES TIMEOUT 60)

qt_add_executable(assistant_test assistant_test.cpp)
target_include_directories(assistant_test PRIVATE "${PROJECT_SOURCE_DIR}/src/app")
target_link_libraries(assistant_test PRIVATE gloriosus-backend gloriosus-ui gloriosus-uiplugin
    SQLite::SQLite3 QCoro6::Core Qt6::Quick Qt6::QuickControls2 Qt6::Network)
add_test(NAME assistants COMMAND assistant_test "${CMAKE_CURRENT_BINARY_DIR}/assistant-screenshots")
set_tests_properties(assistants PROPERTIES
    TIMEOUT 25
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")

add_executable(context_selection_test context_selection_test.cpp)
target_compile_features(context_selection_test PRIVATE cxx_std_20)
target_include_directories(context_selection_test PRIVATE ../include)
add_test(NAME context_selection COMMAND context_selection_test)
set_tests_properties(context_selection PROPERTIES TIMEOUT 5)

qt_add_executable(context_lifecycle_test context_lifecycle_test.cpp)
target_link_libraries(context_lifecycle_test PRIVATE gloriosus-backend QCoro6::Core)
add_test(NAME context_lifecycle COMMAND context_lifecycle_test)
set_tests_properties(context_lifecycle PROPERTIES TIMEOUT 20)

if(TARGET gloriosus-llama-discovery)
    add_executable(local_gguf_discovery_test local_gguf_discovery_test.cpp)
    target_include_directories(local_gguf_discovery_test PRIVATE ../src/local-llama)
    target_link_libraries(local_gguf_discovery_test PRIVATE gloriosus-llama-discovery gloriosus-backend QCoro6::Core)
    add_test(NAME local_gguf_discovery COMMAND local_gguf_discovery_test)
    set_tests_properties(local_gguf_discovery PROPERTIES TIMEOUT 10)
endif()

if(GLORIOSUS_LOCAL_LLAMA)
    add_test(NAME embedded_private_inference COMMAND inference_test --embedded "${GLORIOSUS_LLAMA_TEST_GGUF}")
    set_tests_properties(embedded_private_inference PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME embedded_split_inference COMMAND inference_test --embedded "${GLORIOSUS_LLAMA_TEST_GGUF}"
        "$<TARGET_FILE:llama-gguf-split>")
    add_dependencies(inference_test llama-gguf-split)
    set_tests_properties(embedded_split_inference PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME embedded_settings COMMAND conversation_test --embedded-settings)
    set_tests_properties(embedded_settings PROPERTIES TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
endif()
