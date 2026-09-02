add_executable(
  nalloc_benchmarks
  production_abandoned_set_benchmark.cpp
  production_allocation_runtime_benchmark.cpp
  production_allocation_policy_benchmark.cpp
  production_small_slabs_benchmark.cpp
  core_geometry_benchmark.cpp
  descriptor_benchmark.cpp
  foundation_benchmark.cpp
  bitmap_benchmark.cpp
  production_chunk_claim_benchmark.cpp
  production_chunk_lifecycle_benchmark.cpp
  production_chunk_directory_benchmark.cpp
  production_bitmap_benchmark.cpp
  discard_benchmark.cpp
  geometry_benchmark.cpp
  production_extent_metadata_benchmark.cpp
  production_manifest_plane_benchmark.cpp
  production_extent_head_benchmark.cpp
  production_extent_partition_benchmark.cpp
  production_extent_pool_benchmark.cpp
  production_extent_retention_benchmark.cpp
  production_page_slot_benchmark.cpp
  production_extent_class_benchmark.cpp
  production_metadata_commit_benchmark.cpp
  production_metadata_plane_benchmark.cpp
  production_node_pool_benchmark.cpp
  production_node_maintenance_benchmark.cpp
  production_node_reclamation_benchmark.cpp
  production_node_retention_benchmark.cpp
  production_owned_chunk_manifest_benchmark.cpp
  production_owner_domain_benchmark.cpp
  production_owner_recovery_benchmark.cpp
  production_owner_registry_benchmark.cpp
  production_geometry_bootstrap_benchmark.cpp
  production_page_bitmap_benchmark.cpp
  production_page_container_benchmark.cpp
  production_page_arena_benchmark.cpp
  production_page_pool_benchmark.cpp
  production_process_runtime_benchmark.cpp
  production_registry_plane_benchmark.cpp
  production_registry_slot_pool_benchmark.cpp
  production_small_slab_benchmark.cpp
  production_small_runtime_benchmark.cpp
  production_threshold_benchmark.cpp
  production_slab_benchmark.cpp
  reciprocal_benchmark.cpp
  production_size_class_benchmark.cpp
  production_vm_benchmark.cpp
  size_class_benchmark.cpp
)
target_include_directories(nalloc_benchmarks PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(
  nalloc_benchmarks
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
    nalloc_discard_experiment_model
    nalloc_reciprocal_experiment_model
    nalloc_size_class_experiment_model
    benchmark::benchmark_main
)

if(TARGET nalloc)
  find_package(Threads REQUIRED)
  add_executable(
    nalloc_api_benchmarks
    production_api_benchmark.cpp
  )
  target_link_libraries(
    nalloc_api_benchmarks
    PRIVATE nalloc_project_options_cxx nalloc benchmark::benchmark_main
  )

  add_executable(nalloc_preload_workload preload_workload.c)
  target_compile_definitions(
    nalloc_preload_workload
    PRIVATE _POSIX_C_SOURCE=200809L
  )
  target_link_libraries(
    nalloc_preload_workload
    PRIVATE nalloc_project_options_c Threads::Threads ${CMAKE_DL_LIBS}
  )
  target_include_directories(
    nalloc_preload_workload
    PRIVATE ${PROJECT_SOURCE_DIR}/include
  )

  if(BUILD_TESTING)
    function(nalloc_add_preload_workload_test name)
      add_test(
        NAME ${name}
        COMMAND
          ${CMAKE_COMMAND} -E env
          NALLOC_BENCHMARK_WARMUP_PAIRS=32
          NALLOC_BENCHMARK_WARMUP_BYTES=1048576
          $<TARGET_FILE:nalloc_preload_workload> ${ARGN}
      )
      set_tests_properties(
        ${name}
        PROPERTIES LABELS "preload;benchmark-smoke" TIMEOUT 30
      )
    endfunction()

    nalloc_add_preload_workload_test(
      preload_workload_local_fifo
      local-fifo 64,256,2048 4 12 1
    )
    nalloc_add_preload_workload_test(
      preload_workload_local_lifo_touch
      local-lifo-touch 4096,16384 2 8 1
    )
    nalloc_add_preload_workload_test(
      preload_workload_phase_change_touch
      phase-change-touch 4096,16384 2 8 1
    )
    nalloc_add_preload_workload_test(
      preload_workload_mixed_lifetime
      mixed-lifetime 64,256,2048,16384 3 16 1
    )
    nalloc_add_preload_workload_test(
      preload_workload_remote_free
      remote-free 64,256 4 16 2
    )
    nalloc_add_preload_workload_test(
      preload_workload_thread_local
      thread-local 64,2048 4 16 4
    )
    add_test(
      NAME preload_workload_nalloc_remote_free
      COMMAND
        ${CMAKE_COMMAND} -E env
        NALLOC_BENCHMARK_WARMUP_PAIRS=32
        NALLOC_BENCHMARK_WARMUP_BYTES=1048576
        LD_PRELOAD=$<TARGET_FILE:nalloc>
        $<TARGET_FILE:nalloc_preload_workload> remote-free 64,256 4 16 2
    )
    add_test(
      NAME preload_workload_nalloc_thread_local
      COMMAND
        ${CMAKE_COMMAND} -E env
        NALLOC_BENCHMARK_WARMUP_PAIRS=64
        NALLOC_BENCHMARK_WARMUP_BYTES=1048576
        LD_PRELOAD=$<TARGET_FILE:nalloc>
        $<TARGET_FILE:nalloc_preload_workload> thread-local 64,2048 4 16 8
    )
    set_tests_properties(
      preload_workload_nalloc_remote_free
      preload_workload_nalloc_thread_local
      PROPERTIES LABELS "preload;benchmark-smoke" TIMEOUT 30
    )
    add_test(
      NAME preload_workload_nalloc_purge_between_phases
      COMMAND
        ${CMAKE_COMMAND} -E env
        NALLOC_BENCHMARK_WARMUP_PAIRS=8
        NALLOC_BENCHMARK_WARMUP_BYTES=1048576
        NALLOC_BENCHMARK_PURGE_BETWEEN_PHASES=1
        LD_PRELOAD=$<TARGET_FILE:nalloc>
        $<TARGET_FILE:nalloc_preload_workload> local-fifo-touch 4096 1 8 1
    )
    set_tests_properties(
      preload_workload_nalloc_purge_between_phases
      PROPERTIES LABELS "preload;benchmark-smoke" TIMEOUT 30
    )
    add_test(
      NAME preload_workload_rejects_empty_churn
      COMMAND
        $<TARGET_FILE:nalloc_preload_workload> mixed-lifetime 64 1 1 1
    )
    add_test(
      NAME preload_workload_rejects_phase_change_without_two_sizes
      COMMAND
        $<TARGET_FILE:nalloc_preload_workload>
        phase-change-touch 4096 1 8 1
    )
    set_tests_properties(
      preload_workload_rejects_empty_churn
      preload_workload_rejects_phase_change_without_two_sizes
      PROPERTIES
        LABELS "preload;benchmark-smoke"
        TIMEOUT 30
        WILL_FAIL TRUE
    )
  endif()
endif()
