cmake_minimum_required(VERSION 3.25)
project(nalloc VERSION 0.1.0 LANGUAGES C)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(NALLOC_SANITIZER "" CACHE STRING "Sanitizer: empty, address, or thread")
set_property(CACHE NALLOC_SANITIZER PROPERTY STRINGS "" address thread)
option(NALLOC_BUILD_BENCHMARKS "Build Google Benchmark allocator workloads" OFF)
option(NALLOC_LTO "Optimize the shared allocator across source files" ON)

# Hot entries must not depend on where the linker places them: at the default
# 4-byte alignment, moving code changed 16-byte rolling cost by up to 9 cycles per
# pair (18.6 to 27.7) with identical instructions. Cache-line alignment holds the
# five matrix sizes within 0.5 cycles. 16 bytes did as well on the measured core
# for a fifth of the text cost, and was 1.6 cycles faster at 518 and 831-byte
# batches; 64 is used as margin for other cores. See
# measurements/2026-09-21-alignment.
set(nalloc_align_options -falign-functions=64)

add_library(nalloc_range STATIC src/range.c)
target_include_directories(nalloc_range PUBLIC src)
set(nalloc_targets nalloc_range)
set(nalloc_sources src/range.c src/range.h)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set_target_properties(nalloc_range PROPERTIES POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden)
  target_compile_options(nalloc_range PRIVATE -ftls-model=initial-exec
    ${nalloc_align_options})
  target_sources(nalloc_range PRIVATE src/pages.c src/index.c src/block.c src/vm.c src/owner.c src/heap.c)
  list(APPEND nalloc_sources src/pages.c src/pages.h src/index.c src/index.h
    src/block.c src/block.h src/vm.c src/vm.h src/owner.c src/owner.h
    src/heap.c src/heap.h)
  find_package(Threads REQUIRED)
  target_link_libraries(nalloc_range PUBLIC Threads::Threads)
  # Sanitizer runtimes own malloc interposition; instrument the explicit core.
  if(NALLOC_SANITIZER STREQUAL "")
    # Compile the same sources with LTO; the archive keeps test wrap points.
    get_target_property(nalloc_core_sources nalloc_range SOURCES)
    add_library(nalloc SHARED src/preload.c ${nalloc_core_sources})
    target_link_libraries(nalloc PRIVATE Threads::Threads)
    set_source_files_properties(src/preload.c PROPERTIES COMPILE_OPTIONS -fno-builtin)
    target_compile_options(nalloc PRIVATE -ftls-model=initial-exec
      ${nalloc_align_options})
    if(NALLOC_LTO)
      # Full LTO keeps the small library compact; no bitcode archive is needed.
      target_compile_options(nalloc PRIVATE -flto)
      target_link_options(nalloc PRIVATE -flto)
    endif()
    target_link_options(nalloc PRIVATE -Wl,-z,defs,-z,now,-Bsymbolic-functions
      "-Wl,--version-script=${PROJECT_SOURCE_DIR}/src/preload.map")
    set_target_properties(nalloc PROPERTIES LINK_DEPENDS "${PROJECT_SOURCE_DIR}/src/preload.map")
    list(APPEND nalloc_targets nalloc)
    list(APPEND nalloc_sources src/preload.c)
  endif()
endif()

include(CTest)
# Identical binaries, selected only by the child's environment.
function(add_allocator_test name target)
  add_test(NAME ${name}-system COMMAND "${CMAKE_COMMAND}" -E env
    --unset=LD_PRELOAD --unset=ALLOCATOR_EXPECT_LIBRARY
    $<TARGET_FILE:${target}> ${ARGN})
  add_test(NAME ${name}-nalloc COMMAND "${CMAKE_COMMAND}" -E env
    "LD_PRELOAD=$<TARGET_FILE:nalloc>"
    "ALLOCATOR_EXPECT_LIBRARY=$<TARGET_FILE:nalloc>"
    $<TARGET_FILE:${target}> ${ARGN})
  set_tests_properties(${name}-system ${name}-nalloc PROPERTIES TIMEOUT 60
    FAIL_REGULAR_EXPRESSION "ERROR OCCURRED")
