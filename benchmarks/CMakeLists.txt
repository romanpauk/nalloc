add_executable(
  nalloc_benchmarks
  foundation_benchmark.cpp
  bitmap_benchmark.cpp
  geometry_benchmark.cpp
  reciprocal_benchmark.cpp
  size_class_benchmark.cpp
)
target_include_directories(nalloc_benchmarks PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(
  nalloc_benchmarks
  PRIVATE
    nalloc_project_options_cxx
    nalloc_bitmap_experiment_model
    nalloc_reciprocal_experiment_model
    nalloc_size_class_experiment_model
    benchmark::benchmark_main
)
