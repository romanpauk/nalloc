if(NOT DEFINED PROGRAM OR NOT DEFINED OUTPUT)
  message(FATAL_ERROR "PROGRAM and OUTPUT are required")
endif()
execute_process(
  COMMAND "${PROGRAM}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE content
  ERROR_VARIABLE error
)
if(result)
  message(FATAL_ERROR "Environment reporter failed (${result}): ${error}")
endif()
file(WRITE "${OUTPUT}" "${content}")
message(STATUS "Wrote ${OUTPUT}")