endfunction()

if(BUILD_TESTING OR NALLOC_BUILD_BENCHMARKS)
  enable_language(CXX)
  find_package(Threads REQUIRED)
  include(FetchContent)
endif()
if(BUILD_TESTING)
  if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang" OR NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "Internal GoogleTest tests require Clang/clang++ for C _Atomic support")
  endif()
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.tar.gz
    URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(googletest)
  include(GoogleTest)
  set(nalloc_suites range)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND nalloc_suites pages block owner heap)
    foreach(probe reuse pages block owner heap)
      add_executable(${probe}_probe experiments/${probe}.c)
      target_link_libraries(${probe}_probe PRIVATE nalloc_range)
      add_test(NAME ${probe}-probe COMMAND ${probe}_probe)
      set_tests_properties(${probe}-probe PROPERTIES TIMEOUT 30)
      list(APPEND nalloc_targets ${probe}_probe)
      list(APPEND nalloc_sources experiments/${probe}.c)
    endforeach()
    list(APPEND nalloc_sources experiments/report.h)
  endif()
  foreach(suite IN LISTS nalloc_suites)
    add_executable(${suite}_test tests/${suite}.cc)
    target_compile_features(${suite}_test PRIVATE cxx_std_20)
    set_target_properties(${suite}_test PROPERTIES CXX_EXTENSIONS OFF)
    target_link_libraries(${suite}_test PRIVATE nalloc_range GTest::gtest_main Threads::Threads)
    gtest_discover_tests(${suite}_test DISCOVERY_MODE PRE_TEST
      DISCOVERY_TIMEOUT 30 PROPERTIES TIMEOUT 60)
    list(APPEND nalloc_targets ${suite}_test)
    list(APPEND nalloc_sources tests/${suite}.cc)
  endforeach()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(pages_test PRIVATE
      -Wl,--wrap=mmap,--wrap=mprotect,--wrap=munmap,--wrap=madvise,--wrap=na_reserve)
    target_link_options(block_test PRIVATE -Wl,--wrap=na_post,--wrap=na_vm_map)
    target_link_options(owner_test PRIVATE -Wl,--wrap=na_block_abandon,--wrap=na_block_adopt)
    target_link_options(heap_test PRIVATE
      -Wl,--wrap=pthread_key_create,--wrap=pthread_setspecific,--wrap=na_vm_map,--wrap=na_reserve)
  endif()
  list(APPEND nalloc_sources tests/support.h)
  if(TARGET nalloc)
    add_executable(malloc_probe experiments/malloc.c)
    target_compile_options(malloc_probe PRIVATE -fno-builtin)
    target_link_libraries(malloc_probe PRIVATE ${CMAKE_DL_LIBS})
    add_allocator_test(malloc-probe malloc_probe)
    add_allocator_test(malloc-sparse-probe malloc_probe --sparse)
    add_executable(malloc_test tests/malloc.cc)
    target_compile_features(malloc_test PRIVATE cxx_std_20)
    target_compile_options(malloc_test PRIVATE -fno-builtin)
    target_link_libraries(malloc_test PRIVATE GTest::gtest Threads::Threads ${CMAKE_DL_LIBS})
    add_allocator_test(malloc malloc_test)
    list(APPEND nalloc_targets malloc_test malloc_probe)
    list(APPEND nalloc_sources tests/malloc.cc experiments/malloc.c)
  endif()
endif()

