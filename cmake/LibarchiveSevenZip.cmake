# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

# Apply the retained budget patch only to a generated copy of the pinned source.
# Allocation hooks cover the 7zip translation unit and its liblzma decoder;
# the upstream checkout and all other libarchive readers remain unchanged.
set(_reader_seven_source "${libarchive_SOURCE_DIR}/libarchive/archive_read_support_format_7zip.c")
file(READ "${_reader_seven_source}" _reader_seven_code)
function(_reader_seven_replace old_text new_text)
  string(FIND "${_reader_seven_code}" "${old_text}" first_position)
  if(first_position EQUAL -1)
    message(FATAL_ERROR "Pinned libarchive 7zip budget patch anchor is absent")
  endif()
  string(LENGTH "${old_text}" anchor_length)
  math(EXPR tail_position "${first_position} + ${anchor_length}")
  string(SUBSTRING "${_reader_seven_code}" ${tail_position} -1 remaining)
  string(FIND "${remaining}" "${old_text}" duplicate_position)
  if(NOT duplicate_position EQUAL -1)
    message(FATAL_ERROR "Pinned libarchive 7zip budget patch anchor is ambiguous")
  endif()
  string(REPLACE "${old_text}" "${new_text}" code "${_reader_seven_code}")
  set(_reader_seven_code "${code}" PARENT_SCOPE)
endfunction()

_reader_seven_replace([==[#define _7ZIP_SIGNATURE]==] [==[#include "seven_zip_budget.h"

#define malloc readerSevenZipAllocate
#define calloc readerSevenZipCalloc
#define realloc readerSevenZipReallocate
#define free readerSevenZipFree

#ifdef HAVE_LZMA_H
static void *reader_lzma_allocate(void *opaque, size_t count, size_t bytes)
{
    (void)opaque;
    return readerSevenZipCalloc(count, bytes);
}

static void reader_lzma_free(void *opaque, void *memory)
{
    (void)opaque;
    readerSevenZipFree(memory);
}

static const lzma_allocator reader_lzma_allocator = {
    reader_lzma_allocate, reader_lzma_free, NULL
};
#endif

#define _7ZIP_SIGNATURE]==])

_reader_seven_replace([==[	zip->codec = coder1->codec;
	zip->codec2 = -1;]==] [==[	/* Reader admits only codecs whose allocation paths are budgeted here. */
	if (coder1->codec != _7Z_COPY && coder1->codec != _7Z_LZMA &&
	    coder1->codec != _7Z_LZMA2) {
		archive_set_error(&a->archive, ARCHIVE_ERRNO_MISC,
		    "Unsupported 7z comic codec");
		return (ARCHIVE_FAILED);
	}

	zip->codec = coder1->codec;
	zip->codec2 = -1;]==])

_reader_seven_replace([==[lzma_properties_decode(&filters[fi], NULL,]==] [==[lzma_properties_decode(&filters[fi], &reader_lzma_allocator,]==])

_reader_seven_replace([==[		r = lzma_raw_decoder(&(zip->lzstream), filters);]==] [==[		zip->lzstream.allocator = &reader_lzma_allocator;
		r = lzma_raw_decoder(&(zip->lzstream), filters);]==])

_reader_seven_replace([==[extract_pack_stream(struct archive_read *a, size_t minimum)
{
	struct _7zip *zip = a->format->data;
	ssize_t bytes_avail;
	int r;]==] [==[extract_pack_stream(struct archive_read *a, size_t minimum)
{
	struct _7zip *zip = a->format->data;
	ssize_t bytes_avail;
	int r;

	if (!readerSevenZipUseWork(1)) {
		archive_set_error(&a->archive, ARCHIVE_ERRNO_MISC,
		    "7z comic work limit or cancellation");
		return (ARCHIVE_FATAL);
	}]==])

_reader_seven_replace([==[		zip->folder_outbytes_remaining -= bytes_avail;
		zip->uncompressed_buffer_bytes_remaining = bytes_avail;]==] [==[		if (!readerSevenZipUseWork((uint64_t)bytes_avail)) {
			archive_set_error(&a->archive, ARCHIVE_ERRNO_MISC,
			    "7z comic work limit or cancellation");
			return (ARCHIVE_FATAL);
		}
		zip->folder_outbytes_remaining -= bytes_avail;
		zip->uncompressed_buffer_bytes_remaining = bytes_avail;]==])

_reader_seven_replace([==[		/* Drive decompression. */
		r = decompress(a, zip, buff_out, &bytes_out,
			buff_in, &bytes_in);]==] [==[		/* Reserve the complete output chunk before codec entry. */
		if (!readerSevenZipCheckWork(bytes_out)) {
			archive_set_error(&a->archive, ARCHIVE_ERRNO_MISC,
			    "7z comic work limit or cancellation");
			return (ARCHIVE_FATAL);
		}
		r = decompress(a, zip, buff_out, &bytes_out,
			buff_in, &bytes_in);
		if (!readerSevenZipUseWork(bytes_out)) {
			archive_set_error(&a->archive, ARCHIVE_ERRNO_MISC,
			    "7z comic work limit or cancellation");
			return (ARCHIVE_FATAL);
		}]==])

set(_reader_seven_generated "${CMAKE_CURRENT_BINARY_DIR}/reader-generated/archive_read_support_format_7zip.c")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/reader-generated")
file(WRITE "${_reader_seven_generated}" "${_reader_seven_code}")
get_target_property(_reader_archive_sources archive_static SOURCES)
set(_reader_seven_found FALSE)
foreach(_reader_source IN LISTS _reader_archive_sources)
  if(_reader_source MATCHES "(^|/)archive_read_support_format_7zip\\.c$")
    list(REMOVE_ITEM _reader_archive_sources "${_reader_source}")
    set(_reader_seven_found TRUE)
  endif()
endforeach()
if(NOT _reader_seven_found)
  message(FATAL_ERROR "Pinned libarchive 7zip source was not found in archive_static")
endif()
set_property(TARGET archive_static PROPERTY SOURCES "${_reader_archive_sources}")
target_sources(archive_static PRIVATE "${_reader_seven_generated}"
  "${PROJECT_SOURCE_DIR}/src/formats/seven_zip_budget.cpp")
target_include_directories(archive_static PRIVATE
  "${PROJECT_SOURCE_DIR}/src/formats" "${PROJECT_SOURCE_DIR}/include"
  "${libarchive_SOURCE_DIR}/libarchive")
target_compile_features(archive_static PRIVATE cxx_std_23)
