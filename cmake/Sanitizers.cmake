# Optional developer instrumentation. Ordinary builds do not change flags.
set(READER_SANITIZER "NONE" CACHE STRING "Runtime checks: NONE, ADDRESS (ASan+UBSan), or THREAD (TSan)")
set_property(CACHE READER_SANITIZER PROPERTY STRINGS NONE ADDRESS THREAD)
if(NOT READER_SANITIZER MATCHES "^(NONE|ADDRESS|THREAD)$")
  message(FATAL_ERROR "READER_SANITIZER must be NONE, ADDRESS or THREAD; use separate build directories")
endif()
if(NOT READER_SANITIZER STREQUAL "NONE")
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
      NOT CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang)$" OR
      NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    message(FATAL_ERROR "READER_SANITIZER requires Linux with GCC or Clang for C and C++")
  endif()
  if(READER_SANITIZER STREQUAL "ADDRESS")
    set(READER_SANITIZER_FLAGS -fsanitize=address,undefined)
  else()
    set(READER_SANITIZER_FLAGS -fsanitize=thread)
  endif()
  add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:${READER_SANITIZER_FLAGS}>
    $<$<COMPILE_LANGUAGE:C,CXX>:-fno-omit-frame-pointer>
    $<$<COMPILE_LANGUAGE:C,CXX>:-fno-optimize-sibling-calls>
    $<$<COMPILE_LANGUAGE:C,CXX>:-O1>
    $<$<COMPILE_LANGUAGE:C,CXX>:-g1>
    $<$<COMPILE_LANGUAGE:C,CXX>:-fno-sanitize-recover=all>)
  add_link_options($<$<LINK_LANGUAGE:C,CXX>:${READER_SANITIZER_FLAGS}>)
endif()
