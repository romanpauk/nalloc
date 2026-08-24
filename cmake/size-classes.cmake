include_guard(GLOBAL)

function(nalloc_generate_size_classes output_directory)
  set(NALLOC_SIZE_CLASS_COUNT 40)
  set(NALLOC_SIZE_CLASS_QUANTUM 16)
  set(NALLOC_SIZE_CLASS_QUANTUM_SHIFT 4)
  set(NALLOC_SIZE_CLASS_MIN_ALIGNMENT 16)
  set(NALLOC_SIZE_CLASS_TINY_LIMIT 128)
  set(NALLOC_SIZE_CLASS_SMALL_LIMIT 32768)
  set(NALLOC_SIZE_CLASS_PAGE_BYTES 4096)
  set(NALLOC_SIZE_CLASS_PAGE_SHIFT 12)
  set(NALLOC_SIZE_CLASS_MAX_SLAB_PAGES 32)
  set(NALLOC_SIZE_CLASS_MAX_SLAB_BYTES 131072)
  set(NALLOC_SIZE_CLASS_MAX_SLOTS 256)
  set(NALLOC_SIZE_CLASS_CONTROL_BYTES 128)
  set(NALLOC_SIZE_CLASS_DESCRIPTOR_BYTES 8)
  set(NALLOC_SIZE_CLASS_PAGE_PENALTY_PPM 1000)
  set(NALLOC_SIZE_CLASS_RECORD_BYTES 16)
  set(
    nalloc_class_sizes
    16 32 48 64 80 96 112 128
    160 192 224 256
    320 384 448 512
    640 768 896 1024
    1280 1536 1792 2048
    2560 3072 3584 4096
    5120 6144 7168 8192
    10240 12288 14336 16384
    20480 24576 28672 32768
  )
  list(LENGTH nalloc_class_sizes nalloc_actual_count)
  if(NOT nalloc_actual_count EQUAL NALLOC_SIZE_CLASS_COUNT)
    message(FATAL_ERROR "C40 must contain exactly 40 classes")
  endif()

  set(nalloc_records "")
  set(nalloc_previous_size 0)
  foreach(class_size IN LISTS nalloc_class_sizes)
    math(EXPR class_units "${class_size} / ${NALLOC_SIZE_CLASS_QUANTUM}")
    math(EXPR aligned_size
         "${class_units} * ${NALLOC_SIZE_CLASS_QUANTUM}")
    math(EXPR alignment_remainder
         "${class_size} % ${NALLOC_SIZE_CLASS_MIN_ALIGNMENT}")
    if(NOT aligned_size EQUAL class_size OR NOT alignment_remainder EQUAL 0 OR
       class_size LESS_EQUAL nalloc_previous_size OR
       class_size GREATER NALLOC_SIZE_CLASS_SMALL_LIMIT)
      message(FATAL_ERROR "C40 sizes must be increasing aligned small sizes")
    endif()
    set(nalloc_previous_size ${class_size})

    unset(best_score)
    foreach(pages RANGE 1 ${NALLOC_SIZE_CLASS_MAX_SLAB_PAGES})
      math(EXPR slab_bytes "${pages} * ${NALLOC_SIZE_CLASS_PAGE_BYTES}")
      math(EXPR slots "${slab_bytes} / ${class_size}")
      if(slots GREATER NALLOC_SIZE_CLASS_MAX_SLOTS)
        set(slots ${NALLOC_SIZE_CLASS_MAX_SLOTS})
      endif()
      if(slots EQUAL 0)
        continue()
      endif()
      math(EXPR useful_bytes "${slots} * ${class_size}")
      math(EXPR tail_bytes "${slab_bytes} - ${useful_bytes}")
      math(EXPR metadata_bytes
           "${NALLOC_SIZE_CLASS_CONTROL_BYTES} + ${pages} * ${NALLOC_SIZE_CLASS_DESCRIPTOR_BYTES}")
      math(EXPR overhead_ppm
           "(${tail_bytes} + ${metadata_bytes}) * 1000000 / ${useful_bytes}")
      math(EXPR score
           "${overhead_ppm} + ${pages} * ${NALLOC_SIZE_CLASS_PAGE_PENALTY_PPM}")
      if(NOT DEFINED best_score OR score LESS best_score)
        set(best_score ${score})
        set(best_pages ${pages})
        set(best_slots ${slots})
        set(best_tail ${tail_bytes})
      endif()
    endforeach()

    if(NOT DEFINED best_score)
      message(FATAL_ERROR "C40 shape search failed for ${class_size}")
    endif()
    math(EXPR best_slab_bytes
         "${best_pages} * ${NALLOC_SIZE_CLASS_PAGE_BYTES}")
    if(best_slab_bytes GREATER NALLOC_SIZE_CLASS_MAX_SLAB_BYTES)
      message(FATAL_ERROR "C40 shape exceeds bounded reciprocal geometry")
    endif()
    math(EXPR reciprocal
         "(4294967296 + ${class_size} - 1) / ${class_size}")
    math(EXPR valid_bits "${best_slots} % 64")
    if(valid_bits EQUAL 0)
      set(final_mask "UINT64_MAX")
    elseif(valid_bits EQUAL 63)
      set(final_mask "UINT64_C(0x7fffffffffffffff)")
    else()
      math(EXPR mask_value "(1 << ${valid_bits}) - 1"
           OUTPUT_FORMAT HEXADECIMAL)
      set(final_mask "UINT64_C(${mask_value})")
    endif()
    math(EXPR encoded_slots "${best_slots} - 1")
    string(
      APPEND nalloc_records
      "  {${final_mask}, UINT32_C(${reciprocal}), UINT16_C(${class_units}), UINT8_C(${encoded_slots}), UINT8_C(${best_pages})},\n"
    )
  endforeach()

  list(GET nalloc_class_sizes 0 nalloc_first_size)
  list(GET nalloc_class_sizes -1 nalloc_last_size)
  if(NOT nalloc_first_size EQUAL NALLOC_SIZE_CLASS_QUANTUM OR
     NOT nalloc_last_size EQUAL NALLOC_SIZE_CLASS_SMALL_LIMIT)
    message(FATAL_ERROR "C40 must cover the complete configured small regime")
  endif()

  file(MAKE_DIRECTORY "${output_directory}/nalloc/internal/generated")
  configure_file(
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/size-classes.h.in"
    "${output_directory}/nalloc/internal/generated/size_classes.h"
    @ONLY
  )
  file(
    WRITE
    "${output_directory}/nalloc/internal/generated/size_class_data.inc"
    "${nalloc_records}"
  )
endfunction()
