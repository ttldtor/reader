# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
add_library(reader_plot_math STATIC src/plot_math.cpp)
target_compile_features(reader_plot_math PUBLIC cxx_std_23)
target_include_directories(reader_plot_math PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(reader_plot_math PUBLIC reader_plots reader_math)
if(READER_BUILD_TESTS)
  add_executable(reader_plot_math_component_tests tests/component_tests.cpp)
  target_link_libraries(reader_plot_math_component_tests PRIVATE reader_plot_math)
  if(MSVC)
    target_compile_options(reader_plot_math_component_tests PRIVATE /utf-8)
  endif()
  add_test(NAME reader.plot_math_component COMMAND reader_plot_math_component_tests)
endif()
