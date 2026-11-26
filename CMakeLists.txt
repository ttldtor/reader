# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

cmake_minimum_required(VERSION 3.25)
project(Reader VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(READER_BUILD_TESTS "Build Reader focused tests" ON)
option(READER_BUILD_DOCS "Build API documentation with Doxygen" OFF)
set(READER_CLI_TEST_TIMEOUT 30 CACHE STRING "CLI process-test timeout in seconds")
if(NOT READER_CLI_TEST_TIMEOUT MATCHES "^[1-9][0-9]*$")
  message(FATAL_ERROR "READER_CLI_TEST_TIMEOUT must be a positive number of seconds")
endif()
include(cmake/Dependencies.cmake)
include(cmake/Pdfium.cmake)
include(cmake/Lexilla.cmake)

function(reader_options target)
  target_compile_features(${target} PUBLIC cxx_std_23)
  target_include_directories(${target} PUBLIC "${PROJECT_SOURCE_DIR}/include")
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 $<$<COMPILE_LANGUAGE:CXX>:/permissive-> /utf-8)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endfunction()

if(READER_BUILD_TESTS)
  enable_testing()
endif()

add_library(reader_syntax STATIC
  src/syntax/lexer_document.cpp src/syntax/registry.cpp src/syntax/highlight.cpp)
reader_options(reader_syntax)
find_package(Threads REQUIRED)
target_link_libraries(reader_syntax PRIVATE reader_lexilla Threads::Threads)
if(READER_BUILD_TESTS)
  add_executable(reader_syntax_tests tests/syntax_tests.cpp)
  reader_options(reader_syntax_tests)
  target_link_libraries(reader_syntax_tests PRIVATE reader_syntax reader_lexilla)
  add_test(NAME reader.syntax COMMAND reader_syntax_tests)
  set_tests_properties(reader.syntax PROPERTIES TIMEOUT 30)
endif()


if(EXISTS "${PROJECT_SOURCE_DIR}/src/render/layout.cpp")
  add_library(reader_layout STATIC src/render/layout.cpp)
  reader_options(reader_layout)
  target_link_libraries(reader_layout PUBLIC portals::core)
  if(READER_BUILD_TESTS)
    add_executable(reader_layout_tests tests/layout_tests.cpp)
    reader_options(reader_layout_tests)
    target_link_libraries(reader_layout_tests PRIVATE reader_layout)
    add_test(NAME reader.layout COMMAND reader_layout_tests)
  endif()
endif()

add_library(reader_images STATIC src/render/image.cpp src/render/page_view.cpp)
reader_options(reader_images)
target_include_directories(reader_images PRIVATE "${stb_SOURCE_DIR}")
target_link_libraries(reader_images PUBLIC reader_layout)
if(MSVC)
  set_source_files_properties(src/render/image.cpp PROPERTIES COMPILE_OPTIONS "/wd4244;/wd4267;/wd4456;/wd4505")
endif()

option(MOBI_BUILD_TESTS "Build focused native MOBI parser tests" ${READER_BUILD_TESTS})
add_subdirectory(libs/mobi)

add_library(reader_formats STATIC
  src/formats/common.cpp src/formats/fb2.cpp src/formats/archive.cpp
  src/formats/load.cpp src/formats/mobi.cpp src/formats/xhtml.cpp src/formats/xhtml_entities.c
  src/formats/code_styles.cpp src/formats/code_regions.cpp src/formats/markup_styles.cpp src/formats/plain_text.cpp
  src/formats/markdown.cpp src/formats/local_source.cpp src/formats/standalone_markup.cpp
  src/formats/office_package.cpp src/formats/docx.cpp src/formats/odt.cpp src/formats/rtf.cpp)
reader_options(reader_formats)
target_link_libraries(reader_formats PRIVATE pugixml::pugixml lexbor_static miniz mobi::core reader_syntax reader_md4c)

add_library(reader_terminal STATIC src/ui/terminal.cpp)
if(UNIX)
  target_sources(reader_terminal PRIVATE src/ui/terminal_posix.cpp)
