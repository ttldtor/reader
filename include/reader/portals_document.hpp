// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "book_style.hpp"
#include "document.hpp"
#include "graphic_font.hpp"
#include "theme.hpp"
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <portals/mixed_document.hpp>
#include <span>
#include <stop_token>
#include <string_view>

namespace portals {
class BackgroundExecutor;
}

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

/** @brief Borrowed address and contiguous label runs from one immutable document paragraph.
 * This view owns no document or index storage and grants no external activation permission.
 * Keep its PortalsDocument or source owner alive while inspecting the spans or address.
 */
struct PortalsDocumentLink {
  std::size_t block{};         ///< Zero-based original paragraph block, independent of screen rows.
  std::span<const Span> spans; ///< Adjacent original label runs sharing the same nonempty link value.
  std::string_view address;    ///< Original retained address/key; not validated as an activation target.
};

/** @brief Presentation of one immutable book; changing it advances the source revision. */
struct PortalsDocumentPresentation {
  Alignment alignment{Alignment::LEFT};          ///< Fallback for paragraphs without authored alignment.
  bool images{true};                             ///< Whether image blocks publish raster owners or alternative text.
  std::optional<PortalsTextSelection> selection; ///< Search interval styled without mutating the book.
  ThemePalette palette{resolveReaderTheme(ThemeMode::DARK)}; ///< Owning colors for this source revision.
  std::uint64_t syntaxEpoch{};    ///< Shared code availability; changing it reflows while preserving source anchors.
  std::size_t tableFirstColumn{}; ///< First requested table column; clamped independently for each row.
  int tableViewportColumns{80};   ///< Effective width of one reading column; positive, including block gutters.
  bool renderedBlocks{true};      ///< Enable optional rendered Markdown blocks independently of book images.
  int graphicViewportWidth{};     ///< Available graphic width in pixels; zero disables graphic preparation.
  int graphicFontHeight{};        ///< Graphic font height in pixels; zero disables graphic preparation.

  GraphicFont formulaFont{GraphicFont::SERIF}; ///< Immutable formula face for this revision.
  GraphicFont labelFont{GraphicFont::SERIF};   ///< Immutable diagram/plot label face for this revision.

  std::optional<BookStylePreferences> bookStyle; ///< Optional reflow profile; source views retain their layout.

  /** @param other Presentation inputs for the same immutable document.
   * @return True when all presentation inputs, including graphic geometry, match.
   */
  bool operator==(const PortalsDocumentPresentation &other) const = default;
};

/** @brief Optional code service health; no whole-book exactness is implied. */
struct PortalsCodeStatus {
  bool enabled{};                            ///< The admitted book contains a selected code profile.
  bool refining{};                           ///< At least one demanded code group awaits complete qualification.
  std::optional<portals::SourceError> error; ///< Optional syntax failure; readable content remains available.
};

namespace detail {
struct PortalsDocumentState;
struct PortalsCodeOwner;
} // namespace detail

/** @brief Cold SDK adapter; the parsed book and every escaping alias retain their byte credit.
 * Explicit creation canonicalizes transferred spans and admits an address index without screen rows. Parser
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
  /** @brief Inspect the cold-built immutable address index without scanning the document.
   * @return Number of link groups in original block/span order; zero for a moved-from adapter.
   * UI-safe constant work; performs no allocation, source read or callback.
   */
  std::size_t linkCount() const noexcept;
  /** @brief Borrow one address and its contiguous styled label without reading source pages.
   * @param index Zero-based group ordinal; an out-of-range value returns nullopt.
   * @return Original paragraph label spans and address, or nullopt for an out-of-range ordinal.
   * Adjacent runs with the same nonempty address form one group, including bold/code labels.
   * The result retains no owner: keep this adapter or its source alive for the borrow's lifetime.
   * UI-safe constant work; no allocation, source I/O, callback or external activation occurs.
   */
  std::optional<PortalsDocumentLink> linkAt(std::size_t index) const noexcept;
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
  /** @param executor Borrowed application executor; must outlive cache cancellation and worker retirement.
   * @return Whether accepted code availability changed, or WRONG_THREAD.
   * UI-only bounded cold admission/completion; performs no source reads or joins.
   */
  std::expected<bool, portals::SourceError> serviceCode(portals::BackgroundExecutor &executor) noexcept;
  /** @return Allocation-free code availability generation; not a content or position revision. */
  std::uint64_t codeEpoch() const noexcept;
  /** @return Thread-safe optional syntax health; never claims global line counts or whole-book EXACT. */
  PortalsCodeStatus codeStatus() const noexcept;
  /** @return Success after requesting worker cancellation/retirement, or WRONG_THREAD.
   * Call on UI when replacing/closing the book; does not wait for running work.
   */
  std::expected<void, portals::SourceError> cancelCode() noexcept;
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
                  std::shared_ptr<portals::MixedDocumentSource> source,
                  std::shared_ptr<detail::PortalsCodeOwner> codeOwner);
  std::shared_ptr<detail::PortalsDocumentState> state_;
  std::shared_ptr<portals::MixedDocumentSource> source_;
  std::shared_ptr<detail::PortalsCodeOwner> codeOwner_;
};
} // namespace reader
