add_executable(
  nalloc_benchmarks
  foundation_benchmark.cpp
  geometry_benchmark.cpp
)
target_include_directories(nalloc_benchmarks PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(
  nalloc_benchmarks
  PRIVATE
    nalloc_project_options_cxx
    benchmark::benchmark_main
)