endif()
reader_options(reader_terminal)
target_link_libraries(reader_terminal PUBLIC portals::core)

if(READER_BUILD_TESTS)
  add_executable(reader_rtf_tests tests/rtf_tests.cpp)
  reader_options(reader_rtf_tests)
  target_link_libraries(reader_rtf_tests PRIVATE reader_formats)
  add_test(NAME reader.rtf COMMAND reader_rtf_tests)
  set_tests_properties(reader.rtf PROPERTIES TIMEOUT 30)
  add_executable(reader_odt_tests tests/odt_tests.cpp)
  reader_options(reader_odt_tests)
  target_link_libraries(reader_odt_tests PRIVATE reader_formats miniz pugixml::pugixml)
  add_test(NAME reader.odt COMMAND reader_odt_tests)
  set_tests_properties(reader.odt PROPERTIES TIMEOUT 30)
  add_executable(reader_docx_tests tests/docx_tests.cpp)
  reader_options(reader_docx_tests)
  target_link_libraries(reader_docx_tests PRIVATE reader_formats miniz pugixml::pugixml)
  add_test(NAME reader.docx COMMAND reader_docx_tests)
  set_tests_properties(reader.docx PROPERTIES TIMEOUT 30)
  add_executable(reader_office_package_tests tests/office_package_tests.cpp)
  reader_options(reader_office_package_tests)
  target_include_directories(reader_office_package_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/formats")
  target_link_libraries(reader_office_package_tests PRIVATE reader_formats miniz pugixml::pugixml lexbor_static)
  add_test(NAME reader.office_package COMMAND reader_office_package_tests)
  set_tests_properties(reader.office_package PROPERTIES TIMEOUT 30)
  add_executable(reader_local_document_tests tests/local_document_tests.cpp)
  reader_options(reader_local_document_tests)
  target_link_libraries(reader_local_document_tests PRIVATE reader_formats reader_images)
  target_compile_definitions(reader_local_document_tests PRIVATE READER_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
  add_test(NAME reader.local_documents COMMAND reader_local_document_tests)
  set_tests_properties(reader.local_documents PROPERTIES TIMEOUT 30)
  add_executable(reader_markdown_tests tests/markdown_tests.cpp)
  reader_options(reader_markdown_tests)
  target_include_directories(reader_markdown_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/formats")
  target_link_libraries(reader_markdown_tests PRIVATE reader_formats pugixml::pugixml)
  add_test(NAME reader.markdown COMMAND reader_markdown_tests)
  set_tests_properties(reader.markdown PROPERTIES TIMEOUT 30)
  add_executable(reader_text_tests tests/text_tests.cpp)
  reader_options(reader_text_tests)
  target_include_directories(reader_text_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/formats")
  target_link_libraries(reader_text_tests PRIVATE reader_formats)
  add_test(NAME reader.text COMMAND reader_text_tests)
  set_tests_properties(reader.text PROPERTIES TIMEOUT 30)
  add_executable(reader_format_tests tests/format_tests.cpp)
  reader_options(reader_format_tests)
  target_link_libraries(reader_format_tests PRIVATE reader_formats)
  target_compile_definitions(reader_format_tests PRIVATE READER_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
  add_test(NAME reader.formats COMMAND reader_format_tests "${PROJECT_SOURCE_DIR}/samples")
  add_executable(reader_terminal_tests tests/terminal_tests.cpp)
  reader_options(reader_terminal_tests)
  target_link_libraries(reader_terminal_tests PRIVATE reader_terminal)
  add_test(NAME reader.terminal COMMAND reader_terminal_tests)
endif()
add_library(reader_positions STATIC src/position.cpp src/recent.cpp)
reader_options(reader_positions)
target_link_libraries(reader_positions PUBLIC reader_layout PRIVATE pugixml::pugixml)
add_library(reader_probe STATIC src/formats/source_probe.cpp)
reader_options(reader_probe)
target_link_libraries(reader_probe PRIVATE miniz)
target_link_libraries(reader_formats PRIVATE reader_probe)
if(READER_BUILD_TESTS)
  add_executable(reader_probe_tests tests/source_probe_tests.cpp)
  reader_options(reader_probe_tests)
  target_include_directories(reader_probe_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/formats")
  target_link_libraries(reader_probe_tests PRIVATE reader_formats reader_probe miniz)
  add_test(NAME reader.source_detection COMMAND reader_probe_tests "${PROJECT_SOURCE_DIR}/samples")
  set_tests_properties(reader.source_detection PROPERTIES TIMEOUT 30)
endif()


add_library(reader_comics STATIC src/formats/comic.cpp src/formats/comic_pixels.cpp src/formats/rar_archive.cpp src/formats/seven_zip_archive.cpp)
reader_options(reader_comics)
target_link_libraries(reader_comics PRIVATE miniz reader_probe archive_static reader_images)
add_library(reader_pdf STATIC src/formats/pdf.cpp)
reader_options(reader_pdf)
target_link_libraries(reader_pdf PRIVATE reader_images reader_pdfium Threads::Threads)
add_library(reader_djvu_codec STATIC src/formats/djvu/zp.cpp src/formats/djvu/bzz.cpp
  src/formats/djvu/jb2.cpp src/formats/djvu/iw44.cpp)
reader_options(reader_djvu_codec)
add_library(reader_djvu STATIC src/formats/djvu.cpp)
reader_options(reader_djvu)
target_link_libraries(reader_djvu PRIVATE reader_djvu_codec reader_images)
function(reader_djvu_notices target)
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${target}>/licenses"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PROJECT_SOURCE_DIR}/licenses/djvu-rs-LICENSE.txt"
      "$<TARGET_FILE_DIR:${target}>/licenses/djvu-rs-LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PROJECT_SOURCE_DIR}/src/formats/djvu/NOTICE.md"
      "$<TARGET_FILE_DIR:${target}>/licenses/djvu-NOTICE.md"
    VERBATIM)
endfunction()

if(READER_BUILD_TESTS)
  foreach(codec IN ITEMS zp iw44)
    add_executable(reader_djvu_${codec}_tests tests/djvu_${codec}_tests.cpp)
    reader_options(reader_djvu_${codec}_tests)
    target_include_directories(reader_djvu_${codec}_tests PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/src/formats/djvu")
    target_link_libraries(reader_djvu_${codec}_tests PRIVATE reader_djvu_codec)
    reader_djvu_notices(reader_djvu_${codec}_tests)
    add_test(NAME reader.djvu_${codec} COMMAND reader_djvu_${codec}_tests)
    set_tests_properties(reader.djvu_${codec} PROPERTIES TIMEOUT 60)
  endforeach()
  add_executable(reader_djvu_tests tests/djvu_tests.cpp)
  reader_options(reader_djvu_tests)
  target_link_libraries(reader_djvu_tests PRIVATE reader_djvu reader_images Threads::Threads)
  reader_djvu_notices(reader_djvu_tests)
  add_test(NAME reader.djvu COMMAND reader_djvu_tests "${PROJECT_SOURCE_DIR}/samples")
  set_tests_properties(reader.djvu PROPERTIES TIMEOUT 60)
  add_executable(reader_djvu_jb2_tests tests/djvu_jb2_tests.cpp)
  reader_options(reader_djvu_jb2_tests)
  target_include_directories(reader_djvu_jb2_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/formats/djvu")
  reader_djvu_notices(reader_djvu_jb2_tests)
  add_test(NAME reader.djvu_jb2_protocol COMMAND reader_djvu_jb2_tests)
  set_tests_properties(reader.djvu_jb2_protocol PROPERTIES TIMEOUT 60)
endif()
add_library(reader_paged_books STATIC src/formats/paged_book.cpp)
reader_options(reader_paged_books)
target_link_libraries(reader_paged_books PRIVATE reader_comics reader_pdf reader_djvu reader_probe)
if(READER_BUILD_TESTS)
  add_executable(reader_pdf_tests tests/pdf_tests.cpp)
  reader_options(reader_pdf_tests)
  target_link_libraries(reader_pdf_tests PRIVATE reader_pdf reader_images)
  reader_pdfium_runtime(reader_pdf_tests)
  add_test(NAME reader.pdf COMMAND reader_pdf_tests)
  set_tests_properties(reader.pdf PROPERTIES TIMEOUT 60)
endif()
add_library(reader_pages STATIC src/render/page_model.cpp)
reader_options(reader_pages)
target_link_libraries(reader_pages PUBLIC reader_comics reader_images portals::core)
if(READER_BUILD_TESTS)
  add_executable(reader_seven_zip_tests tests/seven_zip_tests.cpp)
  reader_options(reader_seven_zip_tests)
  target_include_directories(reader_seven_zip_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/formats")
  target_link_libraries(reader_seven_zip_tests PRIVATE reader_comics miniz archive_static)
  add_test(NAME reader.seven_zip COMMAND reader_seven_zip_tests)
  set_tests_properties(reader.seven_zip PROPERTIES TIMEOUT 30)
  add_executable(reader_comic_tests tests/comic_tests.cpp)
  reader_options(reader_comic_tests)
  target_link_libraries(reader_comic_tests PRIVATE reader_comics miniz)
  add_test(NAME reader.comics COMMAND reader_comic_tests)
  add_executable(reader_page_model_tests tests/page_model_tests.cpp)
  reader_options(reader_page_model_tests)
  target_link_libraries(reader_page_model_tests PRIVATE reader_pages)
  add_test(NAME reader.page_model COMMAND reader_page_model_tests)
  set_tests_properties(reader.page_model PROPERTIES TIMEOUT 30)
  add_executable(reader_page_view_tests tests/page_view_tests.cpp)
  reader_options(reader_page_view_tests)
  target_link_libraries(reader_page_view_tests PRIVATE reader_images)
  add_test(NAME reader.page_view COMMAND reader_page_view_tests)
endif()
add_library(reader_search STATIC src/ui/search_source.cpp)
reader_options(reader_search)
target_include_directories(reader_search PUBLIC "${PROJECT_SOURCE_DIR}/src/ui")
target_link_libraries(reader_search PUBLIC reader_layout portals::core)
if(READER_BUILD_TESTS)
  add_executable(reader_search_source_tests tests/search_source_tests.cpp)
  reader_options(reader_search_source_tests)
  target_link_libraries(reader_search_source_tests PRIVATE reader_search Threads::Threads)
  add_test(NAME reader.search_source COMMAND reader_search_source_tests)
  set_tests_properties(reader.search_source PROPERTIES TIMEOUT 30)
endif()

add_library(reader_app STATIC src/ui/app.cpp)
reader_options(reader_app)
target_link_libraries(reader_app PUBLIC reader_paged_books reader_search reader_formats reader_images reader_positions reader_terminal reader_pages reader_syntax portals::core)
add_executable(reader src/main.cpp)
reader_options(reader)
target_link_libraries(reader PRIVATE reader_app)
reader_pdfium_runtime(reader)
reader_djvu_notices(reader)
if(READER_BUILD_TESTS)
  add_executable(reader_recent_tests tests/recent_tests.cpp)
  reader_options(reader_recent_tests)
  target_link_libraries(reader_recent_tests PRIVATE reader_positions)
  add_test(NAME reader.recent COMMAND reader_recent_tests)
  set_tests_properties(reader.recent PROPERTIES TIMEOUT 30)
  add_executable(reader_position_tests tests/position_tests.cpp)
  reader_options(reader_position_tests)
  target_link_libraries(reader_position_tests PRIVATE reader_positions pugixml::pugixml)
  add_test(NAME reader.positions COMMAND reader_position_tests)
endif()

if(READER_BUILD_TESTS)
  add_executable(reader_image_tests tests/image_tests.cpp)
  reader_options(reader_image_tests)
  target_link_libraries(reader_image_tests PRIVATE reader_images)
  add_test(NAME reader.images COMMAND reader_image_tests)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(NAME reader.cli COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/cli_tests.py"
      "$<TARGET_FILE:reader>" "${PROJECT_SOURCE_DIR}/samples")
    set_tests_properties(reader.cli PROPERTIES TIMEOUT ${READER_CLI_TEST_TIMEOUT})
    add_test(NAME reader.search_smoke_help COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tests/search_smoke.py" --help)
    set_tests_properties(reader.search_smoke_help PROPERTIES TIMEOUT 10)
    add_test(NAME reader.text_smoke_help COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tests/text_smoke.py" --help)
    set_tests_properties(reader.text_smoke_help PROPERTIES TIMEOUT 10)
    add_test(NAME reader.navigation_smoke_help COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/navigation_smoke.py" --help)
    add_test(NAME reader.ui_smoke_help COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tests/reader_ui_smoke.py" --help)
    set_tests_properties(reader.ui_smoke_help PROPERTIES TIMEOUT 10)
    add_test(NAME reader.pdf_smoke_help COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tests/pdf_smoke.py" --help)
    set_tests_properties(reader.pdf_smoke_help PROPERTIES TIMEOUT 10)
    add_test(NAME reader.djvu_smoke_help COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tests/djvu_smoke.py" --help)
    set_tests_properties(reader.djvu_smoke_help PROPERTIES TIMEOUT 10)
  endif()
endif()
if(READER_BUILD_DOCS)
  find_package(Doxygen REQUIRED)
  file(MAKE_DIRECTORY "${PROJECT_BINARY_DIR}/docs")
  configure_file(docs/Doxyfile.in "${PROJECT_BINARY_DIR}/Doxyfile" @ONLY)
  add_custom_target(reader_docs COMMAND "${DOXYGEN_EXECUTABLE}" "${PROJECT_BINARY_DIR}/Doxyfile"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${PROJECT_BINARY_DIR}/docs/html/licenses"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${PROJECT_SOURCE_DIR}/LICENSE.txt"
      "${PROJECT_BINARY_DIR}/docs/html/licenses/Reader-LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${PROJECT_SOURCE_DIR}/LICENSE.txt"
      "${PROJECT_BINARY_DIR}/docs/html/LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${PROJECT_SOURCE_DIR}/libs/mobi/licenses/foliate-js-LICENSE.txt"
      "${PROJECT_BINARY_DIR}/docs/html/licenses/foliate-js-LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${PROJECT_SOURCE_DIR}/licenses/libarchive-COPYING.txt"
      "${PROJECT_SOURCE_DIR}/licenses/libarchive-NOTICES.txt"
      "${PROJECT_SOURCE_DIR}/licenses/liblzma-COPYING.txt"
      "${PROJECT_SOURCE_DIR}/licenses/liblzma-COPYING.0BSD.txt"
      "${PROJECT_SOURCE_DIR}/licenses/md4c-LICENSE.md"
      "${PROJECT_SOURCE_DIR}/licenses/lexilla-LICENSE.txt"
      "${PROJECT_SOURCE_DIR}/licenses/scintilla-LICENSE.txt"
      "${PROJECT_SOURCE_DIR}/licenses/scite-LICENSE.txt"
      "${PROJECT_SOURCE_DIR}/licenses/djvu-rs-LICENSE.txt"
      "${PROJECT_BINARY_DIR}/docs/html/licenses"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${PROJECT_SOURCE_DIR}/src/formats/djvu/NOTICE.md"
      "${PROJECT_BINARY_DIR}/docs/html/licenses/djvu-NOTICE.md"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${PROJECT_BINARY_DIR}/docs/html/patches"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${PROJECT_SOURCE_DIR}/patches/lexilla-dmis-in-place.patch"
      "${PROJECT_BINARY_DIR}/docs/html/patches"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" VERBATIM)
endif()
