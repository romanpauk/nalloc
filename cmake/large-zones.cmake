include_guard(GLOBAL)

function(nalloc_generate_large_zones output_directory)
  set(NALLOC_LARGE_ZONE_COUNT 25)
  set(NALLOC_LARGE_ZONE_PAGE_BYTES 4096)
  set(NALLOC_LARGE_ZONE_PAGE_SHIFT 12)
  set(NALLOC_LARGE_ZONE_CHUNK_PAGES 512)
  set(NALLOC_LARGE_ZONE_MIN_BYTES 262144)
  set(NALLOC_LARGE_ZONE_MAX_BYTES 1073741824)
  set(NALLOC_LARGE_ZONE_RECORD_BYTES 8)
  set(
    nalloc_large_zone_bytes
    262144 393216 524288 786432
    1048576 1572864 2097152 3145728
    4194304 6291456 8388608 12582912
    16777216 25165824 33554432 50331648
    67108864 100663296 134217728 201326592
    268435456 402653184 536870912 805306368 1073741824
  )

  list(LENGTH nalloc_large_zone_bytes nalloc_actual_count)
  if(NOT nalloc_actual_count EQUAL NALLOC_LARGE_ZONE_COUNT)
    message(FATAL_ERROR "large zone table must contain exactly 25 candidates")
  endif()

  set(nalloc_records "")
  set(nalloc_previous_bytes 0)
  foreach(zone_bytes IN LISTS nalloc_large_zone_bytes)
    math(EXPR page_remainder
         "${zone_bytes} % ${NALLOC_LARGE_ZONE_PAGE_BYTES}")
    math(EXPR usable_pages
         "${zone_bytes} / ${NALLOC_LARGE_ZONE_PAGE_BYTES}")
    math(EXPR stride_chunks
         "(${usable_pages} + ${NALLOC_LARGE_ZONE_CHUNK_PAGES} - 1) / ${NALLOC_LARGE_ZONE_CHUNK_PAGES}")
    if(NOT page_remainder EQUAL 0 OR
       zone_bytes LESS_EQUAL nalloc_previous_bytes OR
       stride_chunks GREATER 65535)
      message(FATAL_ERROR "invalid generated large-zone geometry")
    endif()
    set(nalloc_previous_bytes ${zone_bytes})
    string(APPEND nalloc_records
           "  {UINT32_C(${usable_pages}), UINT16_C(${stride_chunks}), UINT16_C(0)},\n")
  endforeach()

  list(GET nalloc_large_zone_bytes 0 nalloc_first_bytes)
  list(GET nalloc_large_zone_bytes -1 nalloc_last_bytes)
  if(NOT nalloc_first_bytes EQUAL NALLOC_LARGE_ZONE_MIN_BYTES OR
     NOT nalloc_last_bytes EQUAL NALLOC_LARGE_ZONE_MAX_BYTES)
    message(FATAL_ERROR "large zone table must cover configured boundaries")
  endif()

  file(MAKE_DIRECTORY "${output_directory}/nalloc/internal/generated")
  configure_file(
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/large-zones.h.in"
    "${output_directory}/nalloc/internal/generated/large_zones.h"
    @ONLY
  )
  file(
    WRITE
    "${output_directory}/nalloc/internal/generated/large_zone_data.inc"
    "${nalloc_records}"
  )
endfunction()
