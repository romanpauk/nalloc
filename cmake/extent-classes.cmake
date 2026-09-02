include_guard(GLOBAL)

function(nalloc_generate_extent_classes output_directory)
  set(NALLOC_EXTENT_CLASS_COUNT 25)
  set(NALLOC_EXTENT_PAGE_BYTES 4096)
  set(NALLOC_EXTENT_PAGE_SHIFT 12)
  set(NALLOC_EXTENT_CHUNK_PAGES 512)
  set(NALLOC_EXTENT_CLASS_MIN_BYTES 262144)
  set(NALLOC_EXTENT_MAX_BYTES 1073741824)
  set(NALLOC_EXTENT_CLASS_RECORD_BYTES 8)
  set(
    nalloc_extent_class_bytes
    262144 393216 524288 786432
    1048576 1572864 2097152 3145728
    4194304 6291456 8388608 12582912
    16777216 25165824 33554432 50331648
    67108864 100663296 134217728 201326592
    268435456 402653184 536870912 805306368 1073741824
  )

  list(LENGTH nalloc_extent_class_bytes nalloc_actual_count)
  if(NOT nalloc_actual_count EQUAL NALLOC_EXTENT_CLASS_COUNT)
    message(FATAL_ERROR "extent-class table must contain exactly 25 entries")
  endif()

  set(nalloc_records "")
  set(nalloc_previous_bytes 0)
  foreach(class_bytes IN LISTS nalloc_extent_class_bytes)
    math(EXPR page_remainder
         "${class_bytes} % ${NALLOC_EXTENT_PAGE_BYTES}")
    math(EXPR usable_pages
         "${class_bytes} / ${NALLOC_EXTENT_PAGE_BYTES}")
    math(EXPR stride_chunks
         "(${usable_pages} + ${NALLOC_EXTENT_CHUNK_PAGES} - 1) / ${NALLOC_EXTENT_CHUNK_PAGES}")
    if(NOT page_remainder EQUAL 0 OR
       class_bytes LESS_EQUAL nalloc_previous_bytes OR
       stride_chunks GREATER 65535)
      message(FATAL_ERROR "invalid generated extent-class geometry")
    endif()
    set(nalloc_previous_bytes ${class_bytes})
    string(APPEND nalloc_records
           "  {UINT32_C(${usable_pages}), UINT16_C(${stride_chunks}), UINT16_C(0)},\n")
  endforeach()

  list(GET nalloc_extent_class_bytes 0 nalloc_first_bytes)
  list(GET nalloc_extent_class_bytes -1 nalloc_last_bytes)
  if(NOT nalloc_first_bytes EQUAL NALLOC_EXTENT_CLASS_MIN_BYTES OR
     NOT nalloc_last_bytes EQUAL NALLOC_EXTENT_MAX_BYTES)
    message(FATAL_ERROR "extent-class table must cover configured boundaries")
  endif()

  file(MAKE_DIRECTORY "${output_directory}/nalloc/internal/generated")
  configure_file(
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/extent-classes.h.in"
    "${output_directory}/nalloc/internal/generated/extent_classes.h"
    @ONLY
  )
  file(
    WRITE
    "${output_directory}/nalloc/internal/generated/extent_class_data.inc"
    "${nalloc_records}"
  )

  set(NALLOC_EXTENT_PARTITION_PROFILE_COUNT 3)
  set(NALLOC_EXTENT_PARTITION_RESERVE_DIVISOR 8)
  set(NALLOC_EXTENT_PARTITION_RECORD_BYTES 8)
  set(NALLOC_EXTENT_PARTITION_CLASS_SPAN_BYTES 8)
  set(nalloc_profile_chunk_counts 8388608 2097152 524288)
  set(nalloc_partition_records "")
  set(nalloc_partition_class_records "")
  foreach(chunk_count IN LISTS nalloc_profile_chunk_counts)
    math(EXPR extent_chunk_budget
         "${chunk_count} / ${NALLOC_EXTENT_PARTITION_RESERVE_DIVISOR}")
    math(EXPR ordinary_chunk_count "${chunk_count} - ${extent_chunk_budget}")
    math(EXPR class_chunk_share
         "${extent_chunk_budget} / ${NALLOC_EXTENT_CLASS_COUNT}")
    math(EXPR ordinary_group_remainder
         "${ordinary_chunk_count} % 256")
    if(NOT ordinary_group_remainder EQUAL 0)
      message(FATAL_ERROR "ordinary partition must end on a claim-group boundary")
    endif()
    string(APPEND nalloc_partition_records
           "  {UINT32_C(${chunk_count}), UINT32_C(${ordinary_chunk_count})},\n")
    string(APPEND nalloc_partition_class_records "  {\n")
    set(cursor ${ordinary_chunk_count})
    set(class_index 0)
    foreach(class_bytes IN LISTS nalloc_extent_class_bytes)
      math(EXPR usable_pages
           "${class_bytes} / ${NALLOC_EXTENT_PAGE_BYTES}")
      math(EXPR stride_chunks
           "(${usable_pages} + ${NALLOC_EXTENT_CHUNK_PAGES} - 1) / ${NALLOC_EXTENT_CHUNK_PAGES}")
      math(EXPR alignment_remainder "${cursor} % ${stride_chunks}")
      if(alignment_remainder EQUAL 0)
        set(aligned_cursor ${cursor})
      else()
        math(EXPR aligned_cursor
             "${cursor} + ${stride_chunks} - ${alignment_remainder}")
      endif()
      math(EXPR extent_count "${class_chunk_share} / ${stride_chunks}")
      math(EXPR span_chunks "${extent_count} * ${stride_chunks}")
      math(EXPR span_end "${aligned_cursor} + ${span_chunks}")
      if(extent_count LESS 1 OR extent_count GREATER 4294967294 OR
         span_end GREATER chunk_count)
        message(FATAL_ERROR "generated extent partition does not fit profile")
      endif()
      string(APPEND nalloc_partition_class_records
             "    {UINT32_C(${aligned_cursor}), UINT32_C(${extent_count})},\n")
      set(cursor ${span_end})
      math(EXPR class_index "${class_index} + 1")
    endforeach()
    if(NOT class_index EQUAL NALLOC_EXTENT_CLASS_COUNT)
      message(FATAL_ERROR "extent partition must contain every generated extent class")
    endif()
    string(APPEND nalloc_partition_class_records "  },\n")
  endforeach()

  configure_file(
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/extent-partitions.h.in"
    "${output_directory}/nalloc/internal/generated/extent_partitions.h"
    @ONLY
  )
  file(
    WRITE
    "${output_directory}/nalloc/internal/generated/extent_partition_data.inc"
    "${nalloc_partition_records}"
  )
  file(
    WRITE
    "${output_directory}/nalloc/internal/generated/extent_partition_class_data.inc"
    "${nalloc_partition_class_records}"
  )
endfunction()
