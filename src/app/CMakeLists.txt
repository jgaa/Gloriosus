add_subdirectory(models)

# Shared Qt loads QML plugins from the installed Qt runtime.
get_target_property(qt_quick_type Qt6::Quick TYPE)
if(qt_quick_type STREQUAL "SHARED_LIBRARY")
    set(qml_import_scan NO_IMPORT_SCAN)
endif()

set_source_files_properties(qml/ContextPolicies.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(gloriosus-ui
    STATIC
    ${qml_import_scan}
    URI Gloriosus
    CLASS_NAME GloriosusQmlPlugin
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Gloriosus"
    SOURCES qmltypes.h chatmarkdown.cpp proxymodel.h proxymodel.cpp searchmodel.h searchmodel.cpp voicemodel.h voicemodel.cpp
        securitydiagnostics.h securitydiagnostics.cpp
        pinnedmodeldownload.h pinnedmodeldownload.cpp
        translatemodel.h translatemodel.cpp
        transcriptmodel.h transcriptmodel.cpp transcriptcleanupsettings.h transcriptcleanupsettings.cpp
    QML_FILES
        qml/Main.qml
        qml/ChatPane.qml
        qml/AnswerFooter.qml
        qml/NotesPane.qml
        qml/ComposerTools.qml
        qml/ContextPolicies.qml
        qml/ComposerParameters.qml
        qml/AssistantsPane.qml
        qml/ApprovalAlarm.qml
        qml/ApprovalDialog.qml
        qml/ResizableSidebar.qml
        qml/SidebarEntry.qml
        qml/SidebarList.qml
        qml/ChatSettingsDialog.qml
        qml/RootPromptPreviewDialog.qml
        qml/NavigationButton.qml
        qml/RoundedToolTip.qml
        qml/FeaturePane.qml
        qml/AboutDialog.qml
        qml/SettingsPane.qml
        qml/SecurityPane.qml
        qml/ProxyPane.qml
        qml/SearchPane.qml
        qml/VoicePane.qml
        qml/TranslatePane.qml
        qml/TranscriptPane.qml
        qml/TranslateSettings.qml
        qml/WhisperDownload.qml
        qml/MicrophoneDialog.qml
        qml/LogPane.qml
        qml/ModelsPane.qml
        qml/ModelHubPane.qml
        qml/HubIcon.qml
        qml/HubBadge.qml
        qml/HubSelector.qml
        qml/McpPane.qml
        qml/ProviderFields.qml
        qml/ModelFields.qml
        qml/ModelDefaultsFields.qml
        qml/LocalLoadFields.qml
    RESOURCES
        qml/icons/chevron-left.svg
        qml/icons/chevron-right.svg
        qml/icons/copy.svg
        qml/icons/info.svg
        qml/icons/processor.svg
        qml/icons/search.svg
        qml/icons/external.svg
        qml/icons/download.svg
        qml/icons/heart.svg
        qml/icons/clock.svg
        qml/icons/calendar.svg
        qml/icons/eye.svg
        qml/icons/shield.svg
        qml/icons/star.svg
        qml/icons/filters.svg
        qml/icons/deny.svg
        qml/icons/down.svg
        qml/icons/refresh.svg
        qml/icons/speaker.svg
        qml/icons/paste.svg
        qml/icons/swap.svg
        qml/icons/chat.svg
        qml/icons/context.svg
        qml/icons/assistants.svg
        qml/icons/new-chat.svg
        qml/icons/notes.svg
        qml/icons/private-chat.svg
        qml/icons/send.svg
        qml/icons/stop.svg
        qml/icons/translate.svg
        qml/icons/image.svg
        qml/icons/video.svg
        qml/icons/hub.svg
        qml/icons/tools.svg
        qml/icons/models.svg
        qml/icons/ram.svg
        qml/icons/vram.svg
        qml/icons/menu.svg
        qml/icons/settings.svg
        qml/icons/gear.svg
        qml/icons/github.svg
        qml/icons/log.svg
        qml/icons/appearance.svg
        qml/icons/notifications.svg
        qml/icons/voice.svg
        qml/icons/check.svg
        qml/icons/pause.svg
        qml/icons/play.svg
        qml/icons/cancel.svg
        qml/icons/events.svg
        qml/icons/data.svg
        qml/icons/mcp.svg
        qml/icons/terminal.svg
        qml/icons/network.svg
        qml/icons/server.svg
        qml/icons/cloud.svg
        qml/icons/skills.svg
        qml/icons/export-text.svg
        qml/icons/export-markdown.svg
        qml/icons/export-audio.svg
        qml/icons/archive.svg
        qml/icons/trash.svg
)
target_link_libraries(gloriosus-ui
    PUBLIC gloriosus-ui-models gloriosus-audio
    PRIVATE Qt6::Quick Qt6::QuickControls2 Qt6::Network Qt6::Concurrent QCoro6::Core gloriosus-backend
)
add_custom_target(gloriosus_qmllint DEPENDS gloriosus-ui_qmllint)

qt_add_executable(gloriosus main.cpp)
qt_add_resources(gloriosus "app_icon"
    PREFIX "/"
    FILES icons/eu.lastviking.Gloriosus.png
)
if(qml_import_scan)
    set_target_properties(gloriosus PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
endif()
target_compile_definitions(gloriosus PRIVATE GLORIOSUS_VERSION="${PROJECT_VERSION}")
target_link_libraries(gloriosus PRIVATE
    gloriosus-ui
    gloriosus-uiplugin
    gloriosus-backend
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Network
    logfault::logfault
)
set_target_properties(gloriosus PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
install(TARGETS gloriosus RUNTIME DESTINATION bin)
install(FILES "${PROJECT_SOURCE_DIR}/eu.lastviking.Gloriosus.desktop" DESTINATION share/applications)
install(FILES icons/eu.lastviking.Gloriosus.png DESTINATION share/icons/hicolor/256x256/apps)

if(TARGET gloriosus-luau-worker)
    add_dependencies(gloriosus gloriosus-luau-worker)
endif()
