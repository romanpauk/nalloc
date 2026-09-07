find_program(NALLOC_FORMAT NAMES clang-format clang-format-22 clang-format-21 REQUIRED)
find_program(NALLOC_TIDY NAMES clang-tidy clang-tidy-22 clang-tidy-21 REQUIRED)
add_custom_target(format
  COMMAND "${NALLOC_FORMAT}" -i ${nalloc_sources}
  WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" VERBATIM)
add_custom_target(check-format
  COMMAND "${NALLOC_FORMAT}" --dry-run --Werror ${nalloc_sources}
  WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" VERBATIM)
add_custom_target(check-tidy)
foreach(source IN LISTS nalloc_sources)
  if(source MATCHES "[.](c|cc)$")
    set(tidy_options)
    if(source STREQUAL "tests/main.cc")
      # GoogleTest RegisterTest transfers a factory to an opaque registry;
      # this checker incorrectly diagnoses the allocation in Google's header.
      list(APPEND tidy_options --checks=-clang-analyzer-cplusplus.NewDeleteLeaks)
    endif()
    add_custom_command(TARGET check-tidy POST_BUILD
      COMMAND "${NALLOC_TIDY}" "${PROJECT_SOURCE_DIR}/${source}"
        "-p=${PROJECT_BINARY_DIR}" ${tidy_options} --quiet
      VERBATIM)
  endif()
endforeach()
add_custom_target(check DEPENDS check-format check-tidy size-report)
