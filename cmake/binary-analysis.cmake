include_guard(GLOBAL)

include(CMakeParseArguments)

function(nalloc_binary_analysis_init)
  find_program(NALLOC_SIZE_EXECUTABLE NAMES llvm-size size)
  find_program(NALLOC_OBJDUMP_EXECUTABLE NAMES llvm-objdump objdump)
  mark_as_advanced(NALLOC_SIZE_EXECUTABLE NALLOC_OBJDUMP_EXECUTABLE)
  add_custom_target(size-report)
  add_custom_target(assembly-report)
endfunction()

function(nalloc_binary_analysis_enable)
  cmake_parse_arguments(arg "" "TARGET" "" ${ARGN})
  if(arg_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "Unknown binary analysis arguments: ${arg_UNPARSED_ARGUMENTS}")
  endif()
  if(NOT arg_TARGET OR NOT TARGET ${arg_TARGET})
    message(FATAL_ERROR "Binary analysis needs an existing TARGET")
  endif()
  if(NALLOC_SIZE_EXECUTABLE)
    add_custom_target(
      ${arg_TARGET}-size
      COMMAND "${NALLOC_SIZE_EXECUTABLE}" "$<TARGET_FILE:${arg_TARGET}>"
      DEPENDS ${arg_TARGET}
      COMMENT "Reporting binary sections for ${arg_TARGET}"
      VERBATIM
    )
    add_dependencies(size-report ${arg_TARGET}-size)
  endif()
  if(NALLOC_OBJDUMP_EXECUTABLE)
    add_custom_target(
      ${arg_TARGET}-assembly
      COMMAND "${NALLOC_OBJDUMP_EXECUTABLE}" -d "$<TARGET_FILE:${arg_TARGET}>"
      DEPENDS ${arg_TARGET}
      COMMENT "Disassembling ${arg_TARGET}"
      VERBATIM
    )
    add_dependencies(assembly-report ${arg_TARGET}-assembly)
  endif()
endfunction()

