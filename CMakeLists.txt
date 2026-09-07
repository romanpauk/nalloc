cmake_minimum_required(VERSION 3.25)
project(nalloc VERSION 0.1.0 LANGUAGES C)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(NALLOC_SANITIZER "" CACHE STRING "Sanitizer: empty, address, or thread")
set_property(CACHE NALLOC_SANITIZER PROPERTY STRINGS "" address thread)

add_library(nalloc_range STATIC src/range.c)
target_include_directories(nalloc_range PUBLIC src)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
  # Include atomic instructions in the measured core, without runtime dispatch.
  target_compile_options(nalloc_range PRIVATE -mno-outline-atomics)
endif()
set(nalloc_targets nalloc_range)
set(nalloc_sources src/range.c src/range.h)

include(CTest)
if(BUILD_TESTING)
  find_package(Threads REQUIRED)
  add_executable(range_test tests/range.c)
  target_link_libraries(range_test PRIVATE nalloc_range Threads::Threads)
  add_test(NAME range COMMAND range_test)
  set_tests_properties(range PROPERTIES TIMEOUT 60)
  list(APPEND nalloc_targets range_test)
  list(APPEND nalloc_sources tests/range.c)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(reuse_probe experiments/reuse.c)
    target_link_libraries(reuse_probe PRIVATE nalloc_range)
    add_test(NAME reuse COMMAND reuse_probe)
    set_tests_properties(reuse PROPERTIES TIMEOUT 30)
    list(APPEND nalloc_targets reuse_probe)
    list(APPEND nalloc_sources experiments/reuse.c)
  endif()
endif()

foreach(target IN LISTS nalloc_targets)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Werror)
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
add_custom_target(size-report ALL
  COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}"
    "-DARCHIVE=$<TARGET_FILE:nalloc_range>" "-DSIZE=${NALLOC_SIZE}"
    "-DTEXT_LIMIT=$<IF:$<AND:$<CONFIG:Release>,$<STREQUAL:${NALLOC_SANITIZER},>>,16384,0>"
    -P "${PROJECT_SOURCE_DIR}/cmake/size.cmake"
  DEPENDS nalloc_range
  VERBATIM)
