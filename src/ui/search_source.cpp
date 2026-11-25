// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "search_source.hpp"
#include "reader/layout.hpp"
#include <algorithm>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace reader {
namespace {
constexpr std::uint64_t SOURCE_GENERATION = 1;

class BookSnapshot final : public portals::ModelSnapshot<BookSearchRow> {
public:
  BookSnapshot(std::uint64_t revision, std::vector<portals::ModelRow<BookSearchRow>> rows,
               std::shared_ptr<const void> owner)
      : ModelSnapshot(revision, rows.size()), rows(std::move(rows)), owner(std::move(owner)) {
  }

  portals::ModelRows<BookSearchRow> read(portals::RowRange range) const override {
    if (range.first > rows.size() || range.count > rows.size() - range.first) {
      return {portals::RangeState::FAILED, {}, "Book search range is outside the snapshot"};
    }

    return {portals::RangeState::READY,
            std::span<const portals::ModelRow<BookSearchRow>>(rows).subspan(static_cast<std::size_t>(range.first),
                                                                            range.count),
            {}};
  }

  portals::RowLookup locateRow(portals::RowId id) const override {
    if (id.value == 0 || id.generation != SOURCE_GENERATION) {
      return {portals::RowLookupState::NOT_FOUND, 0};
    }

    const auto found = std::lower_bound(rows.begin(), rows.end(), id.value, [](const auto &row, std::uint64_t value) {
      return row.id.value < value;
    });

    return found != rows.end() && found->id == id
             ? portals::RowLookup{portals::RowLookupState::FOUND, static_cast<std::uint64_t>(found - rows.begin())}
             : portals::RowLookup{portals::RowLookupState::NOT_FOUND, 0};
  }

private:
  const std::vector<portals::ModelRow<BookSearchRow>> rows;
  const std::shared_ptr<const void> owner;
};

std::size_t admittedRows(const Document &document, const BookSearchOptions &options) {
  std::size_t count{};

  for (std::size_t index = 0; index < document.blocks.size(); ++index) {
    const auto *paragraph = std::get_if<Paragraph>(&document.blocks[index]);

    if (!paragraph) {
      continue;
    }

    if (count == options.maxSourceRows || index >= std::numeric_limits<std::uint64_t>::max()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Book search source row limit exceeded");
    }

    std::size_t bytes{};

    for (const auto &span : paragraph->spans) {
      if (span.text.size() > options.maxRowBytes - bytes) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Book search source paragraph byte limit exceeded");
      }

      bytes += span.text.size();
    }

    ++count;
  }

  return count;
}
} // namespace

struct BookSearchRow::Cache {
  const Paragraph *paragraph{};
  mutable std::once_flag initialized;
  mutable std::string canonical;
};

struct BookSearchRow::Storage {
  const std::shared_ptr<const Document> document;
  std::unique_ptr<Cache[]> caches;

  Storage(std::shared_ptr<const Document> document, std::size_t count)
      : document(std::move(document)), caches(count ? std::make_unique<Cache[]>(count) : nullptr) {
  }
};

BookSearchRow::BookSearchRow(std::size_t block, std::shared_ptr<const Cache> cache)
    : block(block), cache(std::move(cache)) {
}

std::size_t BookSearchRow::blockIndex() const noexcept {
  return block;
}

std::string_view BookSearchRow::text() const {
  if (!cache) {
    return {};
  }

  // The aliasing owner retains the complete cache array and its const Document.
  // Only this derived string changes, and no view escapes until initialization succeeds.
  std::call_once(cache->initialized, [&] {
    cache->canonical = paragraphLayoutText(*cache->paragraph);
  });

  return cache->canonical;
}

std::string_view BookSearchProjection::operator()(const BookSearchRow &row) const {
  return row.text();
}

std::shared_ptr<const portals::ModelSnapshot<BookSearchRow>>
makeBookSearchSource(std::shared_ptr<const Document> document, std::uint64_t revision, BookSearchOptions options) {
  if (revision == 0 || options.maxSourceRows == 0 || options.maxRowBytes == 0) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid book search source options or revision");
  }

  const auto count = document ? admittedRows(*document, options) : 0;
  auto storage = std::make_shared<BookSearchRow::Storage>(std::move(document), count);
  std::vector<portals::ModelRow<BookSearchRow>> rows;

  rows.reserve(count);

  if (storage->document) {
    std::size_t row{};

    for (std::size_t block = 0; block < storage->document->blocks.size(); ++block) {
      const auto *paragraph = std::get_if<Paragraph>(&storage->document->blocks[block]);

      if (!paragraph) {
        continue;
      }

      storage->caches[row].paragraph = paragraph;

      std::shared_ptr<const BookSearchRow::Cache> cache(storage, &storage->caches[row]);

      rows.push_back(
        {{static_cast<std::uint64_t>(block) + 1, SOURCE_GENERATION}, BookSearchRow(block, std::move(cache))});
      ++row;
    }
  }

  return std::make_shared<BookSnapshot>(revision, std::move(rows), std::move(storage));
}
} // namespace reader
