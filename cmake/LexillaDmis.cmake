# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

# The pinned DMIS lexer uppercases its buffer in place, then uses overlapping
# strncpy. Build a guarded source copy without mutating FetchContent/override data.
file(READ "${lexilla_SOURCE_DIR}/lexers/LexDMIS.cxx" READER_DMIS_SOURCE)
set(READER_DMIS_OLD [=[
					// The following strncpy is copying from a string back onto itself which is weird and causes warnings
					// but is harmless so turn off the warning
#if defined(__GNUC__) && !defined(__clang__)
// Disable warning for strncpy
#pragma GCC diagnostic ignored "-Wrestrict"
#endif
					strncpy(tmpStr, this->UpperCase(tmpStr), (MAX_STR_LEN-1));
]=])
# Bracket arguments discard only the first newline; keep the matching fragment exact.
string(REGEX REPLACE "\n$" "" READER_DMIS_OLD "${READER_DMIS_OLD}")
string(FIND "${READER_DMIS_SOURCE}" "${READER_DMIS_OLD}" READER_DMIS_MATCH)
if(READER_DMIS_MATCH LESS 0)
  message(FATAL_ERROR "Pinned Lexilla DMIS source changed; review patches/lexilla-dmis-in-place.patch")
endif()
set(READER_DMIS_NEW [=[
					// UpperCase updates tmpStr in place; do not copy overlapping ranges.
					this->UpperCase(tmpStr);
]=])
string(REGEX REPLACE "\n$" "" READER_DMIS_NEW "${READER_DMIS_NEW}")
string(REPLACE "${READER_DMIS_OLD}" "${READER_DMIS_NEW}" READER_DMIS_PATCHED "${READER_DMIS_SOURCE}")
set(READER_DMIS_GENERATED "${CMAKE_CURRENT_BINARY_DIR}/reader-lexilla/LexDMIS.cxx")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/reader-lexilla")
if(EXISTS "${READER_DMIS_GENERATED}")
  file(READ "${READER_DMIS_GENERATED}" READER_DMIS_EXISTING)
endif()
if(NOT READER_DMIS_EXISTING STREQUAL READER_DMIS_PATCHED)
  file(WRITE "${READER_DMIS_GENERATED}" "${READER_DMIS_PATCHED}")
endif()
