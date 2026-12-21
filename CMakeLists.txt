cmake_minimum_required(VERSION 3.25)
project(nalloc VERSION 0.1.0 LANGUAGES C)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(NALLOC_SANITIZER "" CACHE STRING "Sanitizer: empty, address, thread, or fuzzer")
set_property(CACHE NALLOC_SANITIZER PROPERTY STRINGS "" address thread fuzzer)
option(NALLOC_BUILD_BENCHMARKS "Build nbench allocator workloads" OFF)
option(NALLOC_LTO "Optimize the shared allocator across source files" ON)

if(MSVC AND NALLOC_SANITIZER STREQUAL "address")
  set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
endif()

if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|FreeBSD|Windows)$")
  message(FATAL_ERROR "nalloc builds on Linux, macOS, FreeBSD and Windows")
endif()
# Hot entries must not depend on where the linker places them: at the default
# 4-byte alignment, moving code changed 16-byte rolling cost by up to 9 cycles per
# pair (18.6 to 27.7) with identical instructions. Cache-line alignment holds the
# five matrix sizes within 0.5 cycles. 16 bytes did as well on the measured core
# for a fifth of the text cost, and was 1.6 cycles faster at 518 and 831-byte
# batches; 64 is used as margin for other cores. MSVC's cl has no such option
# and takes <stdatomic.h> as an experiment; Windows has no initial-exec TLS.
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
  set(nalloc_core_options /experimental:c11atomics)
elseif(MSVC)
  set(nalloc_core_options /clang:-falign-functions=64)
elseif(WIN32)
  set(nalloc_core_options -falign-functions=64)
else()
  set(nalloc_core_options -ftls-model=initial-exec -falign-functions=64)
endif()

set(nalloc_c src/heap.c src/pool.c src/region.c src/stack.c)
add_library(nalloc_core STATIC ${nalloc_c})
target_include_directories(nalloc_core PUBLIC include PRIVATE src)
set_target_properties(nalloc_core PROPERTIES POSITION_INDEPENDENT_CODE ON
  C_VISIBILITY_PRESET hidden)
