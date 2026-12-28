// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include "reader/position.hpp"
#include <pugixml.hpp>

namespace reader::detail {
/** @brief Owning logical source identity and fingerprint borrowed by the shared value codec.
 * Store callers retain filesystem, stale-source and legacy-version error policies.
 */
struct PositionSource {
  std::string path;      ///< Canonical path or stable managed key, rather than a filesystem path to be opened.
  std::uintmax_t size;   ///< Expected source bytes; zero for a comic directory.
  std::int64_t modified; ///< Expected source file-clock ticks, not Unix time.
};

/** @brief Check the existing finite coordinate and preference bounds without I/O.
 * @param position Logical mark borrowed for this call only.
 * @return Whether the shared PositionStore value constraints hold.
 */
bool validReadingPosition(const ReadingPosition &position);
/** @brief Decode the existing PositionStore versions without changing their error policy.
 * @param root Borrowed position element; its owning XML document must survive this call.
 * @param source Nonnull expected logical identity and fingerprint, borrowed for this call.
 * @param parsed Whether the complete source XML parsed successfully, including recognized-version failure handling.
 * @return Owning verified position, or nullopt for missing, stale or invalid legacy values.
 * @throws ReaderError For malformed recognized version-six values; callers preserve prior state.
 */
std::optional<ReadingPosition> readPositionNode(pugi::xml_node root, const PositionSource *source, bool parsed = true);
/** @brief Append the existing versioned position attributes to caller-owned temporary XML.
 * @param root Empty attached position element; the caller owns and discards temporary XML on failure.
 * @param source Nonnull logical identity and fingerprint, borrowed for this call.
 * @param position Borrowed bounded logical mark; no input references are retained.
 * @throws ReaderError For invalid values, allocation or number-encoding failure; no filesystem work occurs.
 */
void writePositionNode(pugi::xml_node root, const PositionSource *source, const ReadingPosition &position);
} // namespace reader::detail
