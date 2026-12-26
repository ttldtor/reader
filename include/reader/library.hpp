// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "reader/book_metadata.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace reader {
/** @brief Stable catalogue ordering, with publication ID as the final tie breaker. */
enum class LibrarySort {
  TITLE,
  AUTHOR,
  FORMAT,
  RECENT
};

/** @brief A bounded literal substring search; no SQL wildcard syntax is interpreted. */
struct LibraryQuery {
  std::string text;                     ///< UTF-8 search, at most 512 bytes; ASCII/Latin-1/Cyrillic case folding only.
  LibrarySort sort{LibrarySort::TITLE}; ///< Requested ordering.
  std::size_t offset{};                 ///< Zero-based offset, at most 100000.
  std::size_t limit{100};               ///< Page size, from 1 through 200.
  bool includeMissing{true};            ///< Include publications whose local file is unavailable.
  bool downloadedOnly{false};           ///< Include only registered OPDS acquisitions; independent of saved bookmarks.
};

/** @brief A local path observation; timestamps are file-clock ticks, not Unix time. */
struct LibraryLocation {
  std::filesystem::path path; ///< Owning absolute path preserving observed filesystem spelling.
  bool available{};           ///< Observed during the latest successful scan.
  std::uintmax_t size{};      ///< Last observed size in bytes.
  std::int64_t modified{};    ///< Last observed file-clock tick count.
};

/** @brief Provenance separate from publication identity. */
struct LibrarySource {
  std::string kind;             ///< "local" for a scanned path, or "opds" for an acquired publication.
  std::string id;               ///< Local path key or provider entry ID; never an ISBN-based identity.
  std::string uri;              ///< Local path or catalogue URL, independent of publication ID.
  std::string acquisitionUri{}; ///< Direct selected acquisition URL, at most 8192 UTF-8 bytes; empty for local sources.
  std::string mediaType{};      ///< Declared acquisition MIME type, at most 256 printable ASCII bytes.
  std::string coverUri{}; ///< Declared image/thumbnail HTTP(S) URL; retained without fetching, at most 8192 bytes.
};

/** @brief One publication; identical metadata never merges local files. */
struct LibraryBook {
  std::uint64_t id{};                     ///< Never-reused identity scoped to LibraryStore::identity().
  BookMetadata metadata;                  ///< Owning bibliographic hints.
  std::vector<LibraryLocation> locations; ///< Observed local copies.
  std::vector<LibrarySource> sources;     ///< Independent source provenance.
  /** Previous confirmed paths for legacy position migration only; paths currently assigned to
   * another publication are excluded. Unindexed filesystem reuse remains possible and must be checked
   * by the migration caller. Stored history is retained when an alias is excluded.
   */
  std::vector<std::filesystem::path> positionAliases;

  /** @brief Construct an empty owning publication; allocation failures propagate. */
  LibraryBook() = default;
  /** @brief Copy all owned publication data. @param other Publication to copy. */
  LibraryBook(const LibraryBook &other) = default;
  /** @brief Copy all owned publication data. @param other Publication to copy. @return This publication. */
  LibraryBook &operator=(const LibraryBook &other) = default;

  /** @brief Construct empty containers before exchanging data; debug proxy allocation may throw.
   * @param other Publication whose owned data is transferred. */
  LibraryBook(LibraryBook &&other) {
    *this = std::move(other);
  }

  /** @brief Exchange every field without allocation; the source receives previous destination data.
   * @param other Publication to exchange with. @return This publication. */
  LibraryBook &operator=(LibraryBook &&other) noexcept {
    std::swap(id, other.id);
    metadata = std::move(other.metadata);
    locations.swap(other.locations);
    sources.swap(other.sources);
    positionAliases.swap(other.positionAliases);

    return *this;
  }
};

/** @brief Owning immutable-by-convention query snapshot. */
struct LibraryPage {
  std::vector<LibraryBook> books; ///< At most the requested page size.
  std::size_t total{};            ///< Total matching publications.

  /** @brief Construct an empty page; allocation failures propagate. */
  LibraryPage() = default;
  /** @brief Copy the owning page. @param other Page to copy. */
  LibraryPage(const LibraryPage &other) = default;
  /** @brief Copy the owning page. @param other Page to copy. @return This page. */
  LibraryPage &operator=(const LibraryPage &other) = default;

