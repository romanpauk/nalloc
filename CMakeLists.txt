cmake_minimum_required(VERSION 3.24)

project(nalloc VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)
include(cmake/allocation-policy.cmake)
include(cmake/binary-analysis.cmake)
include(cmake/dependencies.cmake)
include(cmake/descriptor-layout.cmake)
include(cmake/extent-classes.cmake)
include(cmake/quality.cmake)
include(cmake/sanitizers.cmake)
include(cmake/size-classes.cmake)

option(NALLOC_BUILD_BENCHMARKS "Build nalloc benchmarks" OFF)
option(NALLOC_BUILD_EXPERIMENTS "Build architecture assumption probes" OFF)
option(NALLOC_ENABLE_CLANG_TIDY "Run clang-tidy in compile rules" OFF)
option(NALLOC_ENABLE_QUALITY_TARGETS "Create format and tidy targets" ON)
option(NALLOC_WARNINGS_AS_ERRORS "Treat nalloc warnings as errors" ON)

add_library(nalloc_sanitizers INTERFACE)
nalloc_configure_sanitizers(nalloc_sanitizers)

add_library(nalloc_project_options_c INTERFACE)
target_compile_features(nalloc_project_options_c INTERFACE c_std_17)
target_link_libraries(nalloc_project_options_c INTERFACE nalloc_sanitizers)

add_library(nalloc_project_options_cxx INTERFACE)
target_compile_features(nalloc_project_options_cxx INTERFACE cxx_std_17)
target_link_libraries(nalloc_project_options_cxx INTERFACE nalloc_sanitizers)

add_library(nalloc_cxx_throw_options INTERFACE)

if(MSVC)
  target_compile_options(
    nalloc_project_options_c
    INTERFACE
      /W4
  )
  target_compile_options(
    nalloc_project_options_cxx
    INTERFACE
      /W4
      /permissive-
      /EHs-c-
      /GR-
  )
  target_compile_options(nalloc_cxx_throw_options INTERFACE /EHsc /GR-)
  if(NALLOC_WARNINGS_AS_ERRORS)
    target_compile_options(
      nalloc_project_options_c
      INTERFACE /WX
    )
    target_compile_options(
      nalloc_project_options_cxx
      INTERFACE /WX
    )
  endif()
else()
  target_compile_options(
    nalloc_project_options_c
    INTERFACE
      -Wall
      -Wextra
      -Wpedantic
      -Wconversion
      -Wsign-conversion
  )
  target_compile_options(
    nalloc_project_options_cxx
    INTERFACE
      -Wall
      -Wextra
      -Wpedantic
      -Wconversion
      -Wsign-conversion
      -fno-exceptions
      -fno-rtti
  )
  target_compile_options(nalloc_cxx_throw_options INTERFACE -fexceptions)
  if(NALLOC_WARNINGS_AS_ERRORS)
    target_compile_options(
      nalloc_project_options_c
      INTERFACE -Werror
    )
    target_compile_options(
      nalloc_project_options_cxx
      INTERFACE -Werror
    )
  endif()
endif()

set(nalloc_generated_include_dir ${CMAKE_CURRENT_BINARY_DIR}/generated)
nalloc_generate_allocation_policy("${nalloc_generated_include_dir}")
nalloc_generate_descriptor_layout("${nalloc_generated_include_dir}")
nalloc_generate_extent_classes("${nalloc_generated_include_dir}")
nalloc_generate_size_classes("${nalloc_generated_include_dir}")

