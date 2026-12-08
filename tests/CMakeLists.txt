qt_add_executable(logmodel_test logmodel_test.cpp)
target_link_libraries(logmodel_test PRIVATE gloriosus-ui-models logfault::logfault)
add_test(NAME logmodel COMMAND logmodel_test)
set_tests_properties(logmodel PROPERTIES TIMEOUT 10)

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
target_link_libraries(model_catalog_test PRIVATE gloriosus-backend gloriosus-ui-models Qt6::Network)
add_test(NAME model_catalog COMMAND model_catalog_test)
set_tests_properties(model_catalog PROPERTIES TIMEOUT 10)

qt_add_executable(sse_parser_test sse_parser_test.cpp)
target_link_libraries(sse_parser_test PRIVATE gloriosus-backend)
add_test(NAME sse_parser COMMAND sse_parser_test)
set_tests_properties(sse_parser PROPERTIES TIMEOUT 5)

qt_add_executable(inference_test inference_test.cpp)
target_link_libraries(inference_test PRIVATE gloriosus-backend Qt6::Network)
add_test(NAME inference COMMAND inference_test)
set_tests_properties(inference PROPERTIES TIMEOUT 15)

qt_add_executable(conversation_test conversation_test.cpp)
target_link_libraries(conversation_test PRIVATE
    gloriosus-backend gloriosus-ui gloriosus-uiplugin QCoro6::Core Qt6::Quick Qt6::QuickControls2 logfault::logfault)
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
