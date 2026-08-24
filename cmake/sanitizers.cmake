include_guard(GLOBAL)

set(
  NALLOC_SANITIZER
  "none"
  CACHE STRING
  "Sanitizer mode: none, address (ASan+UBSan), or thread (TSan)"
)
set_property(CACHE NALLOC_SANITIZER PROPERTY STRINGS none address thread)

function(nalloc_configure_sanitizers target)
  if(NALLOC_SANITIZER STREQUAL "none")
    return()
  endif()
  if(NOT NALLOC_SANITIZER MATCHES "^(address|thread)$")
    message(FATAL_ERROR "Unknown NALLOC_SANITIZER: ${NALLOC_SANITIZER}")
  endif()
  if(CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "Sanitizers are unavailable while cross-compiling")
  endif()

  if(MSVC)
    if(NOT NALLOC_SANITIZER STREQUAL "address")
      message(FATAL_ERROR "MSVC supports only the address sanitizer preset")
    endif()
    target_compile_options(${target} INTERFACE /fsanitize=address)
    target_link_options(${target} INTERFACE /fsanitize=address)
    return()
  endif()

  if(NOT CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    message(FATAL_ERROR "Unsupported sanitizer compiler: ${CMAKE_C_COMPILER_ID}")
  endif()
  if(NALLOC_SANITIZER STREQUAL "address")
    set(sanitizer_flags -fsanitize=address,undefined -fno-sanitize-recover=all)
  else()
    set(sanitizer_flags -fsanitize=thread -fno-sanitize-recover=all)
  endif()
  target_compile_options(
    ${target}
    INTERFACE
      -O1
      -g
      -fno-omit-frame-pointer
      ${sanitizer_flags}
  )
  target_link_options(${target} INTERFACE ${sanitizer_flags})
endfunction()

