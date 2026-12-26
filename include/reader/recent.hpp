// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "document.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace reader {
inline constexpr std::size_t DEFAULT_RECENT_BOOKS = 20; ///< Default retained successful book opens.

/** @brief Owning recently opened book metadata; the path need not still exist. */
struct RecentBook {
  std::filesystem::path path; ///< Canonical absolute path captured at the successful open.
  std::string title;          ///< UTF-8 display title, independent of the filename.
  BookFormat format{};        ///< Format selected when the book was opened.
};

/** @brief Bounded local recent-book metadata, separate from per-book reading positions.
 * Each call performs synchronous I/O. Returned values own all strings. A successful
 * replacement is atomic, but concurrent writers are last-writer-wins rather than merged.
 * This is a UI-owned store; callers decide whether persistence is enabled.
 */
class RecentStore {
public:
  /** @param directory State directory; empty uses PositionStore's native per-user directory.
   * @param capacity Number of retained entries, 1..100; default 20.
   * Throws ReaderError for an invalid capacity or unavailable native state root.
   * Construction creates no directories and reads no history or book files.
   */
  explicit RecentStore(std::filesystem::path directory = {}, std::size_t capacity = DEFAULT_RECENT_BOOKS);

  /** @return Newest-first owning entries, or empty for missing, stale-version or malformed history.
   * Reads at most 64 KiB and never stats, opens or scans the recorded book paths.
   * Missing books remain listed, so opening them can provide a useful diagnostic.
   * Throws ReaderError for genuine state-file I/O failures; allocation failure propagates.
   */
  std::vector<RecentBook> load() const;

  /** @param book Successfully opened existing book or image folder; canonicalized synchronously.
   * @param title UTF-8 book metadata title; empty falls back to the filename.
   * @param format Actual selected format, independent of the filename suffix.
   * Promote this path to the front, replacing its previous metadata. Old entries are
   * dropped to fit capacity and the 64 KiB file bound. Only a complete flushed write
   * atomically replaces recent.xml; failure preserves its previous valid contents.
   * Throws ReaderError for invalid metadata or I/O; allocation failure propagates.
   */
  void remember(const std::filesystem::path &book, std::string_view title, BookFormat format) const;

  /** @brief Update an existing history path without changing MRU order.
   * @param oldPath Previously stored absolute normalized path; it may no longer exist.
   * @param newPath Existing destination, canonicalized synchronously.
   * @return true if an entry was changed; false if oldPath was absent or already equals newPath.
   * Rejects a different entry already using newPath; never combines histories. A complete write
   * atomically replaces recent.xml, and a failure preserves it. Concurrent writers require external
   * serialization. Throws ReaderError for invalid paths, conflicts or I/O; allocation failure propagates.
   */
  bool relocate(const std::filesystem::path &oldPath, const std::filesystem::path &newPath) const;

private:
  std::filesystem::path directory_;
  std::size_t capacity_{};
};
} // namespace reader