if(NALLOC_BUILD_BENCHMARKS)
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(googlebenchmark
    URL https://github.com/google/benchmark/archive/refs/tags/v1.9.5.tar.gz
    URL_HASH SHA256=9631341c82bac4a288bef951f8b26b41f69021794184ece969f8473977eaa340
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(googlebenchmark)
  add_executable(range_bench benchmarks/range.cc benchmarks/workload.c)
  set(nalloc_benchmarks range_bench)
  list(APPEND nalloc_sources benchmarks/range.cc benchmarks/workload.c benchmarks/workload.h)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(pages_bench benchmarks/pages.cc benchmarks/pages_workload.c)
    add_executable(block_bench benchmarks/block.cc benchmarks/block_workload.c)
    add_executable(heap_bench benchmarks/heap.cc benchmarks/heap_workload.c)
    list(APPEND nalloc_benchmarks pages_bench block_bench heap_bench)
    list(APPEND nalloc_sources benchmarks/pages.cc benchmarks/pages_workload.c
      benchmarks/pages_workload.h benchmarks/block.cc benchmarks/block_workload.c
      benchmarks/block_workload.h benchmarks/heap.cc benchmarks/heap_workload.c
      benchmarks/heap_workload.h)
  endif()
  foreach(target IN LISTS nalloc_benchmarks)
    target_compile_features(${target} PRIVATE cxx_std_17)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    target_link_libraries(${target} PRIVATE nalloc_range benchmark::benchmark_main Threads::Threads)
    list(APPEND nalloc_targets ${target})
    if(BUILD_TESTING)
      add_test(NAME ${target}-smoke COMMAND ${target} --benchmark_dry_run)
      set_tests_properties(${target}-smoke PROPERTIES TIMEOUT 30
        FAIL_REGULAR_EXPRESSION "ERROR OCCURRED")
    endif()
  endforeach()
  if(TARGET nalloc)
    add_executable(malloc_bench benchmarks/malloc.cc)
    target_compile_features(malloc_bench PRIVATE cxx_std_17)
    target_compile_options(malloc_bench PRIVATE -fno-builtin)
    target_link_libraries(malloc_bench PRIVATE benchmark::benchmark Threads::Threads ${CMAKE_DL_LIBS})
    list(APPEND nalloc_targets malloc_bench)
    list(APPEND nalloc_sources benchmarks/malloc.cc)
    if(BUILD_TESTING)
      add_allocator_test(malloc_bench-smoke malloc_bench --benchmark_dry_run)
    endif()
  endif()
endif()

if(TARGET malloc_test OR TARGET malloc_bench)
  list(APPEND nalloc_sources experiments/binding.h)
endif()

foreach(target IN LISTS nalloc_targets)
  if(target MATCHES "^(nalloc|nalloc_range)$" AND
      CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    # Include atomic instructions in the measured core, without runtime dispatch.
    target_compile_options(${target} PRIVATE -mno-outline-atomics)
  endif()
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Werror)
  if(target MATCHES "_test$")
    target_compile_options(${target} PRIVATE -Wno-c11-extensions)
  endif()
  if(NALLOC_SANITIZER STREQUAL "address")
    target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  elseif(NALLOC_SANITIZER STREQUAL "thread")
    target_compile_options(${target} PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=thread)
  elseif(NOT NALLOC_SANITIZER STREQUAL "")
    message(FATAL_ERROR "Unknown NALLOC_SANITIZER: ${NALLOC_SANITIZER}")
  endif()
endforeach()

include(cmake/quality.cmake)
find_program(NALLOC_SIZE NAMES llvm-size size REQUIRED)
set(nalloc_size_artifacts nalloc_range)
set(nalloc_shared_size "")
if(TARGET nalloc)
  list(APPEND nalloc_size_artifacts nalloc)
  set(nalloc_shared_size "-DSHARED=$<TARGET_FILE:nalloc>")
endif()
add_custom_target(size-report ALL
  COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}"
    "-DARCHIVE=$<TARGET_FILE:nalloc_range>" "-DSIZE=${NALLOC_SIZE}"
    ${nalloc_shared_size}
    -P "${PROJECT_SOURCE_DIR}/cmake/size.cmake"
  DEPENDS ${nalloc_size_artifacts}
  VERBATIM)
