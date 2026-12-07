set(app_source_dir "${PROJECT_SOURCE_DIR}/src/app")

qt_add_executable(logmodel_test logmodel_test.cpp "${app_source_dir}/logmodel.cpp" "${app_source_dir}/logmodel.h")
target_compile_features(logmodel_test PRIVATE cxx_std_20)
target_include_directories(logmodel_test PRIVATE "${app_source_dir}")
target_link_libraries(logmodel_test PRIVATE Qt6::Qml gloriosus_headers logfault::logfault)
add_test(NAME logmodel COMMAND logmodel_test)
set_tests_properties(logmodel PROPERTIES TIMEOUT 10)

qt_add_executable(themes_test themes_test.cpp "${app_source_dir}/themes.cpp" "${app_source_dir}/themes.h")
target_compile_features(themes_test PRIVATE cxx_std_20)
target_include_directories(themes_test PRIVATE "${app_source_dir}")
target_link_libraries(themes_test PRIVATE Qt6::Quick Qt6::QuickControls2)
if(TARGET gloriosus_kde_colors)
    target_link_libraries(themes_test PRIVATE gloriosus_kde_colors)
endif()

add_test(NAME themes COMMAND themes_test)
set_tests_properties(themes PROPERTIES
    TIMEOUT 10
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software"
)
