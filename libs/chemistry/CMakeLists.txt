# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
add_library(reader_chemistry STATIC src/chemistry.cpp)
target_compile_features(reader_chemistry PUBLIC cxx_std_23)
target_include_directories(reader_chemistry PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(reader_chemistry PUBLIC reader_math portals::drawing)

if(READER_BUILD_TESTS)
  add_executable(reader_chemistry_component_tests tests/component_tests.cpp)
  target_link_libraries(reader_chemistry_component_tests PRIVATE reader_chemistry)
  if(MSVC)
    target_compile_options(reader_chemistry_component_tests PRIVATE /utf-8)
  endif()
  add_test(NAME reader.chemistry_component COMMAND reader_chemistry_component_tests)
endif()
