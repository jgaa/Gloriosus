qt_add_executable(gloriosus main.cpp logmodel.cpp logmodel.h themes.cpp themes.h)
target_compile_features(gloriosus PRIVATE cxx_std_20)
target_compile_definitions(gloriosus PRIVATE GLORIOSUS_VERSION="${PROJECT_VERSION}")
target_link_libraries(gloriosus PRIVATE
    Qt6::Quick
    Qt6::QuickControls2
    gloriosus_headers
    logfault::logfault
    QCoro6::Coro
    QCoro6::Network
)

if(TARGET gloriosus_kde_colors)
    target_link_libraries(gloriosus PRIVATE gloriosus_kde_colors)
endif()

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
        qml/SettingsPane.qml
        qml/LogPane.qml
    RESOURCES
        qml/icons/chat.svg
        qml/icons/translate.svg
        qml/icons/image.svg
        qml/icons/hub.svg
        qml/icons/tools.svg
        qml/icons/models.svg
        qml/icons/menu.svg
        qml/icons/settings.svg
        qml/icons/log.svg
        qml/icons/appearance.svg
        qml/icons/notifications.svg
        qml/icons/voice.svg
        qml/icons/events.svg
        qml/icons/data.svg
        qml/icons/mcp.svg
        qml/icons/skills.svg
)
set_target_properties(gloriosus PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
install(TARGETS gloriosus RUNTIME DESTINATION bin)
install(FILES "${PROJECT_SOURCE_DIR}/eu.lastviking.Gloriosus.desktop" DESTINATION share/applications)
