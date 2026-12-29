// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "reader/position.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace reader {
/** @brief Persistent globally monotonic bookmark identifier; zero is never issued. */
using BookmarkId = std::uint64_t;

/** @brief Representation required before restoring a logical bookmark. */
enum class BookmarkView {
  READING, ///< Parsed document text, generated illustrations or fixed pages.
  SOURCE,  ///< Original source bytes in the bounded literal viewer.
  TABLE    ///< Parsed CSV/TSV records and fields.
};

/** @brief Logical bounded-table coordinates, independent of terminal dimensions. */
struct TableBookmarkPosition {
  std::uint64_t record{}; ///< Zero-based logical CSV/TSV record ordinal.
  std::uint64_t column{}; ///< Zero-based logical field.
};

/** @brief Owning decoding and representation context; no global width or wrap preferences. */
struct BookmarkPresentation {
  BookmarkView view{BookmarkView::READING};   ///< Required reader representation.
  TextEncoding encoding{TextEncoding::AUTO};  ///< Standalone source decoding policy or effective codec.
  TextMode textMode{TextMode::AUTO};          ///< Plain-text paragraph construction policy.
  std::optional<TableBookmarkPosition> table; ///< Required only for TABLE representation.
};

/** @brief Fully owning named logical mark; safe to retain across later store operations. */
struct Bookmark {
  BookmarkId id{};                   ///< Stable identifier, never reused even after every bookmark is deleted.
  std::string title;                 ///< Nonblank, bounded valid UTF-8 XML text.
  std::string excerpt;               ///< Optional bounded valid UTF-8 XML text captured by the caller.
  ReadingPosition position;          ///< Existing logical text, source, image or fixed-page mark.
  BookmarkPresentation presentation; ///< Decoding and representation required for restoration.
};

/** @brief Stable library identity, independent of the current file path. */
struct BookmarkManagedIdentity {
  std::string catalogueId;       ///< Persistent 32-character lowercase hexadecimal catalogue identity.
  std::uint64_t publicationId{}; ///< Nonzero publication ID scoped to the catalogue.
};

/** @brief Explicit source ownership and loaded version used by every store operation. */
struct BookmarkBook {
  std::filesystem::path path; ///< Existing loaded local file or comic directory; only stat operations are used.
  std::optional<BookmarkManagedIdentity> managed; ///< Registered publication identity, when known.
  std::vector<std::filesystem::path> legacyPaths; ///< Explicit previous absolute normalized paths; no scanning.
  std::uintmax_t expectedSize{};                  ///< Loaded file size in bytes; zero for a comic directory.
  std::int64_t expectedModified{};                ///< Loaded source file-clock tick count, not Unix time.
};

/** @brief Configurable bounds on persisted input and work; all limits must be positive. */
struct BookmarkLimits {
  /** @brief Maximum retained book records, including books whose last mark was deleted. */
  std::size_t maxBooks{1024};
  std::size_t maxBookmarks{256};       ///< Maximum bookmarks for one book.
  std::size_t maxTotalBookmarks{4096}; ///< Maximum bookmarks across the state file.
  std::size_t maxTitleBytes{256};      ///< Maximum UTF-8 bytes in a title.
  std::size_t maxExcerptBytes{1024};   ///< Maximum UTF-8 bytes in an excerpt; no silent truncation.
  /** @brief Maximum state bytes before parsing or replacement; must fit a 32-bit write byte count. */
  std::size_t maxStateBytes{4 * 1024 * 1024};
  /** @brief Maximum supplied legacy paths and retained aliases; the current path also counts during import. */
  std::size_t maxAliases{128};
};

/** @brief Bounded durable named bookmark store, usable without Portals or terminal I/O.
 * Mutations and imports hold a nonblocking persistent OS lease across read-modify-write.
 * ReaderError reports contention, source changes, malformed state, conflicts, limits or I/O;
 * failures preserve prior bytes. IDs are globally monotonic and never reused. No operation
 * reads book contents, scans directories, hashes books or retains borrowed caller data.
 * Callers must serialize use of one instance; independent instances/processes share the lease.
 */
class BookmarkStore {
public:
  /** @brief Construct an owning store without reading or creating state files.
   * @param directory Explicit bookmark state directory; empty selects the native Reader bookmark directory.
   * @param limits Positive input, storage and work limits; invalid values throw ReaderError.
   */
  explicit BookmarkStore(std::filesystem::path directory = {}, BookmarkLimits limits = {});
  /** @brief Load one book, migrating eligible explicit path state to a new managed identity.
   * @param book Current source and the version captured when loaded.
   * @return Owning bookmarks in insertion order; missing state produces an empty vector.
   * A first managed access atomically migrates explicitly owned path state. Existing aliases
   * occupied by another file are never imported or followed, even with matching size/time.
   * Historical aliases never route an unmanaged request to a managed record. Conflicting
   * managed/path records raise ReaderError without replacing either record.
   */
  std::vector<Bookmark> list(const BookmarkBook &book) const;
  /** @brief Atomically append a named mark and advance the persistent global ID high-water value.
   * @param book Current source and its loaded version.
   * @param title Nonblank valid UTF-8 XML text within maxTitleBytes.
   * @param excerpt Optional valid UTF-8 XML text within maxExcerptBytes, supplied by the caller.
   * @param position Existing bounded logical position; serialized by the PositionStore codec.
   * @param presentation Typed decoding and representation context.
   * @return Newly persisted nonzero stable identifier; throws without replacement on failure.
   */
  BookmarkId add(const BookmarkBook &book, std::string title, std::string excerpt, const ReadingPosition &position,
                 const BookmarkPresentation &presentation = {}) const;
  /** @brief Atomically rename the exact existing mark without changing its location or ID.
   * @param book Current source and its loaded version.
   * @param id Exact identifier belonging to this book; stale/foreign IDs never target another mark.
   * @param title Replacement nonblank valid bounded UTF-8 XML text.
   * @return True only when the specified bookmark was found and renamed.
   */
  bool rename(const BookmarkBook &book, BookmarkId id, std::string title) const;
  /** @brief Atomically delete the exact mark while retaining consumed identifiers.
   * @param book Current source and its loaded version.
   * @param id Exact identifier belonging to this book.
   * @return True only when the specified bookmark was found and deleted; the ID remains consumed.
   */
  bool erase(const BookmarkBook &book, BookmarkId id) const;
  /** @brief Inspect the configured state root without filesystem access.
   * @return Owning instance's state directory; reference remains valid for this instance's lifetime. */
  const std::filesystem::path &directory() const noexcept;

private:
  std::filesystem::path directory_;
  BookmarkLimits limits_;
};
} // namespace reader