target_compile_options(nalloc_core PRIVATE ${nalloc_core_options})
find_package(Threads REQUIRED)
target_link_libraries(nalloc_core PUBLIC Threads::Threads)
set(nalloc_targets nalloc_core)
set(nalloc_sources ${nalloc_c} include/nalloc/nalloc.h src/internal.h src/class.h)
# Sanitizer runtimes own malloc interposition; instrument the explicit core.
# The malloc ABI is preloaded on Linux and FreeBSD.
if(NALLOC_SANITIZER STREQUAL "" AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|FreeBSD)$")
  # Compile the same source with LTO into the malloc-family library.
  add_library(nalloc SHARED src/preload.c ${nalloc_c})
  target_include_directories(nalloc PRIVATE include src)
  target_link_libraries(nalloc PRIVATE Threads::Threads)
  set_source_files_properties(src/preload.c PROPERTIES COMPILE_OPTIONS -fno-builtin)
  target_compile_options(nalloc PRIVATE ${nalloc_core_options})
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
  if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang|GNU|MSVC" OR
      NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|MSVC")
    message(FATAL_ERROR "tests require GNU, Clang or MSVC C/C++ compilers")
  endif()
  # Compile ntest once, outside the tests' clang-tidy runs.
  set(NTEST_HEADER_ONLY OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(ntest
    GIT_REPOSITORY https://github.com/romanpauk/ntest.git
    GIT_TAG ef56d6fe9b489b9b88650a1697f48d436083fb0a)
  FetchContent_MakeAvailable(ntest)
  target_include_directories(ntest_ntest SYSTEM INTERFACE
    "${ntest_SOURCE_DIR}/include")
  include("${ntest_SOURCE_DIR}/cmake/ntest.cmake")
  add_executable(heap_test tests/heap.cc tests/support.cc)
  target_compile_features(heap_test PRIVATE cxx_std_20)
  set_target_properties(heap_test PROPERTIES CXX_EXTENSIONS OFF)
  target_link_libraries(heap_test PRIVATE nalloc_core ntest::main Threads::Threads)
  ntest_discover_tests(heap_test DISCOVERY_TIMEOUT 30 PROPERTIES TIMEOUT 60)
  add_test(NAME heap-size-environment COMMAND "${CMAKE_COMMAND}" -E env
    NALLOC_HEAP_SIZE=1M $<TARGET_FILE:heap_test>
    --run ProcessHeap.SizeComesFromTheEnvironment)
  add_test(NAME heap-size-environment-kib COMMAND "${CMAKE_COMMAND}" -E env
    NALLOC_HEAP_SIZE=1024K $<TARGET_FILE:heap_test>
    --run ProcessHeap.SizeComesFromTheEnvironment)
  if(WIN32)
    add_test(NAME heap-commit-limit COMMAND "${CMAKE_COMMAND}" -E env
      NALLOC_TEST_COMMIT_LIMIT=1 $<TARGET_FILE:heap_test>
      --run SizedHeap.FailedCommitReleasesTheClaim)
    set_tests_properties(heap-commit-limit PROPERTIES TIMEOUT 60)
  endif()
  list(APPEND nalloc_targets heap_test)
  list(APPEND nalloc_sources tests/heap.cc tests/support.cc tests/support.h)
  # Model-based random tester: a seeded run here, libFuzzer in the fuzzer mode.
  add_executable(model_test tests/model.cc)
  target_compile_features(model_test PRIVATE cxx_std_20)
  set_target_properties(model_test PROPERTIES CXX_EXTENSIONS OFF)
  target_link_libraries(model_test PRIVATE nalloc_core)
  # Runs per profile: mixed, pressure, churn; fewer under TSan.
  if(NALLOC_SANITIZER STREQUAL "thread")
    set(model_runs 40 10 6)
  else()
    set(model_runs 100 100 60)
  endif()
  list(GET model_runs 0 model_mixed)
  list(GET model_runs 1 model_pressure)
  list(GET model_runs 2 model_churn)
  add_test(NAME model COMMAND model_test)
  add_test(NAME model-mixed COMMAND model_test --profile mixed
    --runs ${model_mixed} --seed 2)
  add_test(NAME model-pressure COMMAND model_test --profile pressure
    --runs ${model_pressure} --seed 3)
  add_test(NAME model-churn COMMAND model_test --profile churn
    --runs ${model_churn} --seed 4)
  set_tests_properties(model model-mixed model-pressure model-churn
    PROPERTIES TIMEOUT 120)
  # Five minutes of every profile from a random seed, only in the long
  # configuration: ctest --preset dev -C long -L long.
  add_test(NAME model-long CONFIGURATIONS long
    COMMAND model_test --threads --seconds 300 --seed 0)
  set_tests_properties(model-long PROPERTIES LABELS long TIMEOUT 900)
  set_tests_properties(model model-mixed model-pressure model-churn model-long
    PROPERTIES ENVIRONMENT "NALLOC_MODEL_FAILURE=${CMAKE_BINARY_DIR}/Testing/Temporary/model-failure.bin")
  list(APPEND nalloc_targets model_test)
  list(APPEND nalloc_sources tests/model.cc)
  if(NALLOC_SANITIZER STREQUAL "fuzzer")
    if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" OR
        NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
      message(FATAL_ERROR "NALLOC_SANITIZER=${NALLOC_SANITIZER} needs Clang (libFuzzer)")
    endif()
    add_executable(model_fuzz tests/model.cc)
    target_compile_definitions(model_fuzz PRIVATE NALLOC_FUZZER)
    target_compile_features(model_fuzz PRIVATE cxx_std_20)
    set_target_properties(model_fuzz PROPERTIES CXX_EXTENSIONS OFF)
    target_link_libraries(model_fuzz PRIVATE nalloc_core)
    target_link_options(model_fuzz PRIVATE -fsanitize=fuzzer)
    list(APPEND nalloc_targets model_fuzz)
  endif()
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
    add_executable(floor_probe experiments/floor.c)
    target_link_libraries(floor_probe PRIVATE Threads::Threads)
    add_allocator_test(floor-probe floor_probe 8 1)
    add_executable(malloc_test tests/malloc.cc)
    target_compile_features(malloc_test PRIVATE cxx_std_20)
    target_compile_options(malloc_test PRIVATE -fno-builtin)
    target_link_libraries(malloc_test PRIVATE ntest::ntest Threads::Threads ${CMAKE_DL_LIBS})
    add_allocator_test(malloc malloc_test)
    list(APPEND nalloc_targets malloc_test malloc_probe pressure_probe
      thread_probe floor_probe)
    list(APPEND nalloc_sources tests/malloc.cc experiments/malloc.c
      experiments/pressure.c experiments/threads.c experiments/floor.c)
  endif()
endif()

if(NALLOC_BUILD_BENCHMARKS AND TARGET nalloc)
  # The nbench harness: no heap of its own, so the allocator under test serves
  # only the cases.
  FetchContent_Declare(nbench
    GIT_REPOSITORY https://github.com/romanpauk/nbench.git
    GIT_TAG 5790131ffa84e41200ec517bcdd95c1052c6a60c)
  FetchContent_MakeAvailable(nbench)
  set(nalloc_bench_sources benchmarks/main.cc benchmarks/allocation.cc
    benchmarks/threads.cc benchmarks/latency.cc benchmarks/containers.cc)
  add_executable(nalloc_bench ${nalloc_bench_sources})
  target_compile_features(nalloc_bench PRIVATE cxx_std_20)
  set_target_properties(nalloc_bench PROPERTIES CXX_EXTENSIONS OFF)
  # Keep direct allocation calls as calls: no builtin elision or merging.
  set_source_files_properties(benchmarks/allocation.cc benchmarks/threads.cc
    benchmarks/latency.cc PROPERTIES COMPILE_OPTIONS -fno-builtin)
  target_link_libraries(nalloc_bench PRIVATE nbench::nbench Threads::Threads ${CMAKE_DL_LIBS})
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

if(MSVC AND NALLOC_SANITIZER STREQUAL "address")
  foreach(language C CXX)
    string(REGEX REPLACE "[/-]RTC[1su]" "" CMAKE_${language}_FLAGS_DEBUG
      "${CMAKE_${language}_FLAGS_DEBUG}")
  endforeach()
  if(TARGET heap_test AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    # CMake invokes the linker directly, so clang-cl cannot add its runtime.
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /clang:-print-resource-dir
      OUTPUT_VARIABLE clang_resource OUTPUT_STRIP_TRAILING_WHITESPACE
      COMMAND_ERROR_IS_FATAL ANY)
    set(asan_paths "${clang_resource}/lib/x86_64-pc-windows-msvc"
      "${clang_resource}/lib/windows")
    find_file(asan_dll NAMES clang_rt.asan_dynamic.dll clang_rt.asan_dynamic-x86_64.dll
      PATHS ${asan_paths} NO_DEFAULT_PATH NO_CACHE REQUIRED)
    find_file(asan_import NAMES clang_rt.asan_dynamic.lib clang_rt.asan_dynamic-x86_64.lib
      PATHS ${asan_paths} NO_DEFAULT_PATH NO_CACHE REQUIRED)
    find_file(asan_thunk NAMES clang_rt.asan_dynamic_runtime_thunk.lib
      clang_rt.asan_dynamic_runtime_thunk-x86_64.lib
      PATHS ${asan_paths} NO_DEFAULT_PATH NO_CACHE REQUIRED)
    add_custom_target(nalloc_asan_runtime
      COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:heap_test>"
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${asan_dll}"
        "$<TARGET_FILE_DIR:heap_test>" VERBATIM)
  endif()
endif()

foreach(target IN LISTS nalloc_targets)
  if(target MATCHES "^(nalloc|nalloc_core)$" AND
      CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    # Include atomic instructions in the measured core, without runtime dispatch.
    target_compile_options(${target} PRIVATE -mno-outline-atomics)
  endif()
  if(MSVC) # C's standard functions without the CRT's _s variants
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
  endif()
  if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(${target} PRIVATE /W4 /WX)
  elseif(MSVC)
    target_compile_options(${target} PRIVATE /W4 /WX -Wpedantic -Wconversion)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Werror)
  endif()
  if(target MATCHES "_test$" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(${target} PRIVATE -Wno-c11-extensions)
  endif()
  if(NALLOC_SANITIZER STREQUAL "address" AND MSVC)
    target_compile_options(${target} PRIVATE /fsanitize=address)
    target_link_options(${target} PRIVATE /INCREMENTAL:NO)
    if(asan_dll AND target MATCHES "_test$")
      target_link_libraries(${target} PRIVATE "${asan_import}")
      target_link_options(${target} PRIVATE "/WHOLEARCHIVE:${asan_thunk}"
        /INCLUDE:__asan_seh_interceptor /INFERASANLIBS:NO)
      add_dependencies(${target} nalloc_asan_runtime)
    endif()
  elseif(NALLOC_SANITIZER STREQUAL "address")
    target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  elseif(NALLOC_SANITIZER STREQUAL "thread")
    target_compile_options(${target} PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=thread)
  elseif(NALLOC_SANITIZER STREQUAL "fuzzer")
    # Coverage instrumentation in the core too; libFuzzer is linked by model_fuzz.
    target_compile_options(${target} PRIVATE -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-coverage=trace-cmp -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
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
