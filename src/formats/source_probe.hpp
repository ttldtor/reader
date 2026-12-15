// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <cstddef>
#include <filesystem>

namespace reader::formats {
/** @brief Strong file signatures and recognized ZIP package roles. */
enum class SourceFormat {
  UNKNOWN,
  ZIP_COMIC,
  ZIP_PACKAGE,
  RAR_COMIC,
  FB2_ZIP,
  EPUB,
  DOCX,
  ODT,
  FB2,
  RTF,
  MOBI,
  HTML,
  XHTML,
  SEVEN_ZIP_COMIC,
  PDF,
  DJVU,
  COMPOUND_FILE,
  CHM
};

inline constexpr std::size_t PROBE_MAX_HEADER_BYTES = 64 * 1024;
inline constexpr std::size_t PROBE_MAX_ENTRIES = 100000;
inline constexpr std::size_t PROBE_MAX_INDEX_BYTES = 64 * 1024 * 1024;

/** @brief Recognize signatures and ZIP package markers without extracting pages.
 * @param path Existing regular source file; only bounded header/metadata reads are performed.
 * @param maxEntries Maximum ZIP directory entries inspected, including non-page members.
 * @param maxIndexBytes Logical simultaneous ZIP metadata/marker allocation budget, not process RSS.
 * @param maxMarkerBytes Maximum inflated format-marker bytes, independent of directory metadata.
 * @param maxHeaderBytes Positive signature-prefix read cap; clamped to PROBE_MAX_HEADER_BYTES.
 * @return Recognized role; UNKNOWN leaves ambiguous text formats to the extension hint.
 * Throws ReaderError for I/O, limits, encrypted or corrupt package markers; allocation
 * failure remains std::bad_alloc. The returned value owns no views into parser storage.
 */
SourceFormat detectSource(const std::filesystem::path &path, std::size_t maxEntries = PROBE_MAX_ENTRIES,
                          std::size_t maxIndexBytes = PROBE_MAX_INDEX_BYTES,
                          std::size_t maxMarkerBytes = PROBE_MAX_INDEX_BYTES,
                          std::size_t maxHeaderBytes = PROBE_MAX_HEADER_BYTES);
} // namespace reader::formats
