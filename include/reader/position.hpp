// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "layout.hpp"
#include "page_view.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>

namespace reader {
/** @brief Logical per-book position, independent of terminal dimensions. */
struct ReadingPosition {
  Anchor anchor;                        ///< Source block/fraction fallback for legacy positions and image blocks.
  Alignment alignment{Alignment::LEFT}; ///< Reader paragraph preference.
  int columns{90};                      ///< Preferred maximum reading width.
  bool images{true};                    ///< Whether to show raster illustrations.
  std::string pageId;                   ///< Stable relative comic page name; empty for text documents.
  PageViewSettings pageView;            ///< Comic fit, zoom and pixel pan intent.
  std::uint64_t comicFingerprint{};     ///< Index identity used to reject a changed comic manifest.
  std::optional<std::uint64_t>
    textByteOffset; ///< Canonical paragraph UTF-8 byte mark; provider validates the grapheme boundary.
  std::optional<std::uint64_t>
    sourceByteOffset; ///< Original-file byte mark for bounded text; mutually exclusive with textByteOffset and pageId.
  std::optional<std::uint32_t> generatedImageFraction; ///< Generated paragraph graphic position, 0..65536 inclusive.
  std::uint32_t blockLayoutVersion{}; ///< Parser block numbering revision; zero identifies the legacy layout.
};

/** @brief Validate or migrate a restored block mark before any clamping or exact-byte lookup.
 * @param position Owning saved mark; coordinate details and preferences survive a supported migration.
 * @param document Loaded target with its parser revision and exact legacy-index map.
 * @return Checked mark in document's numbering; equal revisions are never shifted again.
 * @throws ReaderError For unknown revisions, invalid versioned ranges or an invalid migration map.
 * Only FB2/FB2_ZIP revision zero to one is migrated. Unversioned other formats retain their
 * historical range handling. Call only for restored state; a new reading starts at block zero
 * with the current revision. Failure never writes or replaces stored positions.
 */
ReadingPosition migrateReadingPosition(ReadingPosition position, const Document &document);

/** @brief Owning small per-book local position store; no network or implicit terminal I/O. */
class PositionStore {
public:
  /** @param directory Explicit state directory; empty selects the native per-user Reader directory. */
  explicit PositionStore(std::filesystem::path directory = {});
  /** @param book Existing local book. @return Verified position or nullopt for missing/stale/corrupt data.
   * Throws ReaderError for genuine filesystem failures or recognized malformed version-six state.
   * INVALID_DOCUMENT requires preserving the existing record rather than saving a default position.
   * Valid source fingerprint mismatches remain stale/nullopt; load creates no directories.
   */
  std::optional<ReadingPosition> load(const std::filesystem::path &book) const;
  /** @param book Existing local book. @param position Bounded finite logical values.
   * Atomically replace only this book's state after a successful complete write.
   * Throws ReaderError on failure and preserves the previous valid state.
   */
  void save(const std::filesystem::path &book, const ReadingPosition &position) const;
  /** @brief Load a library book position using its catalogue and publication identity.
   * @param book Existing current local file; size and modification time must match saved state.
   * @param catalogueId Persistent 32-character lowercase hexadecimal LibraryStore identity.
   * @param publicationId Nonzero publication ID scoped to catalogueId.
   * @param legacyPaths Previously registered absolute normalized paths; book is also checked.
   * @return Verified position, or nullopt for missing, stale or corrupt state.
   * A missing stable record may be imported from legacy path state after validating its recorded
   * source, size and modification time against book. All legacy files are preserved. Contradictory
   * matching legacy positions throw ReaderError without importing. An existing
   * stable record is never replaced by a legacy import, even if it is stale or malformed.
   * Import writes state atomically and throws ReaderError for genuine I/O, invalid identity or malformed
   * recognized version-six state; the original record is preserved on these failures.
   * Imports and saves use a nonblocking per-identity OS lease; contention throws ReaderError.
   * The persistent lock sidecar is never removed, including after failed writes.
   */
  std::optional<ReadingPosition> loadManaged(const std::filesystem::path &book, std::string_view catalogueId,
                                             std::uint64_t publicationId,
                                             std::span<const std::filesystem::path> legacyPaths = {}) const;
  /** @brief Save a library book position independent of its current pathname.
   * @param book Existing local file whose size and modification time guard the position.
   * @param catalogueId Persistent 32-character lowercase hexadecimal LibraryStore identity.
   * @param publicationId Nonzero publication ID scoped to catalogueId.
   * @param position Bounded finite logical values.
   * Complete writes atomically replace this identity's prior state; errors preserve it.
   * Uses a nonblocking per-identity OS lease shared with managed imports; its sidecar persists.
   * Throws ReaderError for invalid values, identity, contention or I/O.
   */
  void saveManaged(const std::filesystem::path &book, std::string_view catalogueId, std::uint64_t publicationId,
                   const ReadingPosition &position) const;
  /** @brief Save only a position belonging to an explicitly expected source version.
   * @param book Existing current local book.
   * @param catalogueId Persistent 32-character lowercase hexadecimal catalogue identity.
   * @param publicationId Nonzero publication ID scoped to catalogueId.
   * @param position Bounded finite logical values.
   * @param expectedSize Source size observed for the loaded book, in bytes.
   * @param expectedModified Expected file-clock tick count, not Unix time.
   * @throws ReaderError Before replacing saved state if the source version differs or I/O fails.
   * A later external edit makes this saved version stale; it is never retagged to that edit.
   */
  void saveManaged(const std::filesystem::path &book, std::string_view catalogueId, std::uint64_t publicationId,
                   const ReadingPosition &position, std::uintmax_t expectedSize, std::int64_t expectedModified) const;
  /** @return State root, useful for diagnostics and --state-dir documentation. */
  const std::filesystem::path &directory() const noexcept;

private:
  std::filesystem::path directory_;
};
} // namespace reader
