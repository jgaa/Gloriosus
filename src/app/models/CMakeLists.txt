add_library(gloriosus-ui-models STATIC
    assistantmodel.cpp
    assistantmodel.h
    approvalmodel.cpp
    approvalmodel.h
    chatmodel.cpp
    chatmodel.h
    chattext.cpp
    chattext.h
    logmodel.cpp
    logmodel.h
    modelcatalog.cpp
    modelhubmodel.cpp
    modelhubmodel.h
    native_model_dialog.cpp
    native_model_dialog.h
    mcpmodel.cpp
    mcpmodel.h
    modelcatalog.h
    statusmessages.cpp
    statusmessages.h
    themes.cpp
    themes.h
)
# The QML module's foreign registrations use these types' generated metadata.
qt_extract_metatypes(gloriosus-ui-models)
target_include_directories(gloriosus-ui-models PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-ui-models
    PUBLIC gloriosus-api Qt6::Core
    PRIVATE Qt6::Gui Qt6::Concurrent Qt6::Network QCoro6::Core logfault::logfault
)
if(TARGET gloriosus_kde_colors)
    target_link_libraries(gloriosus-ui-models PRIVATE gloriosus_kde_colors)
endif()

if(GLORIOSUS_LOCAL_LLAMA AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Qt6 6.8 REQUIRED COMPONENTS DBus)
    target_compile_definitions(gloriosus-ui-models PRIVATE GLORIOSUS_PORTAL_DIALOG=1)
    target_link_libraries(gloriosus-ui-models PRIVATE Qt6::DBus)
endif()
