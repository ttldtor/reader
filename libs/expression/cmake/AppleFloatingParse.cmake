# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
# Apple libc++ floating from_chars symbols require macOS 26. This private
# header-only backend keeps the standalone component usable on earlier targets.
include(FetchContent)
FetchContent_Declare(reader_expression_fast_float
  URL https://github.com/fastfloat/fast_float/archive/59cafef0c72a1d341484d89675eb97ef39efb370.tar.gz
  URL_HASH SHA256=29478fa10fcfadbba4e5a649d977287ff6a1a0f1f048fb8205c648df3fc93164
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR _reader_expression_no_build
)
FetchContent_MakeAvailable(reader_expression_fast_float)

# Verify used files for both normal downloads and an explicitly reused source
# directory; the override must not silently substitute another parser revision.
file(READ "${CMAKE_CURRENT_LIST_DIR}/fast_float-manifest.json" manifest)
string(JSON count LENGTH "${manifest}" files)
math(EXPR last "${count} - 1")
foreach(index RANGE 0 ${last})
  string(JSON name GET "${manifest}" files ${index} name)
  string(JSON expected GET "${manifest}" files ${index} sha256)
  string(JSON expected_size GET "${manifest}" files ${index} bytes)
  set(path "${reader_expression_fast_float_SOURCE_DIR}/${name}")
  file(SHA256 "${path}" actual)
  file(SIZE "${path}" actual_size)
  if(NOT actual STREQUAL expected OR NOT actual_size EQUAL expected_size)
    message(FATAL_ERROR "Pinned expression floating parser changed: ${name}")
  endif()
endforeach()

target_include_directories(reader_expression PRIVATE "${reader_expression_fast_float_SOURCE_DIR}/include")
target_compile_definitions(reader_expression PRIVATE READER_EXPRESSION_APPLE_FLOAT_PARSE=1)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/licenses")
configure_file("${reader_expression_fast_float_SOURCE_DIR}/LICENSE-MIT"
  "${CMAKE_CURRENT_BINARY_DIR}/licenses/fast_float-LICENSE-MIT.txt" COPYONLY)
configure_file("${CMAKE_CURRENT_LIST_DIR}/fast_float-manifest.json"
  "${CMAKE_CURRENT_BINARY_DIR}/licenses/fast_float-manifest.json" COPYONLY)
if(FETCHCONTENT_SOURCE_DIR_READER_EXPRESSION_FAST_FLOAT)
  set(reader_expression_fast_float_origin "verified-source-override")
else()
  set(reader_expression_fast_float_origin "sha256-pinned-archive")
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/licenses/fast_float-provenance.json"
  "{\n  \"dependency\": \"fast_float\",\n  \"version\": \"9.0.2\",\n  \"commit\": \"59cafef0c72a1d341484d89675eb97ef39efb370\",\n  \"source\": \"${reader_expression_fast_float_origin}\",\n  \"verified_files\": 10,\n  \"declared_archive_sha256\": \"29478fa10fcfadbba4e5a649d977287ff6a1a0f1f048fb8205c648df3fc93164\"\n}\n")
