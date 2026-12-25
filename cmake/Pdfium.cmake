# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

# Pinned native release with JavaScript/XFA disabled. Never discover a system copy.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "The pinned PDFium package requires a 64-bit target")
endif()
if(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
  set(_reader_pdfium_archive "pdfium-win-x64.tgz")
  set(_reader_pdfium_sha256 "836a77c9053f624839c66010cddea7b675628a36b8831d2330178bb169d241b6")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
  set(_reader_pdfium_archive "pdfium-linux-x64.tgz")
  set(_reader_pdfium_sha256 "b4766a6bf2856efbcc6c3cc7d6ae9022bdc6bb36ddc1acdd92d1f1873f773f4b")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
  if(CMAKE_OSX_ARCHITECTURES AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
    message(FATAL_ERROR "The pinned macOS PDFium package requires the arm64 architecture only")
  endif()
  set(_reader_pdfium_archive "pdfium-mac-arm64.tgz")
  set(_reader_pdfium_sha256 "44b7c6f55dd33454d0909728bd0adf6c86a8e141b36f07a6b6f50e228e1dfb46")
else()
  message(FATAL_ERROR "The pinned PDFium package supports Windows/Linux x64 and macOS ARM64 only")
endif()
FetchContent_Declare(reader_pdfium
  URL "https://github.com/bblanchon/pdfium-binaries/releases/download/chromium%2F8179/${_reader_pdfium_archive}"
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
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set_target_properties(reader_pdfium PROPERTIES
    IMPORTED_LOCATION "${reader_pdfium_SOURCE_DIR}/lib/libpdfium.dylib")
else()
  set_target_properties(reader_pdfium PROPERTIES
    IMPORTED_LOCATION "${reader_pdfium_SOURCE_DIR}/lib/libpdfium.so")
endif()

# Each runnable consumer carries its exact runtime beside it, including tests.
function(reader_pdfium_runtime target)
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:reader_pdfium>" "$<TARGET_FILE_DIR:${target}>"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
      "${PROJECT_SOURCE_DIR}/licenses/pdfium-8179" "$<TARGET_FILE_DIR:${target}>/licenses/pdfium-8179"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md" "$<TARGET_FILE_DIR:${target}>/THIRD_PARTY_NOTICES.md"
    VERBATIM)
  if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set_target_properties(${target} PROPERTIES BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "@loader_path")
  elseif(NOT WIN32)
    set_target_properties(${target} PROPERTIES BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "$ORIGIN")
  endif()
endfunction()
