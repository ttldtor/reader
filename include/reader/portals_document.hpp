// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "document.hpp"
#include "theme.hpp"
#include <expected>
#include <memory>
#include <optional>
#include <portals/mixed_document.hpp>
#include <stop_token>

namespace reader {
/** @brief A whole-grapheme canonical paragraph interval from Reader search. */
struct PortalsTextSelection {
  std::size_t block{}; ///< Zero-based paragraph identity.
  std::size_t begin{}; ///< Inclusive canonical byte boundary.
  std::size_t end{};   ///< Exclusive canonical byte boundary.

  /** @param other Canonical source interval to compare.
   * @return True when the block and both byte boundaries match.
   */
  bool operator==(const PortalsTextSelection &other) const = default;
};

/** @brief Presentation of one immutable book; changing it advances the source revision. */
struct PortalsDocumentPresentation {
  Alignment alignment{Alignment::LEFT};          ///< Fallback for paragraphs without authored alignment.
  bool images{true};                             ///< Whether image blocks publish raster owners or alternative text.
  std::optional<PortalsTextSelection> selection; ///< Search interval styled without mutating the book.
  ThemePalette palette{resolveReaderTheme(ThemeMode::DARK)}; ///< Owning colors for this source revision.

  /** @param other Presentation inputs for the same immutable document.
   * @return True when alignment, image visibility, selected interval and palette match.
   */
  bool operator==(const PortalsDocumentPresentation &other) const = default;
};

namespace detail {
struct PortalsDocumentState;
}

/** @brief Cold SDK adapter; the parsed book and every escaping alias retain their byte credit.
 * Explicit creation canonicalizes transferred spans without constructing screen rows. Parser
 * temporary allocations remain governed by Reader's format limits, outside the SDK ledger.
 */
class PortalsDocument {
public:
  /** @param document Exclusive parsed book, transferred even when admission fails.
   * @param budget Shared aggregate root. @param raster Owning domain on that same root.
   * @param limits Existing Reader decoder and paragraph limits.
   * @return Cold source; no image decoding or terminal I/O occurs here.
   */
  static std::expected<PortalsDocument, portals::SourceError> create(std::unique_ptr<Document> document,
                                                                     std::shared_ptr<portals::SourceBudget> budget,
                                                                     std::shared_ptr<portals::RasterContext> raster,
                                                                     Limits limits = {});

  /** @return Canonical immutable book; the alias retains the complete admitted owner. */
  std::shared_ptr<const Document> document() const noexcept;
  /** @return Cold native SDK source sharing the application executor and root. */
  std::shared_ptr<portals::MixedDocumentSource> source() const noexcept;
  /** @return Current positive presentation revision. */
  std::uint64_t revision() const noexcept;
  /** @return Current scalar presentation, without source reads. */
  PortalsDocumentPresentation presentation() const noexcept;
  /** @return Whether a permanent image failure produced an admitted same-kind placeholder.
   * Thread-safe observation only; capacity, allocation and cancellation failures do not set it.
   */
  bool hasUnavailableImages() const noexcept;
  /** @param value New scalar presentation. @return Exact epoch, preserving state on failure.
   * UI-thread only. Existing worker reads may finish REVISION_CHANGED; no callback or source read occurs here.
   */
  std::expected<std::uint64_t, portals::SourceError> setPresentation(PortalsDocumentPresentation value);
  /** @param block Zero-based stable block. @param byteOffset Known canonical whole-grapheme
   * offset from SDK/search/persisted metadata. @return Typed candidate; the worker resolve
   * performs the complete grapheme proof. Image candidates use their top boundary.
   */
  std::expected<portals::MixedAnchor, portals::SourceError> anchor(std::size_t block,
                                                                   std::uint64_t byteOffset = 0) const;
  /** @param block Stable source block. @param byteOffset Saved canonical byte offset.
   * @param stop Cooperative cancellation. @return A proven whole-grapheme mark or a typed failure.
   * Explicit loading/worker operation only: may allocate bounded paragraph scratch, never call from frame hooks.
   */
  std::expected<portals::MixedAnchor, portals::SourceError> verifiedAnchor(std::size_t block, std::uint64_t byteOffset,
                                                                           std::stop_token stop = {}) const;
  /** @param target Canonical internal key. @return Current typed block-start candidate. */
  std::expected<portals::MixedAnchor, portals::SourceError> target(std::string_view target) const;
  /** @param block Legacy block index. @param fraction Legacy approximate progress in that block.
   * @param stop Cooperative cancellation. @return Predecessor whole-grapheme typed mark.
   * This explicit load/worker operation allocates bounded paragraph scratch; call only before book
   * publication or on a worker, never from layout/paint/normal navigation hooks.
   */
  std::expected<portals::MixedAnchor, portals::SourceError> legacyAnchor(std::size_t block, double fraction,
                                                                         std::stop_token stop = {}) const;

private:
  PortalsDocument(std::shared_ptr<detail::PortalsDocumentState> state,
                  std::shared_ptr<portals::MixedDocumentSource> source);
  std::shared_ptr<detail::PortalsDocumentState> state_;
  std::shared_ptr<portals::MixedDocumentSource> source_;
};
} // namespace reader
