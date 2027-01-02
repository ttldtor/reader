# Copyright (c) 2027 ttldtor.
# SPDX-License-Identifier: BSL-1.0
cmake_minimum_required(VERSION 3.25)
project(ReaderPdfCore VERSION 0.1.0 LANGUAGES CXX)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

add_library(reader_pdf_core STATIC src/pdf.cpp)
add_library(reader_pdf::core ALIAS reader_pdf_core)
set_target_properties(reader_pdf_core PROPERTIES EXPORT_NAME core)
target_compile_features(reader_pdf_core PUBLIC cxx_std_23)
target_include_directories(reader_pdf_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
if(MSVC)
  target_compile_options(reader_pdf_core PRIVATE /W4 /permissive- /utf-8)
else()
  target_compile_options(reader_pdf_core PRIVATE -Wall -Wextra -Wpedantic)
endif()
option(READER_PDF_BUILD_TESTS "Build standalone PDF core tests" ${PROJECT_IS_TOP_LEVEL})
if(READER_PDF_BUILD_TESTS)
  enable_testing()
  add_executable(reader_pdf_core_tests tests/core_tests.cpp)
  target_link_libraries(reader_pdf_core_tests PRIVATE reader_pdf::core)
  if(MSVC)
    target_compile_options(reader_pdf_core_tests PRIVATE /utf-8)
  endif()
  add_test(NAME reader.pdf_core COMMAND reader_pdf_core_tests)
  set_tests_properties(reader.pdf_core PROPERTIES TIMEOUT 30)
endif()
install(TARGETS reader_pdf_core EXPORT ReaderPdfCoreTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT ReaderPdfCoreTargets NAMESPACE reader_pdf:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ReaderPdfCore)
configure_package_config_file(cmake/ReaderPdfCoreConfig.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/ReaderPdfCoreConfig.cmake"
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ReaderPdfCore)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/ReaderPdfCoreConfigVersion.cmake"
  VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/ReaderPdfCoreConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/ReaderPdfCoreConfigVersion.cmake"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ReaderPdfCore)

option(READER_PDF_BUILD_DOCS "Build standalone PDF core API documentation" OFF)
if(READER_PDF_BUILD_DOCS)
  find_package(Doxygen REQUIRED)
  configure_file(Doxyfile.in "${CMAKE_CURRENT_BINARY_DIR}/Doxyfile" @ONLY)
  add_custom_target(reader_pdf_core_docs
    COMMAND "${DOXYGEN_EXECUTABLE}" "${CMAKE_CURRENT_BINARY_DIR}/Doxyfile"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM)
endif()
