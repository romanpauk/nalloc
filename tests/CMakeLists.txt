include(GoogleTest)

add_executable(
  nalloc_tests
  foundation_test.cpp
  geometry_arithmetic_test.cpp
)
target_include_directories(nalloc_tests PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(
  nalloc_tests
  PRIVATE
    nalloc_project_options_cxx
    GTest::gtest_main
)
gtest_discover_tests(nalloc_tests)

add_library(
  nalloc_throwing_adapter_compile_test
  OBJECT
    throwing_adapter_compile_test.cpp
)
target_link_libraries(
  nalloc_throwing_adapter_compile_test
  PRIVATE
    nalloc_project_options_cxx
    nalloc_cxx_throw_options
)
add_dependencies(nalloc_tests nalloc_throwing_adapter_compile_test)
