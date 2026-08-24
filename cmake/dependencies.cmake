include_guard(GLOBAL)

include(FetchContent)

option(NALLOC_USE_SYSTEM_GOOGLETEST "Use an installed GoogleTest package" OFF)
option(NALLOC_USE_SYSTEM_BENCHMARK "Use an installed Google Benchmark package" OFF)

function(nalloc_provide_googletest)
  if(TARGET GTest::gtest_main)
    return()
  endif()
  if(NALLOC_USE_SYSTEM_GOOGLETEST)
    find_package(GTest 1.17 CONFIG REQUIRED)
    return()
  endif()
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.tar.gz
    URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(googletest)
endfunction()

function(nalloc_provide_benchmark)
  if(TARGET benchmark::benchmark_main)
    return()
  endif()
  if(NALLOC_USE_SYSTEM_BENCHMARK)
    find_package(benchmark 1.9.5 CONFIG REQUIRED)
    return()
  endif()
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    googlebenchmark
    URL https://github.com/google/benchmark/archive/refs/tags/v1.9.5.tar.gz
    URL_HASH SHA256=9631341c82bac4a288bef951f8b26b41f69021794184ece969f8473977eaa340
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(googlebenchmark)
endfunction()

