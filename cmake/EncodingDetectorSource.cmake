# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

# CED's web-oriented no-hint policy also applies an implicit Latin-1 default
# to QUERY_CORPUS. Plain text has no such default. Keep the statistical margin
# and all explicit hints intact, changing only this corpus-specific policy.
function(reader_prepare_ced_source source_root binary_root output_variable)
  set(original "${source_root}/compact_enc_det/compact_enc_det.cc")
  file(READ "${original}" content)
  string(REPLACE "\r\n" "\n" content "${content}")
  set(before "if (one_hint == UNKNOWN_ENCODING) {\n    // [~14% of the web] No hints, and top == 7bit, Latin1, or CP1252\n    if (!CompatibleEnc(ISO_8859_1, top_enc)) {")
  set(after "if (one_hint == UNKNOWN_ENCODING) {\n    // Reader modification: vanilla text has no implicit HTML Latin-1 default.\n    if (corpus_type != CompactEncDet::QUERY_CORPUS &&\n        !CompatibleEnc(ISO_8859_1, top_enc)) {")
  string(FIND "${content}" "${before}" position)
  if(position EQUAL -1)
    message(FATAL_ERROR "Pinned CED no-hint policy changed; review the plaintext integration")
  endif()
  string(REPLACE "${before}" "${after}" patched "${content}")
  file(MAKE_DIRECTORY "${binary_root}")
  set(generated "${binary_root}/reader_compact_enc_det.cc")
  # Avoid invalidating an unchanged translation unit on every configuration.
  set(existing "")
  if(EXISTS "${generated}")
    file(READ "${generated}" existing)
  endif()
  if(NOT existing STREQUAL patched)
    file(WRITE "${generated}" "${patched}")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
  set(${output_variable} "${generated}" PARENT_SCOPE)
endfunction()
