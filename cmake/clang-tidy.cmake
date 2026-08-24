include_guard(GLOBAL)

include(CMakeParseArguments)

if(DEFINED NALLOC_CLANG_TIDY_DRIVER)
  foreach(
    required
    IN ITEMS
      NALLOC_CLANG_TIDY_CONFIGURE_PRESET
      NALLOC_CLANG_TIDY_BUILD_PRESET
      NALLOC_CLANG_TIDY_SOURCE_DIR
      NALLOC_CLANG_TIDY_CHECK_TARGET
  )
    if(NOT DEFINED ${required})
      message(FATAL_ERROR "clang-tidy driver variable is missing: ${required}")
    endif()
  endforeach()
  set(configure_command
      "${CMAKE_COMMAND}" --preset "${NALLOC_CLANG_TIDY_CONFIGURE_PRESET}"
  )
  if(NALLOC_CLANG_TIDY_EXECUTABLE)
    list(
      APPEND configure_command
      "-DCLANG_TIDY_EXECUTABLE:FILEPATH=${NALLOC_CLANG_TIDY_EXECUTABLE}"
    )
  endif()
  execute_process(
    COMMAND ${configure_command}
    WORKING_DIRECTORY "${NALLOC_CLANG_TIDY_SOURCE_DIR}"
    COMMAND_ERROR_IS_FATAL ANY
  )
  execute_process(
    COMMAND
      "${CMAKE_COMMAND}" --build --preset "${NALLOC_CLANG_TIDY_BUILD_PRESET}"
      --target "${NALLOC_CLANG_TIDY_CHECK_TARGET}"
    WORKING_DIRECTORY "${NALLOC_CLANG_TIDY_SOURCE_DIR}"
    COMMAND_ERROR_IS_FATAL ANY
  )
  return()
endif()

function(_nalloc_clang_tidy_add_driver target nested_target)
  get_property(preset GLOBAL PROPERTY NALLOC_CLANG_TIDY_CONFIGURE_PRESET)
  get_property(build_preset GLOBAL PROPERTY NALLOC_CLANG_TIDY_BUILD_PRESET)
  get_property(source_dir GLOBAL PROPERTY NALLOC_CLANG_TIDY_SOURCE_DIR)
  get_property(executable GLOBAL PROPERTY NALLOC_CLANG_TIDY_EXECUTABLE)
  get_property(module_file GLOBAL PROPERTY NALLOC_CLANG_TIDY_MODULE_FILE)
  add_custom_target(
    ${target}
    COMMAND
      ${CMAKE_COMMAND}
      -DNALLOC_CLANG_TIDY_DRIVER=ON
      "-DNALLOC_CLANG_TIDY_CONFIGURE_PRESET=${preset}"
      "-DNALLOC_CLANG_TIDY_BUILD_PRESET=${build_preset}"
      "-DNALLOC_CLANG_TIDY_SOURCE_DIR=${source_dir}"
      "-DNALLOC_CLANG_TIDY_CHECK_TARGET=${nested_target}"
      "-DNALLOC_CLANG_TIDY_EXECUTABLE=${executable}"
      -P "${module_file}"
    WORKING_DIRECTORY "${source_dir}"
    COMMENT "Running dependency-aware clang-tidy target ${nested_target}"
    USES_TERMINAL
    VERBATIM
  )
endfunction()

