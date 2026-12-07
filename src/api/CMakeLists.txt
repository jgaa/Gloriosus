add_library(gloriosus-api INTERFACE)
target_include_directories(gloriosus-api INTERFACE "${PROJECT_SOURCE_DIR}/include")
target_compile_features(gloriosus-api INTERFACE cxx_std_20)
target_link_libraries(gloriosus-api INTERFACE Qt6::Core QCoro6::Coro)
