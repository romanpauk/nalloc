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

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "nalloc reserves address space with Linux mmap and madvise")
endif()

# Hot entries must not depend on where the linker places them: at the default
# 4-byte alignment, moving code changed 16-byte rolling cost by up to 9 cycles per
# pair (18.6 to 27.7) with identical instructions. Cache-line alignment holds the
# five matrix sizes within 0.5 cycles. 16 bytes did as well on the measured core
# for a fifth of the text cost, and was 1.6 cycles faster at 518 and 831-byte
# batches; 64 is used as margin for other cores.
set(nalloc_align_options -falign-functions=64)

set(nalloc_c src/heap.c src/pool.c src/region.c src/stack.c)
add_library(nalloc_core STATIC ${nalloc_c})
target_include_directories(nalloc_core PUBLIC src)
set_target_properties(nalloc_core PROPERTIES POSITION_INDEPENDENT_CODE ON
  C_VISIBILITY_PRESET hidden)
target_compile_options(nalloc_core PRIVATE -ftls-model=initial-exec
  ${nalloc_align_options})
find_package(Threads REQUIRED)
target_link_libraries(nalloc_core PUBLIC Threads::Threads)
set(nalloc_targets nalloc_core)
set(nalloc_sources ${nalloc_c} src/heap.h src/internal.h src/class.h)
# Sanitizer runtimes own malloc interposition; instrument the explicit core.
if(NALLOC_SANITIZER STREQUAL "")
  # Compile the same source with LTO into the malloc-family library.
  add_library(nalloc SHARED src/preload.c ${nalloc_c})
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
    message(FATAL_ERROR "GoogleTest tests require Clang/clang++ (C _Atomic in C++ headers)")
  endif()
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.tar.gz
    URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(googletest)
  include(GoogleTest)
  add_executable(heap_test tests/heap.cc)
  target_compile_features(heap_test PRIVATE cxx_std_20)
  set_target_properties(heap_test PROPERTIES CXX_EXTENSIONS OFF)
  target_link_libraries(heap_test PRIVATE nalloc_core GTest::gtest_main Threads::Threads)
  gtest_discover_tests(heap_test DISCOVERY_MODE PRE_TEST
    DISCOVERY_TIMEOUT 30 PROPERTIES TIMEOUT 60)
  add_test(NAME heap-size-environment COMMAND "${CMAKE_COMMAND}" -E env
    NALLOC_HEAP_SIZE=1M $<TARGET_FILE:heap_test>
    --gtest_filter=ProcessHeap.SizeComesFromTheEnvironment)
  # The core as embedders build it, without a process heap: with a clock of
  # theirs, and with none.
  function(nalloc_embedded_test name)
    add_library(${name}_core STATIC ${nalloc_c})
    target_include_directories(${name}_core PUBLIC src)
    target_compile_definitions(${name}_core PUBLIC NALLOC_NO_PROCESS_HEAP
      ${ARGN})
    target_compile_options(${name}_core PRIVATE -ftls-model=initial-exec)
    target_link_libraries(${name}_core PUBLIC Threads::Threads)
    add_executable(${name} tests/heap.cc)
    target_compile_features(${name} PRIVATE cxx_std_20)
    set_target_properties(${name} PROPERTIES CXX_EXTENSIONS OFF)
    target_link_libraries(${name} PRIVATE ${name}_core GTest::gtest_main)
    add_test(NAME ${name} COMMAND ${name}
      --gtest_filter=ProcessHeap.*:Heap.*Clock*)
  endfunction()
  nalloc_embedded_test(heap_embedded_test NALLOC_CLOCK=nalloc_test_clock)
  nalloc_embedded_test(heap_clockless_test NALLOC_NO_CLOCK)
  list(APPEND nalloc_targets heap_test heap_embedded_test heap_clockless_test)
  list(APPEND nalloc_sources tests/heap.cc tests/support.h)
  if(TARGET nalloc)
    add_executable(malloc_probe experiments/malloc.c)
    target_compile_options(malloc_probe PRIVATE -fno-builtin)
    target_link_libraries(malloc_probe PRIVATE ${CMAKE_DL_LIBS})
    add_allocator_test(malloc-probe malloc_probe)
    add_allocator_test(malloc-sparse-probe malloc_probe --sparse)
    add_executable(pressure_probe experiments/pressure.c)
    target_link_libraries(pressure_probe PRIVATE m Threads::Threads)
    add_allocator_test(pressure-probe pressure_probe 1 200000 64 16 2)
    add_allocator_test(pressure-probe-threads pressure_probe 4 200000 64 16 2)
    add_executable(thread_probe experiments/threads.c)
    target_link_libraries(thread_probe PRIVATE Threads::Threads)
    add_allocator_test(thread-probe thread_probe 8 1024)
    add_executable(malloc_test tests/malloc.cc)
    target_compile_features(malloc_test PRIVATE cxx_std_20)
    target_compile_options(malloc_test PRIVATE -fno-builtin)
    target_link_libraries(malloc_test PRIVATE GTest::gtest Threads::Threads ${CMAKE_DL_LIBS})
    add_allocator_test(malloc malloc_test)
    list(APPEND nalloc_targets malloc_test malloc_probe pressure_probe
      thread_probe)
    list(APPEND nalloc_sources tests/malloc.cc experiments/malloc.c
      experiments/pressure.c experiments/threads.c)
  endif()
