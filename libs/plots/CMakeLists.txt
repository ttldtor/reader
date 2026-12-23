# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
add_library(reader_plots STATIC src/plots.cpp)
target_compile_features(reader_plots PUBLIC cxx_std_23)
target_include_directories(reader_plots PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(reader_plots PUBLIC portals::drawing reader_expression)
if(READER_BUILD_TESTS)
  add_executable(reader_plots_component_tests tests/component_tests.cpp)
  target_link_libraries(reader_plots_component_tests PRIVATE reader_plots)
  if(MSVC)
    target_compile_options(reader_plots_component_tests PRIVATE /utf-8)
  endif()
  add_test(NAME reader.plots_component COMMAND reader_plots_component_tests)
endif()
