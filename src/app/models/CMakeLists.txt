add_library(gloriosus-ui-models STATIC
    approvalmodel.cpp
    approvalmodel.h
    chatmodel.cpp
    chatmodel.h
    logmodel.cpp
    logmodel.h
    modelcatalog.cpp
    mcpmodel.cpp
    mcpmodel.h
    modelcatalog.h
    themes.cpp
    themes.h
)
# The QML module's foreign registrations use these types' generated metadata.
qt_extract_metatypes(gloriosus-ui-models)
target_include_directories(gloriosus-ui-models PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(gloriosus-ui-models
    PUBLIC gloriosus-api Qt6::Core
    PRIVATE Qt6::Gui logfault::logfault
)
if(TARGET gloriosus_kde_colors)
    target_link_libraries(gloriosus-ui-models PRIVATE gloriosus_kde_colors)
endif()
