# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
add_library(reader_diagrams STATIC src/diagrams.cpp src/mermaid.cpp src/tree_layout.cpp)
target_compile_features(reader_diagrams PUBLIC cxx_std_23)
target_include_directories(reader_diagrams PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(reader_diagrams PUBLIC portals::drawing)

if(READER_BUILD_TESTS)
  add_executable(reader_diagrams_component_tests tests/component_tests.cpp)
  target_link_libraries(reader_diagrams_component_tests PRIVATE reader_diagrams)
  if(MSVC)
    target_compile_options(reader_diagrams_component_tests PRIVATE /utf-8)
  endif()
  add_test(NAME reader.diagrams_component COMMAND reader_diagrams_component_tests)
endif()
