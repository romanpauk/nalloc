include_guard(GLOBAL)

function(nalloc_generate_allocation_policy output_directory)
  set(NALLOC_ALLOCATION_POLICY_COUNT 2)
  set(NALLOC_ALLOCATION_POLICY_DEFAULT_ID 1)
  set(NALLOC_ALLOCATION_POLICY_PAGE_BYTES 4096)
  set(NALLOC_ALLOCATION_POLICY_PAGE_SHIFT 12)
  set(NALLOC_ALLOCATION_POLICY_SMALL_ALIGNMENT 16)
  set(NALLOC_ALLOCATION_POLICY_MAX_ALIGNMENT 4096)
  set(NALLOC_ALLOCATION_POLICY_RECORD_BYTES 2)
  set(nalloc_medium_limits 262144 1048576)

  list(LENGTH nalloc_medium_limits nalloc_actual_count)
  if(NOT nalloc_actual_count EQUAL NALLOC_ALLOCATION_POLICY_COUNT)
    message(FATAL_ERROR "allocation policy must contain exactly two candidates")
  endif()
  if(NALLOC_ALLOCATION_POLICY_DEFAULT_ID GREATER_EQUAL nalloc_actual_count)
    message(FATAL_ERROR "allocation-policy default must name a candidate")
  endif()
  list(GET nalloc_medium_limits ${NALLOC_ALLOCATION_POLICY_DEFAULT_ID}
       nalloc_default_medium_limit)
  if(NOT nalloc_default_medium_limit EQUAL 1048576)
    message(FATAL_ERROR "measured allocation-policy default must remain 1 MiB")
  endif()
  set(NALLOC_ALLOCATION_POLICY_DEFAULT_MEDIUM_MAX_BYTES
      ${nalloc_default_medium_limit})

  set(nalloc_records "")
  set(nalloc_previous_limit 0)
  foreach(medium_limit IN LISTS nalloc_medium_limits)
    math(EXPR remainder
         "${medium_limit} % ${NALLOC_ALLOCATION_POLICY_PAGE_BYTES}")
    math(EXPR medium_pages
         "${medium_limit} / ${NALLOC_ALLOCATION_POLICY_PAGE_BYTES}")
    if(NOT remainder EQUAL 0 OR medium_limit LESS_EQUAL nalloc_previous_limit OR
       medium_pages GREATER 512)
      message(FATAL_ERROR "invalid generated medium threshold")
    endif()
    set(nalloc_previous_limit ${medium_limit})
    string(APPEND nalloc_records "  {UINT16_C(${medium_pages})},\n")
  endforeach()

  file(MAKE_DIRECTORY "${output_directory}/nalloc/internal/generated")
  configure_file(
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/allocation-policy.h.in"
    "${output_directory}/nalloc/internal/generated/allocation_policy.h"
    @ONLY
  )
  file(
    WRITE
    "${output_directory}/nalloc/internal/generated/allocation_policy_data.inc"
    "${nalloc_records}"
  )
endfunction()