  /** @brief Construct an empty vector before exchange; debug proxy allocation may throw.
   * @param other Page whose books are transferred. */
  LibraryPage(LibraryPage &&other) {
    *this = std::move(other);
  }

  /** @brief Exchange all page data without allocation; the source receives previous destination data.
   * @param other Page to exchange with. @return This page. */
  LibraryPage &operator=(LibraryPage &&other) noexcept {
    books.swap(other.books);
    std::swap(total, other.total);

    return *this;
  }
};

/** @brief An explicitly saved OPDS catalogue; saving never initiates network access. */
struct LibraryCatalogue {
  std::uint64_t id{}; ///< Persistent catalogue identity; not a publication ID.
  std::string url;    ///< Normalized HTTP(S) URL supplied by the caller, without user information.
  std::string title;  ///< Owning display title; the URL is retained separately.
};

/** @brief Latest scan status of a registered root. */
struct LibraryRoot {
  std::filesystem::path path; ///< Explicit absolute root; canonical when available.
  bool complete{};            ///< Last scan completed without traversal/read errors or limits.
  std::string diagnostic;     ///< Latest incomplete-scan explanation.
};

/** @brief Cumulative progress for one scan. */
struct LibraryScanProgress {
  std::size_t visited{};   ///< All directory entries visited, including unsupported files.
  std::size_t indexed{};   ///< New or refreshed files committed.
  std::size_t unchanged{}; ///< Unchanged files observed without metadata reads.
  std::size_t errors{};    ///< Metadata/traversal errors.
  bool cancelled{};        ///< Cancellation observed.
  bool complete{};         ///< Full traversal succeeded; unseen files may be marked missing.
  std::string message;     ///< Current diagnostic.
};

/** @brief Hard resource admission bounds. */
struct LibraryLimits {
  std::size_t maxFiles{100000};                          ///< Entries visited per scan, including directories and junk.
  std::size_t maxEntries{100000};                        ///< Publications admitted per database; maximum 100000.
  unsigned maxDepth{64};                                 ///< Maximum nested directory depth, maximum 256.
  std::size_t maxRoots{64};                              ///< Maximum registered roots; hard maximum 64.
  std::size_t maxPageBytes{4 * 1024 * 1024};             ///< Maximum aggregate returned UTF-8 text bytes per query.
  MetadataLimits metadata;                               ///< Metadata extractor bounds.
  std::uintmax_t maxDatabaseBytes{256 * 1024 * 1024};    ///< SQLite main database cap; excludes bounded WAL overhead.
  std::size_t maxCatalogues{32};                         ///< Saved OPDS catalogues; hard maximum 32.
  std::uintmax_t maxAcquisitionBytes{128 * 1024 * 1024}; ///< Maximum completed acquisition file size; at most 2 GiB.
  std::size_t maxAcquisitions{512}; ///< Retained acquired publications; hard maximum 100000, without eviction.
  std::uintmax_t maxAcquisitionTotalBytes{2ULL * 1024 * 1024 * 1024}; ///< Retained observed file bytes; at most 64 GiB.
};

/** @brief Single-worker SQLite catalogue, with independent metadata and path identity.
 * All methods require exclusive access on one worker. Callbacks run synchronously after committed
 * records and must not reenter this store. Callback exceptions propagate; committed records survive.
 * File-backed stores sharing a canonical database filename allow only one active scan across
 * sessions. A persistent database-side ".scan.lock" file is leased for the entire scan, including
 * callbacks; imports and saved-catalogue mutations use the same lease. Contention throws
 * ReaderError(IO_ERROR) with a busy diagnostic before observations
 * change. Queries remain available through SQLite WAL. Isolated memory stores have no shared lease;
 * named in-process memory stores share a nonblocking mutation gate instead of a sidecar.
 * Path aliases outside SQLite WAL's supported database naming model are not covered.
 * No UI/background threads or reading-position mutations are performed. Only explicit relocate() changes a book
 * location. UTF-8 search uses a versioned simple ASCII/Latin-1/Cyrillic fold, without Unicode normalization.
 * Overlapping roots are rejected. Partial/error/cancelled scans never mark unseen files missing.
 * Throws ReaderError for invalid settings, database/schema/I/O failures; bad_alloc propagates.
 */