add_library(
  nalloc_core
  STATIC
    include/nalloc/internal/allocation_runtime.h
    include/nalloc/internal/allocation_statistics.h
    include/nalloc/internal/allocation_policy.h
    include/nalloc/internal/atomic_slot_claim.h
    include/nalloc/internal/abandoned_set.h
    include/nalloc/internal/small_slabs.h
    include/nalloc/internal/base.h
    include/nalloc/internal/bitmap.h
    include/nalloc/internal/bits.h
    include/nalloc/internal/chunk_claim.h
    include/nalloc/internal/chunk_claim_directory.h
    include/nalloc/internal/chunk_lifecycle.h
    include/nalloc/internal/chunk_directory.h
    include/nalloc/internal/descriptor.h
    include/nalloc/internal/descriptor_span.h
    include/nalloc/internal/geometry.h
    include/nalloc/internal/geometry_bootstrap.h
    include/nalloc/internal/hierarchical_bitmap.h
    include/nalloc/internal/id.h
    include/nalloc/internal/extent_partition.h
    include/nalloc/internal/extent_head.h
    include/nalloc/internal/extent_descriptor.h
    include/nalloc/internal/extent_plane.h
    include/nalloc/internal/extent_pool.h
    include/nalloc/internal/extent_retention.h
    include/nalloc/internal/page_slot.h
    include/nalloc/internal/extent_class.h
    include/nalloc/internal/manifest_plane.h
    include/nalloc/internal/metadata_commit.h
    include/nalloc/internal/metadata_plane.h
    include/nalloc/internal/metadata_transaction.h
    include/nalloc/internal/node_pool.h
    include/nalloc/internal/node_maintenance.h
    include/nalloc/internal/node_reclamation.h
    include/nalloc/internal/node_retention.h
    include/nalloc/internal/owner_domain.h
    include/nalloc/internal/owner_registry.h
    include/nalloc/internal/owner_recovery.h
    include/nalloc/internal/owned_chunk_manifest.h
    include/nalloc/internal/page_bitmap.h
    include/nalloc/internal/page_arena.h
    include/nalloc/internal/page_pool.h
    include/nalloc/internal/process_runtime.h
    include/nalloc/internal/registry_plane.h
    include/nalloc/internal/registry_slot_pool.h
    include/nalloc/internal/retention_policy.h
    include/nalloc/internal/shadow.h
    include/nalloc/internal/slab.h
    include/nalloc/internal/slab_cursor.h
    include/nalloc/internal/slab_plane.h
    include/nalloc/internal/slot_range_descriptor.h
    include/nalloc/internal/small_slab.h
    include/nalloc/internal/small_slab_density.h
    include/nalloc/internal/bitmap_plane.h
    include/nalloc/internal/small_runtime.h
    include/nalloc/internal/size_class.h
    include/nalloc/internal/vm.h
    src/abandoned_set.c
    src/allocation_runtime.c
    src/allocation_statistics.c
    src/allocation_policy.c
    src/atomic_slot_claim.c
    src/small_slabs.c
    src/small_slabs_try.c
    src/small_slabs_scan.c
    src/bitmap.c
    src/chunk_claim.c
    src/chunk_claim_directory.c
    src/chunk_lifecycle.c
    src/chunk_directory.c
    src/descriptor.c
    src/descriptor_span.c
    src/geometry.c
    src/geometry_bootstrap.c
    src/hierarchical_bitmap.c
    src/extent_descriptor.c
    src/extent_partition.c
    src/extent_head.c
    src/extent_plane.c
    src/extent_pool.c
    src/extent_retention.c
    src/page_slot.c
    src/extent_class.c
    src/manifest_plane.c
    src/metadata_commit.c
    src/metadata_plane.c
    src/metadata_transaction.c
    src/node_pool.c
    src/node_maintenance.c
    src/node_reclamation.c
    src/node_retention.c
    src/owner_domain.c
    src/owner_registry.c
    src/owner_recovery.c
    src/owned_chunk_manifest.c
    src/page_bitmap.c
    src/page_container.c
    src/page_arena.c
    src/page_pool.c
    src/process_runtime.c
    src/slot_range_descriptor.c
    src/registry_plane.c
    src/registry_slot_pool.c
    src/retention_policy.c
    src/slab.c
    src/slab_plane.c
    src/small_slab.c
    src/small_slab_density.c
    src/bitmap_plane.c
    src/small_runtime.c
    src/size_class.c
    src/vm.c
    src/vm_platform.c
)
add_library(nalloc::core ALIAS nalloc_core)
set_target_properties(
  nalloc_core
  PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
)
target_include_directories(
  nalloc_core
  PUBLIC
    ${nalloc_generated_include_dir}
    ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(nalloc_core PUBLIC nalloc_project_options_c)
# Keep the reusable static core complete, but give the constrained allocator DSO
# function/data granularity so its Release link retains only the production
# reachability graph. Static tests and mechanism consumers remain unaffected.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(
    nalloc_core
    PRIVATE
      $<$<CONFIG:Release>:-ffunction-sections>
      $<$<CONFIG:Release>:-fdata-sections>
  )
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_compile_definitions(nalloc_core PRIVATE _DEFAULT_SOURCE)

  add_library(
    nalloc
    SHARED
      include/nalloc/nalloc.h
      src/allocator.c
  )
  add_library(nalloc::nalloc ALIAS nalloc)
  target_compile_definitions(nalloc PRIVATE NALLOC_BUILD_SHARED)
  target_include_directories(
    nalloc
    PUBLIC
      $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
  )
  target_link_libraries(
    nalloc
    PRIVATE
      nalloc_project_options_c
      nalloc_core
  )
  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
      nalloc
      PRIVATE
        $<$<CONFIG:Release>:-ffunction-sections>
        $<$<CONFIG:Release>:-fdata-sections>
    )
    target_link_options(
      nalloc
      PRIVATE $<$<CONFIG:Release>:-Wl,--gc-sections>
    )
  endif()
  set_target_properties(
    nalloc
    PROPERTIES
      C_VISIBILITY_PRESET hidden
      OUTPUT_NAME nalloc
  )

  if(BUILD_TESTING)
    add_library(nalloc_api_test_adapter STATIC src/allocator.c)
    target_compile_definitions(
      nalloc_api_test_adapter
      PRIVATE NALLOC_BUILD_SHARED NALLOC_NO_INTERPOSE
    )
    target_include_directories(
      nalloc_api_test_adapter
      PUBLIC ${PROJECT_SOURCE_DIR}/include
    )
    target_link_libraries(
      nalloc_api_test_adapter
      PRIVATE nalloc_project_options_c nalloc_core
    )
  endif()
