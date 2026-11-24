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
};
/** @brief One laid-out text row with owning runs and explicit leading cells. */
struct TextRow {
  std::size_t block{};     ///< Source block index.
  std::vector<Span> spans; ///< Owning text runs; no grapheme is split.
  int leading{};           ///< Leading empty terminal cells for center/right alignment.
  bool preformatted{};     ///< Literal code row; preserve spaces and bypass prose alignment.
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
};
using ImageSizeResolver = std::function<PixelSize(std::string_view)>;
/** @param document Owning immutable book borrowed for this call. @param options Cell/graphic geometry.
 * @param imageSize Resolves validated image dimensions; may throw ReaderError.
 * @return Fully owning rows; throws ReaderError for limits/invalid geometry or text.
 */
Layout buildLayout(const Document &document, const LayoutOptions &options,
                   const ImageSizeResolver &imageSize);
/** @param text UTF-8 to sanitize. @return Printable UTF-8 with terminal controls removed/replaced. */
std::string sanitizeText(std::string_view text);
} // namespace reader
