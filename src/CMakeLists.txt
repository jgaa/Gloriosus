qt_add_executable(gloriosus main.cpp)
target_compile_features(gloriosus PRIVATE cxx_std_20)
target_compile_definitions(gloriosus PRIVATE GLORIOSUS_VERSION="${PROJECT_VERSION}")
target_link_libraries(gloriosus PRIVATE Qt6::Quick Qt6::QuickControls2 logfault::logfault)

# Shared Qt loads QML plugins from the installed Qt runtime.
get_target_property(qt_quick_type Qt6::Quick TYPE)
if(qt_quick_type STREQUAL "SHARED_LIBRARY")
    set(qml_import_scan NO_IMPORT_SCAN)
endif()

qt_add_qml_module(gloriosus
    ${qml_import_scan}
    URI Gloriosus
    QML_FILES
        qml/Main.qml
        qml/NavigationButton.qml
        qml/RoundedToolTip.qml
        qml/FeaturePane.qml
        qml/AboutDialog.qml
        qml/SettingsDialog.qml
    RESOURCES
        qml/icons/chat.svg
        qml/icons/translate.svg
        qml/icons/image.svg
        qml/icons/hub.svg
        qml/icons/tools.svg
        qml/icons/models.svg
        qml/icons/menu.svg
        qml/icons/settings.svg
)
set_target_properties(gloriosus PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
install(TARGETS gloriosus RUNTIME DESTINATION bin)
