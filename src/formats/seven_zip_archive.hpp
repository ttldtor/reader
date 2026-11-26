// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "reader/comic.hpp"

namespace reader::formats {
/** @brief Owning file-header metadata; page payload is never retained by the index. */
struct SevenZipMember {
  std::string name;      ///< UTF-8 archive name, validated and normalized by ComicSource.
  std::uint64_t bytes{}; ///< Declared uncompressed encoded-member size.
  bool directory{};      ///< Directories retain their archive ordinal but cannot be pages.
};

/** @brief Owning archive-order member index, independent of decoder views. */
struct SevenZipIndex {
  std::vector<SevenZipMember> members;
  std::size_t metadataBytes{}; ///< Logical retained/temporary index admission, not total process RSS.
};

/** @brief Inspect a 7z header without retaining or decoding image payloads.
 * @param path Ordinary source file, borrowed only for this call; caller checks its source stamp.
 * @param limits Positive file, metadata, entry, codec-memory and work limits.
 * @param stop Cooperative cancellation checked in I/O, allocation and decoded-chunk paths.
 * @return Owning member metadata; no library entry, input buffer or callback state escapes.
 * Encoded headers may be decompressed. Decoder allocation admission covers the 7zip
 * translation unit and liblzma, not all libarchive allocations or total process RSS.
 * Throws ReaderError for unsupported, malformed, over-limit, cancelled or unreadable data;
 * allocation failure remains std::bad_alloc.
 */
SevenZipIndex inspectSevenZip(const std::filesystem::path &path, const ComicLimits &limits, std::stop_token stop = {});

/** @brief Read one page with an independent decoder/cursor and owning output.
 * @param path Source whose identity/stamp the caller checks before and after this synchronous call.
 * @param memberIndex Archive-order ordinal, including directories and non-page entries.
 * @param name Expected normalized UTF-8 member name, borrowed for this call.
 * @param bytes Expected admitted encoded-page length, validated before output allocation.
 * @param limits Positive file, page, metadata, codec-memory and work limits.
 * @param stop Cooperative cancellation; cannot interrupt a blocked OS call or codec step.
 * @return Independently owned complete encoded page. Every present CRC32, including zero,
 * is verified by the decoder. Solid predecessors may be decompressed/discarded within
 * the same work budget. Concurrent calls share no stream, buffer or decoder state.
 * Throws ReaderError for input/identity/size/checksum errors, limits or cancellation;
 * allocation failure remains std::bad_alloc. No archive member is extracted to disk.
 */
std::vector<std::uint8_t> readSevenZipPage(const std::filesystem::path &path, std::size_t memberIndex,
                                           std::string_view name, std::uint64_t bytes, const ComicLimits &limits,
                                           std::stop_token stop);
} // namespace reader::formats