endif()

if(NALLOC_BUILD_BENCHMARKS AND TARGET nalloc)
  # The nbench harness: no heap of its own, so the allocator under test serves
  # only the cases.
  FetchContent_Declare(nbench
    GIT_REPOSITORY https://github.com/romanpauk/nbench.git
    GIT_TAG 2890bb481f93bbfa4ff93508fe3a83da1fc5505a)
  FetchContent_MakeAvailable(nbench)
  set(nalloc_bench_sources benchmarks/main.cc benchmarks/allocation.cc
    benchmarks/threads.cc benchmarks/latency.cc benchmarks/containers.cc)
  add_executable(nalloc_bench ${nalloc_bench_sources})
  target_compile_features(nalloc_bench PRIVATE cxx_std_20)
  set_target_properties(nalloc_bench PROPERTIES CXX_EXTENSIONS OFF)
  # Keep direct allocation calls as calls: no builtin elision or merging.
  set_source_files_properties(benchmarks/allocation.cc benchmarks/threads.cc
    benchmarks/latency.cc PROPERTIES COMPILE_OPTIONS -fno-builtin)
  target_link_libraries(nalloc_bench PRIVATE nbench::bench Threads::Threads ${CMAKE_DL_LIBS})
  list(APPEND nalloc_targets nalloc_bench)
  list(APPEND nalloc_sources ${nalloc_bench_sources})
  if(BUILD_TESTING)
    # every case once, in one process
    add_allocator_test(nalloc_bench-smoke nalloc_bench --iterations 1 --no-counters)
  endif()
  # Allocators to compare with, built by the same compiler with their own
  # defaults into allocators/<name>/lib; the nbench config prefers them to
  # system copies.
  include(ExternalProject)
  cmake_host_system_information(RESULT nalloc_jobs QUERY NUMBER_OF_LOGICAL_CORES)
  ExternalProject_Add(mimalloc
    URL https://github.com/microsoft/mimalloc/archive/refs/tags/v3.5.3.tar.gz
    URL_HASH SHA256=3b4a15153a59905995f7070296ed604bb5ccc00cabb8b93446931aff77224d47
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    INSTALL_DIR "${CMAKE_BINARY_DIR}/allocators/mimalloc"
    CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release
      "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
      "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
      -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR> -DCMAKE_INSTALL_LIBDIR=lib
      -DMI_BUILD_STATIC=OFF -DMI_BUILD_OBJECT=OFF -DMI_BUILD_TESTS=OFF)
  ExternalProject_Add(jemalloc
    URL https://github.com/jemalloc/jemalloc/releases/download/5.4.0/jemalloc-5.4.0.tar.bz2
    URL_HASH SHA256=200776fac271093e7c2f21edd6d62657ecd2be578d9328633f2a86bfa6ef4f1d
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    INSTALL_DIR "${CMAKE_BINARY_DIR}/allocators/jemalloc"
    CONFIGURE_COMMAND <SOURCE_DIR>/configure "CC=${CMAKE_C_COMPILER}"
      "CXX=${CMAKE_CXX_COMPILER}" --prefix=<INSTALL_DIR> --libdir=<INSTALL_DIR>/lib
    BUILD_COMMAND make -j${nalloc_jobs} build_lib_shared
    INSTALL_COMMAND make install_lib_shared)
endif()

if(TARGET malloc_test OR TARGET nalloc_bench)
  list(APPEND nalloc_sources experiments/binding.h)
endif()

foreach(target IN LISTS nalloc_targets)
  if(target MATCHES "^(nalloc|nalloc_core)$" AND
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
set(nalloc_size_artifacts nalloc_core)
set(nalloc_shared_size "")
if(TARGET nalloc)
  list(APPEND nalloc_size_artifacts nalloc)
  set(nalloc_shared_size "-DSHARED=$<TARGET_FILE:nalloc>")
endif()
add_custom_target(size-report ALL
  COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}"
    "-DARCHIVE=$<TARGET_FILE:nalloc_core>" "-DSIZE=${NALLOC_SIZE}"
    ${nalloc_shared_size}
    -P "${PROJECT_SOURCE_DIR}/cmake/size.cmake"
  DEPENDS ${nalloc_size_artifacts}
  VERBATIM)
