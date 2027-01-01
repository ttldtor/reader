# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

# Pinned native release with JavaScript/XFA disabled. Never discover a system copy.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
  message(FATAL_ERROR "The pinned PDFium package currently supports Windows/Linux x64 only")
endif()
if(WIN32)
  set(_reader_pdfium_archive "pdfium-win-x64.tgz")
  set(_reader_pdfium_sha256 "10b05c6add7e0cdc5d675321b794215356c3ec48bff410c673d62a83538b798b")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(_reader_pdfium_archive "pdfium-linux-x64.tgz")
  set(_reader_pdfium_sha256 "ad5d71bf468039425f6022ddcb1e4e30059dba4f5b72c65a22cd1f9b4d9aff44")
else()
  message(FATAL_ERROR "The pinned PDFium package currently supports Windows/Linux x64 only")
endif()
FetchContent_Declare(reader_pdfium
  URL "https://github.com/bblanchon/pdfium-binaries/releases/download/chromium%2F8244/${_reader_pdfium_archive}"
  URL_HASH "SHA256=${_reader_pdfium_sha256}"
  SOURCE_SUBDIR reader-no-cmake-subdirectory)
FetchContent_MakeAvailable(reader_pdfium)

add_library(reader_pdfium SHARED IMPORTED GLOBAL)
set_target_properties(reader_pdfium PROPERTIES
  INTERFACE_INCLUDE_DIRECTORIES "${reader_pdfium_SOURCE_DIR}/include")
if(WIN32)
  set_target_properties(reader_pdfium PROPERTIES
    IMPORTED_LOCATION "${reader_pdfium_SOURCE_DIR}/bin/pdfium.dll"
    IMPORTED_IMPLIB "${reader_pdfium_SOURCE_DIR}/lib/pdfium.dll.lib")
else()
  set_target_properties(reader_pdfium PROPERTIES
    IMPORTED_LOCATION "${reader_pdfium_SOURCE_DIR}/lib/libpdfium.so")
endif()

# Reader and its tests share the same per-configuration runtime directory.
# Stage once so parallel link steps cannot overwrite each other's notices.
add_custom_target(reader_stage_pdfium
  COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:reader>"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:reader_pdfium>" "$<TARGET_FILE_DIR:reader>"
  COMMAND "${CMAKE_COMMAND}" -E copy_directory
    "${PROJECT_SOURCE_DIR}/licenses/pdfium-8244" "$<TARGET_FILE_DIR:reader>/licenses/pdfium-8244"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md" "$<TARGET_FILE_DIR:reader>/THIRD_PARTY_NOTICES.md"
  VERBATIM)

function(reader_pdfium_runtime target)
  add_dependencies(${target} reader_stage_pdfium)
  if(NOT WIN32)
    set_target_properties(${target} PROPERTIES BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "$ORIGIN")
  endif()
endfunction()
