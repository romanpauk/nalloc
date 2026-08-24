include(GoogleTest)

add_executable(
  nalloc_tests
  base_test.cpp
  bitmap_test.cpp
  chunk_directory_test.cpp
  descriptor_test.cpp
  foundation_test.cpp
  geometry_bootstrap_test.cpp
  core_geometry_test.cpp
  geometry_arithmetic_test.cpp
  id_test.cpp
  page_bitmap_test.cpp
  bitmap_model_test.cpp
  discard_model_test.cpp
  reciprocal_model_test.cpp
  size_class_test.cpp
  size_class_model_test.cpp
  vm_test.cpp
)
target_include_directories(nalloc_tests PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(
  nalloc_tests
  PRIVATE
    nalloc_project_options_cxx
    nalloc_bitmap_record_fixture
    nalloc_core
    nalloc_bitmap_experiment_model
    nalloc_discard_experiment_model
    nalloc_reciprocal_experiment_model
    nalloc_size_class_experiment_model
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
