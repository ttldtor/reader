// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "reader/document.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <portals/find_bar.hpp>
#include <portals/model.hpp>
#include <string_view>

namespace reader {
/** Descriptor admission bounds, aligned with the model-backed FindBar defaults. */
struct BookSearchOptions {
  std::size_t maxSourceRows{portals::FindSearchOptions{}.maxSourceRows};
  std::size_t maxRowBytes{portals::FindSearchOptions{}.maxRowBytes};
};

/** Immutable source-paragraph descriptor, independent of the Reader UI.
 * Copies retain the source document and shared canonical-text backing storage.
 * Derived text is initialized once, safely even for concurrent projections.
 */
class BookSearchRow {
public:
  BookSearchRow() = default;

  /** @return Original Document::blocks index; images do not consume search rows. */
  std::size_t blockIndex() const noexcept;

  /** @return Exact paragraphLayoutText() bytes, borrowed while this row or its snapshot pin lives.
   * Lazily derives text on the calling worker; subsequent views retain the same storage.
   * Throws allocation/layout validation failures rather than manufacturing missing text.
   */
  std::string_view text() const;

private:
  struct Cache;
  struct Storage;
  std::size_t block{};
  std::shared_ptr<const Cache> cache;

  BookSearchRow(std::size_t block, std::shared_ptr<const Cache> cache);

  friend std::shared_ptr<const portals::ModelSnapshot<BookSearchRow>>
  makeBookSearchSource(std::shared_ptr<const Document> document, std::uint64_t revision, BookSearchOptions options);
};

/** Stateless worker-safe projection; returns a borrowed view, never a new owning book copy. */
struct BookSearchProjection {
  /** @param row Immutable provider descriptor. @return Canonical bytes pinned by row ownership. */
  std::string_view operator()(const BookSearchRow &row) const;
};

/** @param document Immutable owning book pin; null creates an empty source.
 * Callers must not retain or use mutable aliases to the published document.
 * @param revision Nonzero provider revision, advanced by the UI for each replacement.
 * @param options Positive row/raw-byte bounds checked before any canonical text allocation.
 * @return Worker-safe ready snapshot with one descriptor per Paragraph in source order.
 * RowId.value is the source block index plus one; generation is always one.
 * Creates only descriptors/cache slots, not canonical book text; read performs O(1)
 * in-memory range access and locateRow performs indexed O(log paragraph count) lookup.
 * Throws ReaderError(LIMIT_EXCEEDED) for source admission before worker publication,
 * INVALID_DOCUMENT for invalid options/revision, and std::bad_alloc for allocations.
 * Native FindBar query/projected-byte limits remain independently applicable.
 */
std::shared_ptr<const portals::ModelSnapshot<BookSearchRow>>
makeBookSearchSource(std::shared_ptr<const Document> document, std::uint64_t revision, BookSearchOptions options = {});
} // namespace reader
