add_library(gloriosus-api STATIC "${PROJECT_SOURCE_DIR}/include/gloriosus/ieventsource.h")
target_include_directories(gloriosus-api PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(gloriosus-api PUBLIC cxx_std_20)
target_link_libraries(gloriosus-api PUBLIC Qt6::Core QCoro6::Coro)
