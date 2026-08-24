add_executable(nalloc_benchmarks foundation_benchmark.cpp)
target_link_libraries(
  nalloc_benchmarks
  PRIVATE
    nalloc_project_options_cxx
    benchmark::benchmark_main
)

