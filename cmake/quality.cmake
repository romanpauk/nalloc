include_guard(GLOBAL)

include(CMakeParseArguments)
include(${CMAKE_CURRENT_LIST_DIR}/clang-format.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/clang-tidy.cmake)

function(nalloc_configure_quality_targets)
  cmake_parse_arguments(arg "" "" "TARGETS" ${ARGN})
  if(arg_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "Unknown quality arguments: ${arg_UNPARSED_ARGUMENTS}")
  endif()
  if(NOT arg_TARGETS)
    message(FATAL_ERROR "nalloc_configure_quality_targets needs TARGETS")
  endif()

  find_program(
    CLANG_FORMAT_EXECUTABLE
    NAMES clang-format clang-format-22 clang-format-21 clang-format-20
  )
  find_program(
    CLANG_TIDY_EXECUTABLE
    NAMES clang-tidy clang-tidy-22 clang-tidy-21 clang-tidy-20
  )
  mark_as_advanced(CLANG_FORMAT_EXECUTABLE CLANG_TIDY_EXECUTABLE)
  if(NOT CLANG_FORMAT_EXECUTABLE OR NOT CLANG_TIDY_EXECUTABLE)
    message(
      FATAL_ERROR
      "clang-format and clang-tidy are required when quality targets are enabled"
    )
  endif()

  nalloc_clang_format_init(
    EXECUTABLE "${CLANG_FORMAT_EXECUTABLE}"
    STYLE_FILE ${PROJECT_SOURCE_DIR}/.clang-format
  )

  set(
    tidy_checks
    "-*"
    "bugprone-*"
    "performance-*"
    "portability-*"
    "readability-avoid-unconditional-preprocessor-if"
    "readability-duplicate-include"
    "readability-misleading-indentation"
    "readability-redundant-declaration"
  )
  set(
    tidy_config
    "{WarningsAsErrors: '*', CheckOptions: [{key: bugprone-assert-side-effect.AssertMacros, value: 'assert'}]}"
  )
  if(NALLOC_ENABLE_CLANG_TIDY)
    nalloc_clang_tidy_init(
      ENABLED
      QUIET
      EXECUTABLE "${CLANG_TIDY_EXECUTABLE}"
      CHECKS ${tidy_checks}
      CONFIG "${tidy_config}"
      HEADER_FILTER "^${PROJECT_SOURCE_DIR}/(benchmarks|experiments|include|src|tests|tools)/.*"
    )
  else()
    nalloc_clang_tidy_init(
      QUIET
      EXECUTABLE "${CLANG_TIDY_EXECUTABLE}"
      CHECKS ${tidy_checks}
      CONFIG "${tidy_config}"
      HEADER_FILTER "^${PROJECT_SOURCE_DIR}/(benchmarks|experiments|include|src|tests|tools)/.*"
      CONFIGURE_PRESET tidy
      BUILD_PRESET tidy
      SOURCE_DIR "${PROJECT_SOURCE_DIR}"
    )
  endif()

  foreach(target IN LISTS arg_TARGETS)
    if(NOT TARGET ${target})
      message(FATAL_ERROR "Quality target is unavailable: ${target}")
    endif()
    nalloc_clang_format_enable(TARGET ${target})
    nalloc_clang_tidy_enable(TARGET ${target})
  endforeach()

  add_custom_target(check DEPENDS check-format check-tidy)
endfunction()