class LibraryStore {
public:
  /** @brief Open a bounded catalogue and resolve pending file operations before exposing its data.
   * @param database Database path, or ":memory:" for an isolated catalogue. The internal form
   * ":memory:TOKEN" shares one in-process memory catalogue between live stores with the same token;
   * tokens contain 1..64 ASCII letters, digits or hyphens. No file/parent/sidecar is created for either
   * memory form. Up to 64 names may be live; memory data disappears after the last connection closes.
   * Named-memory initialization is serialized and mutations share a nonblocking in-process lease.
   * SQLite shared-cache reads may report a table-lock error during a transaction; no MVCC is promised.
   * For file-backed databases only the parent may be created.
   * @param limits Hard admission bounds; existing databases exceeding them are rejected.
   * @param stop Cancellation for bounded startup recovery; pending files/journal remain recoverable. */
  explicit LibraryStore(std::filesystem::path database, LibraryLimits limits = {}, std::stop_token stop = {});
  ~LibraryStore();
  LibraryStore(const LibraryStore &) = delete;
  LibraryStore &operator=(const LibraryStore &) = delete;
  LibraryStore(LibraryStore &&) = delete;
  LibraryStore &operator=(LibraryStore &&) = delete;
  /** @return Persistent random database identity, independent of its filesystem path. */
  std::string identity() const;
  /** @return Registered roots and their last scan outcomes. */
  std::vector<LibraryRoot> roots() const;
  /** @param query Bounded literal search/page request. @return Owning bounded page and total. */
  LibraryPage query(const LibraryQuery &query) const;
  /** @return Bounded saved OPDS catalogues in insertion order, without network or book access. */
  std::vector<LibraryCatalogue> catalogues() const;
  /** @param url Caller-normalized HTTP(S) catalogue URL, at most 8192 UTF-8 bytes; no user information.
   * @param title Display title, at most 4096 UTF-8 bytes; empty uses a bounded URL display.
   * @return Existing or new never-reused catalogue ID. Updates only its title when the URL is already saved.
   * Throws ReaderError for invalid text, limits or a busy catalogue mutation lease. No network access occurs.
   */
  std::uint64_t saveCatalogue(const std::string &url, const std::string &title);
  /** Update an existing bookmark without changing its ID. URL and title obey saveCatalogue bounds.
   * @return false if the ID does not exist. Invalid IDs, duplicate URLs and busy leases throw ReaderError.
   * Existing acquisitions retain their original provenance.
   */
  bool updateCatalogue(std::uint64_t id, const std::string &url, const std::string &title);
  /** Remove only the bookmark; downloaded books and their provenance remain intact.
   * @return false if the ID does not exist. Invalid IDs and busy leases throw ReaderError.
   */
  bool removeCatalogue(std::uint64_t id);
  /** @param catalogueUrl Exact caller-normalized provider catalogue URL.
   * @param entryId Nonempty provider entry ID, at most 4096 UTF-8 bytes.
   * @param format Exact nonempty metadata format key, at most 4096 UTF-8 bytes.
   * @return Owning cached publication or no match. Does not stat or open its location.
   */
  std::optional<LibraryBook> findAcquisition(const std::string &catalogueUrl, const std::string &entryId,
                                             const std::string &format) const;
  /** @brief Find a publication by its current exact path, never by a historical position alias.
   * @param path Existing path or an absolute missing path previously returned by the catalogue.
   * @return Owning publication or nullopt. Throws ReaderError on invalid path or database errors.
   */
  std::optional<LibraryBook> findByPath(const std::filesystem::path &path) const;
  /** @brief Bind a user-selected file to an existing missing publication.
   * @param id Never-reused publication ID in this catalogue.
   * @param expectedOldPath Current recorded path, checked again under the mutation lease.
   * @param newPath Existing regular file explicitly selected by the user.
   * Throws ReaderError for stale/missing records, existing old files, collisions, I/O failures,
   * mismatching observed size/time, or a full alias list. Size/time do not prove file identity.
   * Keeps IDs and OPDS provenance, remembers the old path solely for position migration,
   * and commits atomically without modifying books, scanning or registering directories.
   */
  void relink(std::uint64_t id, const std::filesystem::path &expectedOldPath, const std::filesystem::path &newPath);
  /** @brief Rename or move one registered regular file, including Windows cross-volume copies.
   * @param id Publication ID retained with OPDS provenance and position aliases.
   * @param expectedOldPath Exact current catalogue location; checked under its mutation lease.
   * @param destination Absolute target filename in an existing ordinary directory.
   * @param stop Cancellation checked in each bounded copy/comparison chunk before publication.
   * Never replaces another file or follows symbolic-link components. Windows cross-volume moves
   * create an exclusively owned copy, preserve the exact mtime and compare all bytes with bounded memory.
   * Additional named data streams are refused before copying and before retiring the original.
   * Filesystems that round the timestamp are refused before catalogue switch. A durable CLEANUP
   * phase retains the original until the verified destination and catalogue commit are complete;
   * failures after that commit require recovery, not rollback. POSIX cross-volume moves are refused
   * because pathname unlink cannot provide the same identity-safe source deletion contract.
   * A persistent SQLite journal is committed before the native rename; interrupted completion
   * is recovered by native file identity and version before later catalogue mutations.
   * Throws ReaderError on invalid input, ownership/version conflict, locks, I/O or an ambiguous
   * interrupted operation. After an uncertain failure consult hasPendingRelocation() before
   * reopening either path. No-state/memory catalogues reject this operation.
   * Windows holds source and parent handles through completion. POSIX uses atomic no-replace
   * rename and pre/post identity checks; uncooperative source-entry races may leave a pending
   * diagnostic rather than a catalogue update. Cross-volume recovery removes only journal-owned temporary files
   * or the native-identity-matching original after verifying the committed destination.
   */
  void relocate(std::uint64_t id, const std::filesystem::path &expectedOldPath,
                const std::filesystem::path &destination, std::stop_token stop = {});
  /** @brief Inspect whether an interrupted native operation still needs recovery.
   * @return True when the bounded operation journal is nonempty; no filesystem access occurs.
   */
  bool hasPendingRelocation() const;
  /** @brief Inspect the last automatic recovery result in this store session.
   * @return Owning notice, or empty if no recovery occurred; no filesystem access occurs.
   */
  std::string recoveryNotice() const;
  /** @param path Completed existing regular file within maxAcquisitionBytes; never written by this method.
   * @param metadata Bounded provider metadata; title and exact format key must be nonempty.
   * @param source OPDS provenance: kind must be "opds", id is provider entry ID, uri is catalogue URL.
   * Optional acquisition/cover URLs must be normalized HTTP(S), without user information or fragments;
   * mediaType contains at most 256 printable ASCII bytes. These fields are retained, never fetched.
   * @return Publication ID, reused only for an exact provider URL/entry ID/format match.
   * Validates before a transaction and leases against active scans/imports. The file's path may replace the
   * previous location for that exact acquisition; this method does not migrate reading positions or history.
   * A path already owned by another publication is rejected. No ISBN/title merge, directory registration,
   * book writes or implicit scans occur. Failed transactions preserve previous catalogue observations.
   */
  std::uint64_t importAcquisition(const std::filesystem::path &path, const BookMetadata &metadata,
                                  const LibrarySource &source);
  /** @param root Explicit existing directory; nested symlinks are never followed. Canonicalization
   * is preferred; on Windows, permission_denied alone admits a normalized absolute path without
   * any .. components when it is confirmed accessible as a directory. POSIX canonicalization
   * failures and other resolution failures remain errors.
   * @param stop Cancellation token, checked per entry and during metadata reads.
   * @param progress Optional synchronous nonreentrant callback; exceptions propagate.
   * @return Final cumulative status; successful records survive cancellation and errors.
   * Throws ReaderError(IO_ERROR) if another session holds the scan lease or the OS cannot acquire
   * it. RAII releases the owned OS handle on return/unwind; the sidecar file is never removed. */
  LibraryScanProgress scan(const std::filesystem::path &root, std::stop_token stop = {},
                           std::function<void(const LibraryScanProgress &)> progress = {});

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
} // namespace reader
