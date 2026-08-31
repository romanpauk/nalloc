add_library(
  nalloc_size_class_experiment_model
  STATIC
    size_classes/size_class_model.c
    size_classes/size_class_model.h
)

add_library(
  nalloc_bitmap_experiment_model
  STATIC
    bitmaps/bitmap_model.c
    bitmaps/bitmap_model.h
)

add_library(
  nalloc_reciprocal_experiment_model
  STATIC
    reciprocals/reciprocal_model.c
    reciprocals/reciprocal_model.h
)

add_library(
  nalloc_discard_experiment_model
  STATIC
    vm/discard_model.c
    vm/discard_model.h
)

add_library(
  nalloc_cgroup_pressure_experiment_model
  STATIC
    vm/cgroup_pressure_model.c
    vm/cgroup_pressure_model.h
)
target_include_directories(
  nalloc_bitmap_experiment_model
  PUBLIC ${PROJECT_SOURCE_DIR}
)
target_link_libraries(
  nalloc_bitmap_experiment_model
  PUBLIC nalloc_project_options_c
)
target_include_directories(
  nalloc_size_class_experiment_model
  PUBLIC ${PROJECT_SOURCE_DIR}
)
target_link_libraries(
  nalloc_size_class_experiment_model
  PUBLIC nalloc_project_options_c
)
target_include_directories(
  nalloc_reciprocal_experiment_model
  PUBLIC ${PROJECT_SOURCE_DIR}
)
target_link_libraries(
  nalloc_reciprocal_experiment_model
  PUBLIC nalloc_project_options_c
)
target_include_directories(
  nalloc_discard_experiment_model
  PUBLIC ${PROJECT_SOURCE_DIR}
)
target_link_libraries(
  nalloc_discard_experiment_model
  PUBLIC nalloc_project_options_c
)
target_include_directories(
  nalloc_cgroup_pressure_experiment_model
  PUBLIC ${PROJECT_SOURCE_DIR}
)
target_link_libraries(
  nalloc_cgroup_pressure_experiment_model
  PUBLIC nalloc_project_options_c
)
if(WIN32)
  target_link_libraries(nalloc_discard_experiment_model PUBLIC psapi)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_compile_definitions(nalloc_discard_experiment_model PRIVATE _GNU_SOURCE)
endif()

if(NALLOC_BUILD_EXPERIMENTS)
  add_executable(
    nalloc_bitmap_probe
    bitmaps/bitmap_probe.c
  )
  target_link_libraries(
    nalloc_bitmap_probe
    PRIVATE nalloc_bitmap_experiment_model
  )

  add_executable(
    nalloc_geometry_probe
    geometry/geometry_arithmetic.h
    geometry/geometry_probe.c
  )
  target_include_directories(nalloc_geometry_probe PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(nalloc_geometry_probe PRIVATE nalloc_project_options_c)
  if(WIN32)
    target_link_libraries(nalloc_geometry_probe PRIVATE psapi)
  else()
    target_compile_definitions(nalloc_geometry_probe PRIVATE _GNU_SOURCE)
  endif()

  add_executable(
    nalloc_size_class_probe
    size_classes/size_class_probe.c
  )
  target_link_libraries(
    nalloc_size_class_probe
    PRIVATE nalloc_size_class_experiment_model
  )

  add_executable(
    nalloc_reciprocal_probe
    reciprocals/reciprocal_probe.c
  )
  target_link_libraries(
    nalloc_reciprocal_probe
    PRIVATE
      nalloc_reciprocal_experiment_model
      nalloc_size_class_experiment_model
  )

  add_executable(
    nalloc_discard_probe
    vm/discard_probe.c
  )
  target_link_libraries(
    nalloc_discard_probe
    PRIVATE nalloc_discard_experiment_model
  )
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(
      nalloc_discard_probe
      PRIVATE _POSIX_C_SOURCE=200809L
    )
  endif()

  add_executable(
    nalloc_cold_payload_probe
    vm/cold_payload_probe.c
  )
  target_include_directories(
    nalloc_cold_payload_probe
    PRIVATE ${PROJECT_SOURCE_DIR}
  )
  target_link_libraries(
    nalloc_cold_payload_probe
    PRIVATE nalloc_core nalloc_discard_experiment_model
  )

  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(
      nalloc_cgroup_pressure_probe
      vm/cgroup_pressure_probe.c
    )
    target_compile_definitions(
      nalloc_cgroup_pressure_probe
      PRIVATE _GNU_SOURCE
    )
    target_link_libraries(
      nalloc_cgroup_pressure_probe
      PRIVATE nalloc_cgroup_pressure_experiment_model
    )
  endif()

endif()
