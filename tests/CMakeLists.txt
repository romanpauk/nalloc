include(GoogleTest)

add_executable(
  nalloc_tests
  abandoned_set_test.cpp
  allocation_runtime_test.cpp
  allocation_policy_test.cpp
  small_slabs_test.cpp
  base_test.cpp
  bitmap_test.cpp
  chunk_claim_test.cpp
  chunk_claim_directory_test.cpp
  chunk_lifecycle_test.cpp
  chunk_directory_test.cpp
  descriptor_test.cpp
  descriptor_span_test.cpp
  foundation_test.cpp
  geometry_bootstrap_test.cpp
  core_geometry_test.cpp
  geometry_arithmetic_test.cpp
  id_test.cpp
  extent_descriptor_test.cpp
  extent_head_test.cpp
  extent_plane_test.cpp
  extent_partition_test.cpp
  extent_pool_test.cpp
  extent_retention_test.cpp
  page_slot_test.cpp
  extent_class_test.cpp
  manifest_plane_test.cpp
  metadata_commit_test.cpp
  metadata_transaction_test.cpp
  node_pool_test.cpp
  node_maintenance_test.cpp
  node_reclamation_test.cpp
  node_retention_test.cpp
  owned_chunk_manifest_test.cpp
  owner_domain_test.cpp
  owner_recovery_test.cpp
  page_bitmap_test.cpp
  page_arena_test.cpp
  page_container_test.cpp
  page_pool_test.cpp
  process_runtime_test.cpp
  owner_registry_test.cpp
  registry_plane_test.cpp
  registry_slot_pool_test.cpp
  retention_policy_test.cpp
  small_slab_test.cpp
  small_slab_density_test.cpp
  slab_test.cpp
  slab_plane_test.cpp
  small_runtime_test.cpp
  bitmap_model_test.cpp
  cgroup_pressure_model_test.cpp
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
    nalloc_chunk_claim_fixture
    nalloc_chunk_lifecycle_fixture
    nalloc_extent_head_fixture
    nalloc_extent_class_fixture
    nalloc_metadata_commit_fixture
    nalloc_owner_registry_fixture
    nalloc_core
    nalloc_bitmap_experiment_model
    nalloc_cgroup_pressure_experiment_model
    nalloc_discard_experiment_model
    nalloc_reciprocal_experiment_model
    nalloc_size_class_experiment_model
    GTest::gtest_main
)
if(TARGET nalloc_api_test_adapter)
  target_sources(nalloc_tests PRIVATE production_api_test.cpp)
  target_link_libraries(nalloc_tests PRIVATE nalloc_api_test_adapter)
endif()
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

if(TARGET nalloc AND NALLOC_SANITIZER STREQUAL "none")
  find_package(Threads REQUIRED)
  add_executable(nalloc_preload_smoke preload_smoke.c)
  target_compile_definitions(nalloc_preload_smoke PRIVATE _POSIX_C_SOURCE=200112L)
  target_link_libraries(
    nalloc_preload_smoke
    PRIVATE nalloc_project_options_c Threads::Threads
  )
  add_test(
    NAME nalloc_preload_smoke
    COMMAND
      ${CMAKE_COMMAND} -E env "LD_PRELOAD=$<TARGET_FILE:nalloc>"
      $<TARGET_FILE:nalloc_preload_smoke>
  )
endif()
