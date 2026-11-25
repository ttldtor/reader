// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "document.hpp"
#include <functional>
#include <portals/text.hpp>

namespace reader {
/** @brief Positive pixel extent in the terminal graphic coordinate system. */
struct PixelSize {
  int width{};                                        ///< Horizontal graphic units.
  int height{};                                       ///< Vertical graphic units.
  bool operator==(const PixelSize &) const = default; ///< Compare both dimensions.
};

/** @brief Per-layout geometry and width policy. */
struct LayoutOptions {
  int columns{80};                      ///< Available document columns, excluding outer frame.
  PixelSize cell{10, 20};               ///< Graphic units per terminal cell.
  int maxImageWidth{1280};              ///< Maximum image pixel width; no aspect distortion.
  Alignment alignment{Alignment::LEFT}; ///< Default paragraph alignment.
  portals::WidthPolicy widthPolicy{};   ///< Same policy as Portals cell rendering.
  std::size_t maxRows{1000000};         ///< Retained row cap.
  int maxParagraphSpacingRows{2};       ///< Maximum blank rows per before/after request; zero hides spacing.
};

/** @brief Half-open UTF-8 byte interval; offsets exclude alignment cells. */
struct TextByteRange {
  std::size_t begin{};                                    ///< First included byte.
  std::size_t end{};                                      ///< First excluded byte.
  bool operator==(const TextByteRange &) const = default; ///< Compare both offsets.
};

/** @brief One owning mapping run from rendered row bytes to canonical paragraph bytes.
 * Equal-length intervals map byte-for-byte. Unequal lengths map the entire
 * rendered interval to its source interval, as for expanded tabs/spaces.
 */
struct TextSourceRun {
  TextByteRange rendered; ///< Offsets in concatenated TextRow::spans text.
  TextByteRange source;   ///< Offsets in paragraphLayoutText() output.
};

/** @brief One laid-out text row with owning runs and explicit leading cells. */
struct TextRow {
  std::size_t block{};                   ///< Source block index.
  std::vector<Span> spans;               ///< Owning text runs; no grapheme is split.
  int leading{};                         ///< Leading empty cells for paragraph insets and alignment.
  bool preformatted{};                   ///< Literal code row; preserve spaces and bypass prose alignment.
  std::vector<TextSourceRun> sourceRuns; ///< Ordered, coalesced owning mappings; no document views.
  TextByteRange source; ///< Canonical coverage, including omitted separators; may overlap after TAB wrapping.
};

/** @brief One terminal row belonging to an image, with source offset in scaled pixels. */
struct ImageRow {
  std::size_t block{};  ///< Source block index.
  std::string resource; ///< Resource key.
  int pixelY{};         ///< First scaled source pixel covered by this terminal row.
  PixelSize size;       ///< Complete scaled image size.
  int leading{};        ///< Leading cells inside the document viewport.
};

using Row = std::variant<TextRow, ImageRow>; ///< Prepared row independent of parser state.

/** @brief Logical resize anchor, approximate within one source block. */
struct Anchor {
  std::size_t block{}; ///< Source block index.
  double fraction{};   ///< Progress inside the block, between zero and one.
};

/** @brief Owning layout, reusable until document/policy/geometry changes. */
struct Layout {
  std::vector<Row> rows;            ///< Reading-order rows.
  std::vector<std::size_t> starts;  ///< First row per source block.
  std::vector<std::size_t> lengths; ///< Row count per source block.
  LayoutOptions options;            ///< Captured cache-key options.
  /** @param offset First visible row. @return Block-relative resize anchor. */
  Anchor anchor(std::size_t offset) const;
  /** @param anchor Previously captured block position. @return Closest matching new row. */
  std::size_t restore(Anchor anchor) const;
  /** @param block Source block index, clamped to the available blocks.
   * @param begin First canonical paragraph UTF-8 byte in the selected range.
   * @param end First excluded canonical byte; begin >= end requests a fallback position.
   * @return Earliest row with intersecting visible source bytes. For omitted
   * separators/empty ranges, a covering or nearest row in the block; zero for
   * an empty layout. The result is within rows whenever the layout is nonempty.
   */
  std::size_t rowForTextRange(std::size_t block, std::size_t begin, std::size_t end) const;
};

using ImageSizeResolver = std::function<PixelSize(std::string_view)>;
/** @param document Owning immutable book borrowed for this call. @param options Cell/graphic geometry.
 * @param imageSize Resolves validated image dimensions; may throw ReaderError.
 * @return Fully owning rows; throws ReaderError for limits/invalid geometry or text.
 */
Layout buildLayout(const Document &document, const LayoutOptions &options, const ImageSizeResolver &imageSize);
/** @param paragraph Borrowed source paragraph, sanitized independently per span as in layout.
 * @return Owning canonical UTF-8 paragraph text. PRE retains LF/TAB; other
 * terminal controls become spaces. Invalid UTF-8 throws ReaderError, including
 * a code point split across spans. Graphemes may span style boundaries.
 */
std::string paragraphLayoutText(const Paragraph &paragraph);
/** @param row Owning row produced by buildLayout().
 * @param begin First selected canonical paragraph UTF-8 byte.
 * @param end First excluded canonical byte; begin >= end selects nothing.
 * @return Coalesced rendered UTF-8 byte intervals in concatenated row spans,
 * expanded to complete graphemes. Expanded TAB/justification spaces share their
 * original source byte. Trimmed spaces/newlines have no rendered range.
 * No document or row references are retained; allocation/UTF-8 errors propagate.
 */
std::vector<TextByteRange> renderedMatchRanges(const TextRow &row, std::size_t begin, std::size_t end);
/** @param text UTF-8 to sanitize. @return Printable UTF-8 with terminal controls removed/replaced. */
std::string sanitizeText(std::string_view text);
} // namespace reader
