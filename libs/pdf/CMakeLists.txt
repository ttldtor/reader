# Copyright (c) 2027 ttldtor.
# SPDX-License-Identifier: BSL-1.0
cmake_minimum_required(VERSION 3.25)
project(ReaderPdfCore VERSION 0.3.0 LANGUAGES CXX)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

add_library(reader_pdf_core STATIC
  src/pdf.cpp src/index.cpp src/content.cpp src/render.cpp
  src/paths.cpp src/fonts.cpp src/text.cpp src/face.cpp src/jbig2.cpp src/type1.cpp)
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
  foreach(suite IN ITEMS core path font text face content indexed fax jbig2 type1)
    set(test_target reader_pdf_${suite}_tests)
    add_executable(${test_target} tests/${suite}_tests.cpp)
    target_link_libraries(${test_target} PRIVATE reader_pdf::core)
    target_include_directories(${test_target} PRIVATE src)
    if(MSVC)
      target_compile_options(${test_target} PRIVATE /utf-8)
    endif()
    add_test(NAME reader.pdf_${suite} COMMAND ${test_target})
    set_tests_properties(reader.pdf_${suite} PROPERTIES TIMEOUT 30)
  endforeach()
  find_package(Threads REQUIRED)
  target_link_libraries(reader_pdf_indexed_tests PRIVATE Threads::Threads)
  add_custom_target(reader_pdf_all_tests DEPENDS reader_pdf_core_tests reader_pdf_path_tests reader_pdf_indexed_tests
    reader_pdf_font_tests reader_pdf_text_tests reader_pdf_face_tests reader_pdf_content_tests reader_pdf_fax_tests reader_pdf_jbig2_tests reader_pdf_type1_tests)
endif()
install(TARGETS reader_pdf_core EXPORT ReaderPdfCoreTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES NOTICE.md DESTINATION ${CMAKE_INSTALL_DATADIR}/ReaderPdfCore)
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
