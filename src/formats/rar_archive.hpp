// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "reader/comic.hpp"

namespace reader::formats {
/** @brief Owning admitted file-header metadata; contains no page payload. */
struct RarMember {
  std::string name;      ///< Owning member name; ComicSource validates and normalizes its path.
  std::uint64_t bytes{}; ///< Declared unpacked member size, in encoded image bytes for a page.
  std::uint32_t crc{};   ///< Expected payload CRC32 when hasCrc is true; zero is a valid expected value.
  bool directory{};      ///< Directory entries retain their archive ordinal but are not pages.
  bool hasCrc{};         ///< Distinguishes an explicit checksum, including zero, from an absent RAR5 field.
};

/** @brief Owning header index and conservative per-operation admission charges. */
struct RarIndex {
  std::vector<RarMember> members;    ///< File headers in archive order, including directories and non-pages.
  std::size_t metadataBytes{};       ///< Logical metadata charge; does not represent all library RSS.
  std::uintmax_t serviceWorkBytes{}; ///< Declared service data conservatively admitted before decoder entry.
  std::uintmax_t workBytes{};        ///< Header I/O plus service work already charged to this operation.
  bool rar5{};                       ///< Uses RAR5 headers; false selects supported non-solid RAR4.
  bool solid{};                      ///< Later RAR5 members can depend on preceding decoded dictionaries.
};

/** @brief Admit headers synchronously without retaining or decoding page payloads.
 * @param path Ordinary archive source; borrowed only for this call. The caller validates its source stamp.
 * @param limits Positive header, index, dictionary and work admission limits; not a hard library RSS cap.
 * @param stop Cooperative cancellation checked between bounded I/O operations.
 * @return Owning index; no input buffers, callback state or library entry views escape.
 * Throws ReaderError for malformed, unsupported, unsafe, over-limit or unreadable input;
 * std::bad_alloc propagates. RAR4 solid members are unsupported.
 */
RarIndex inspectRar(const std::filesystem::path &path, const ComicLimits &limits, std::stop_token stop = {});

/** @brief Decode one admitted page with a fresh independent archive cursor.
 * @param path Ordinary archive source whose stamp the caller checks before and after this call.
 * @param memberIndex Archive-order file-header ordinal from inspectRar, including non-page entries.
 * @param name Expected normalized relative name; borrowed synchronously and never percent-decoded.
 * @param bytes Expected encoded page length, admitted before output allocation.
 * @param limits Positive page, metadata, dictionary and cumulative work admission limits.
 * @param stop Cooperative cancellation at I/O and codec block boundaries; cannot interrupt a codec or OS call.
 * @return Independently owned encoded image bytes. Present CRC32 values, including zero, are verified;
 * absent RAR5 CRC fields are not invented. Library checksum checks, including BLAKE2, remain active.
 * Solid RAR5 predecessors can be decoded and discarded within the same work budget.
 * Throws ReaderError for identity/size/checksum mismatch, unsupported data, limits, cancellation or I/O;
 * std::bad_alloc propagates. Concurrent calls share no cursor, callback buffer or decoder state.
 */
std::vector<std::uint8_t> readRarPage(const std::filesystem::path &path, std::size_t memberIndex, std::string_view name,
                                      std::uint64_t bytes, const ComicLimits &limits, std::stop_token stop);
} // namespace reader::formats