endif()

if(BUILD_TESTING OR NALLOC_BUILD_BENCHMARKS)
  add_library(
    nalloc_bitmap_record_fixture
    STATIC
      test-support/bitmap_records.c
      test-support/bitmap_records.h
  )
  target_include_directories(
    nalloc_bitmap_record_fixture
    PUBLIC ${PROJECT_SOURCE_DIR}
  )
  target_link_libraries(
    nalloc_bitmap_record_fixture
    PRIVATE nalloc_project_options_c nalloc_core
  )

  add_library(
    nalloc_chunk_claim_fixture
    STATIC
      test-support/chunk_claim_groups.c
      test-support/chunk_claim_groups.h
  )
  target_include_directories(
    nalloc_chunk_claim_fixture
    PUBLIC ${PROJECT_SOURCE_DIR}
  )
  target_link_libraries(
    nalloc_chunk_claim_fixture
    PRIVATE nalloc_project_options_c nalloc_core
  )

  add_library(
    nalloc_chunk_lifecycle_fixture
    STATIC
      test-support/chunk_lifecycle_records.c
      test-support/chunk_lifecycle_records.h
  )
  target_include_directories(
    nalloc_chunk_lifecycle_fixture
    PUBLIC ${PROJECT_SOURCE_DIR}
  )
  target_link_libraries(
    nalloc_chunk_lifecycle_fixture
    PRIVATE nalloc_project_options_c nalloc_core
  )

  add_library(
    nalloc_metadata_commit_fixture
    STATIC
      test-support/metadata_commit_records.c
      test-support/metadata_commit_records.h
  )
  target_include_directories(
    nalloc_metadata_commit_fixture
    PUBLIC ${PROJECT_SOURCE_DIR}
  )
  target_link_libraries(
    nalloc_metadata_commit_fixture
    PRIVATE nalloc_project_options_c nalloc_core
  )

  add_library(
    nalloc_extent_class_fixture
    STATIC
      test-support/extent_class_groups.c
      test-support/extent_class_groups.h
  )
  target_include_directories(
    nalloc_extent_class_fixture
    PUBLIC ${PROJECT_SOURCE_DIR}
  )
  target_link_libraries(
    nalloc_extent_class_fixture
    PRIVATE nalloc_project_options_c nalloc_core
  )

  add_library(
    nalloc_extent_head_fixture
    STATIC
      test-support/extent_head_records.c
      test-support/extent_head_records.h
  )
  target_include_directories(
    nalloc_extent_head_fixture
    PUBLIC ${PROJECT_SOURCE_DIR}
  )
  target_link_libraries(
    nalloc_extent_head_fixture
    PRIVATE nalloc_project_options_c nalloc_core
  )

  add_library(
    nalloc_owner_registry_fixture
    STATIC
      test-support/abandoned_sets.c
      test-support/abandoned_sets.h
      test-support/owner_registry_records.c
      test-support/owner_registry_records.h
      test-support/node_maintenance_records.c
      test-support/node_maintenance_records.h
      test-support/owned_chunk_manifests.c
      test-support/owned_chunk_manifests.h
      test-support/registry_slot_pools.c
      test-support/registry_slot_pools.h
  )
  target_include_directories(
    nalloc_owner_registry_fixture
    PUBLIC ${PROJECT_SOURCE_DIR}
  )
  target_link_libraries(
    nalloc_owner_registry_fixture
    PRIVATE nalloc_project_options_c nalloc_core
  )

endif()

add_executable(nalloc_environment_report tools/environment_report.c)
target_link_libraries(nalloc_environment_report PRIVATE nalloc_project_options_c)