function(nalloc_clang_tidy_init)
  cmake_parse_arguments(
    arg
    "ENABLED;QUIET"
    "EXECUTABLE;CHECK_TARGET;CONFIG;HEADER_FILTER;CONFIGURE_PRESET;BUILD_PRESET;SOURCE_DIR"
    "CHECKS"
    ${ARGN}
  )
  if(arg_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "Unknown clang-tidy arguments: ${arg_UNPARSED_ARGUMENTS}")
  endif()
  get_property(initialized GLOBAL PROPERTY NALLOC_CLANG_TIDY_INITIALIZED)
  if(initialized)
    message(FATAL_ERROR "nalloc_clang_tidy_init may only be called once")
  endif()
  if(NOT arg_EXECUTABLE)
    message(FATAL_ERROR "nalloc_clang_tidy_init requires EXECUTABLE")
  endif()
  if(NOT arg_CHECK_TARGET)
    set(arg_CHECK_TARGET check-tidy)
  endif()
  if(TARGET ${arg_CHECK_TARGET})
    message(FATAL_ERROR "clang-tidy target already exists: ${arg_CHECK_TARGET}")
  endif()

  set(command "${arg_EXECUTABLE}")
  if(arg_CHECKS)
    list(JOIN arg_CHECKS "," checks)
    list(APPEND command "-checks=${checks}")
  endif()
  if(arg_CONFIG)
    list(APPEND command "-config=${arg_CONFIG}")
  endif()
  if(arg_HEADER_FILTER)
    list(APPEND command "-header-filter=${arg_HEADER_FILTER}")
  endif()
  if(arg_QUIET)
    list(APPEND command --quiet)
  endif()

  set_property(GLOBAL PROPERTY NALLOC_CLANG_TIDY_INITIALIZED TRUE)
  set_property(GLOBAL PROPERTY NALLOC_CLANG_TIDY_ENABLED "${arg_ENABLED}")
  set_property(GLOBAL PROPERTY NALLOC_CLANG_TIDY_COMMAND "${command}")
  set_property(GLOBAL PROPERTY NALLOC_CLANG_TIDY_EXECUTABLE "${arg_EXECUTABLE}")
  set_property(GLOBAL PROPERTY NALLOC_CLANG_TIDY_CHECK_TARGET "${arg_CHECK_TARGET}")
  set_property(GLOBAL PROPERTY NALLOC_CLANG_TIDY_MODULE_FILE "${CMAKE_CURRENT_FUNCTION_LIST_FILE}")

  if(arg_ENABLED)
    add_custom_target(${arg_CHECK_TARGET})
    return()
  endif()
  if(NOT arg_CONFIGURE_PRESET OR NOT arg_BUILD_PRESET)
    message(FATAL_ERROR "Disabled tidy mode needs configure/build presets")
  endif()
  if(NOT arg_SOURCE_DIR)
    set(arg_SOURCE_DIR "${CMAKE_SOURCE_DIR}")
  endif()
  set_property(GLOBAL PROPERTY NALLOC_CLANG_TIDY_CONFIGURE_PRESET "${arg_CONFIGURE_PRESET}")
  set_property(GLOBAL PROPERTY NALLOC_CLANG_TIDY_BUILD_PRESET "${arg_BUILD_PRESET}")
  set_property(GLOBAL PROPERTY NALLOC_CLANG_TIDY_SOURCE_DIR "${arg_SOURCE_DIR}")
  _nalloc_clang_tidy_add_driver(${arg_CHECK_TARGET} ${arg_CHECK_TARGET})
endfunction()

function(nalloc_clang_tidy_enable)
  cmake_parse_arguments(arg "" "TARGET" "" ${ARGN})
  if(arg_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "Unknown clang-tidy arguments: ${arg_UNPARSED_ARGUMENTS}")
  endif()
  if(NOT arg_TARGET OR NOT TARGET ${arg_TARGET})
    message(FATAL_ERROR "nalloc_clang_tidy_enable needs an existing target")
  endif()
  get_target_property(target_type ${arg_TARGET} TYPE)
  if(NOT target_type MATCHES "^(EXECUTABLE|STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY)$")
    message(FATAL_ERROR "clang-tidy needs a compilation target: ${arg_TARGET}")
  endif()
  set(check_target "${arg_TARGET}-check-tidy")
  if(TARGET ${check_target})
    message(FATAL_ERROR "clang-tidy already enabled for ${arg_TARGET}")
  endif()

  get_property(enabled GLOBAL PROPERTY NALLOC_CLANG_TIDY_ENABLED)
  if(enabled)
    get_property(command GLOBAL PROPERTY NALLOC_CLANG_TIDY_COMMAND)
    get_property(aggregate GLOBAL PROPERTY NALLOC_CLANG_TIDY_CHECK_TARGET)
    set_property(TARGET ${arg_TARGET} PROPERTY C_CLANG_TIDY "${command}")
    set_property(TARGET ${arg_TARGET} PROPERTY CXX_CLANG_TIDY "${command}")
    add_custom_target(${check_target} DEPENDS ${arg_TARGET})
    add_dependencies(${aggregate} ${check_target})
  else()
    _nalloc_clang_tidy_add_driver(${check_target} ${check_target})
  endif()
endfunction()
