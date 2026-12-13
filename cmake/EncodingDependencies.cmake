# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

# Only the Apache-2.0 detector library is selected. Upstream's CMake downloads
# Google Test and rewrites global CRT flags, so no upstream build script runs.
FetchContent_Declare(reader_ced_source
  URL https://codeload.github.com/google/compact_enc_det/tar.gz/d127078cedef9c6642cbe592dacdd2292b50bb19
  URL_HASH SHA256=64ac9ec452931253e687939198fbd7236d764f3670bfcb61b3b7f6c40d5332e0
  SOURCE_SUBDIR reader-no-cmake-subdirectory)
FetchContent_MakeAvailable(reader_ced_source)

include("${CMAKE_CURRENT_LIST_DIR}/EncodingDetectorSource.cmake")
reader_prepare_ced_source("${reader_ced_source_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/reader-ced" reader_ced_translation_unit)
add_library(reader_ced STATIC
  "${reader_ced_translation_unit}"
  "${reader_ced_source_SOURCE_DIR}/compact_enc_det/compact_enc_det_hint_code.cc"
  "${reader_ced_source_SOURCE_DIR}/util/encodings/encodings.cc"
  "${reader_ced_source_SOURCE_DIR}/util/languages/languages.cc")
target_include_directories(reader_ced SYSTEM PUBLIC "${reader_ced_source_SOURCE_DIR}")
target_compile_features(reader_ced PRIVATE cxx_std_11)
target_compile_options(reader_ced PRIVATE
  "$<$<CXX_COMPILER_ID:GNU>:-Wno-narrowing>"
  "$<$<CXX_COMPILER_ID:Clang>:-Wno-c++11-narrowing>")