add_custom_command(
  OUTPUT ${CMAKE_BINARY_DIR}/environment.txt
  COMMAND
    ${CMAKE_COMMAND}
    "-DPROGRAM=$<TARGET_FILE:nalloc_environment_report>"
    "-DOUTPUT=${CMAKE_BINARY_DIR}/environment.txt"
    -P ${PROJECT_SOURCE_DIR}/cmake/run-and-capture.cmake
  DEPENDS
    nalloc_environment_report
    cmake/run-and-capture.cmake
  COMMENT "Recording the nalloc build environment"
  VERBATIM
)
add_custom_target(
  environment-report
  DEPENDS ${CMAKE_BINARY_DIR}/environment.txt
)

nalloc_binary_analysis_init()
nalloc_binary_analysis_enable(TARGET nalloc_core)
nalloc_binary_analysis_enable(TARGET nalloc_environment_report)

if(TARGET nalloc)
  nalloc_binary_analysis_enable(TARGET nalloc)
endif()

set(nalloc_quality_targets nalloc_core nalloc_environment_report)

if(TARGET nalloc)
  list(APPEND nalloc_quality_targets nalloc)
endif()
if(TARGET nalloc_api_test_adapter)
  list(APPEND nalloc_quality_targets nalloc_api_test_adapter)
endif()

if(TARGET nalloc_bitmap_record_fixture)
  list(APPEND nalloc_quality_targets nalloc_bitmap_record_fixture)
endif()
if(TARGET nalloc_chunk_claim_fixture)
  list(APPEND nalloc_quality_targets nalloc_chunk_claim_fixture)
endif()
if(TARGET nalloc_chunk_lifecycle_fixture)
  list(APPEND nalloc_quality_targets nalloc_chunk_lifecycle_fixture)
endif()
if(TARGET nalloc_metadata_commit_fixture)
  list(APPEND nalloc_quality_targets nalloc_metadata_commit_fixture)
endif()
if(TARGET nalloc_owner_registry_fixture)
  list(APPEND nalloc_quality_targets nalloc_owner_registry_fixture)
endif()

if(BUILD_TESTING OR NALLOC_BUILD_BENCHMARKS OR NALLOC_BUILD_EXPERIMENTS)
  add_subdirectory(experiments)
  list(APPEND
    nalloc_quality_targets
    nalloc_bitmap_experiment_model
    nalloc_cgroup_pressure_experiment_model
    nalloc_discard_experiment_model
    nalloc_reciprocal_experiment_model
    nalloc_size_class_experiment_model
  )
endif()

if(NALLOC_BUILD_EXPERIMENTS)
  list(APPEND
    nalloc_quality_targets
    nalloc_geometry_probe
    nalloc_bitmap_probe
    nalloc_discard_probe
    nalloc_reciprocal_probe
    nalloc_size_class_probe
  )
  nalloc_binary_analysis_enable(TARGET nalloc_geometry_probe)
  nalloc_binary_analysis_enable(TARGET nalloc_bitmap_probe)
  nalloc_binary_analysis_enable(TARGET nalloc_discard_probe)
  nalloc_binary_analysis_enable(TARGET nalloc_reciprocal_probe)
  nalloc_binary_analysis_enable(TARGET nalloc_size_class_probe)
  if(TARGET nalloc_cgroup_pressure_probe)
    list(APPEND nalloc_quality_targets nalloc_cgroup_pressure_probe)
    nalloc_binary_analysis_enable(TARGET nalloc_cgroup_pressure_probe)
  endif()
endif()

if(BUILD_TESTING)
  nalloc_provide_googletest()
  add_subdirectory(tests)
  list(
    APPEND nalloc_quality_targets
    nalloc_tests
    nalloc_throwing_adapter_compile_test
  )
  if(TARGET nalloc_preload_smoke)
    list(APPEND nalloc_quality_targets nalloc_preload_smoke)
  endif()
  nalloc_binary_analysis_enable(TARGET nalloc_tests)
endif()

if(NALLOC_BUILD_BENCHMARKS)
  nalloc_provide_benchmark()
  add_subdirectory(benchmarks)
  list(APPEND nalloc_quality_targets nalloc_benchmarks)
  if(TARGET nalloc_api_benchmarks)
    list(APPEND nalloc_quality_targets nalloc_api_benchmarks)
    nalloc_binary_analysis_enable(TARGET nalloc_api_benchmarks)
  endif()
  if(TARGET nalloc_preload_workload)
    list(APPEND nalloc_quality_targets nalloc_preload_workload)
    nalloc_binary_analysis_enable(TARGET nalloc_preload_workload)
  endif()
  nalloc_binary_analysis_enable(TARGET nalloc_benchmarks)
endif()

if(NALLOC_ENABLE_QUALITY_TARGETS)
  nalloc_configure_quality_targets(TARGETS ${nalloc_quality_targets})
endif()
