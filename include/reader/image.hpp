// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "document.hpp"
#include "layout.hpp"
#include <memory>
#include <portals/cell_buffer.hpp>
#include <portals/source_budget.hpp>
#include <span>

namespace reader {
/** @brief Owning opaque RGB24 image in source/scaled pixels. */
struct RgbImage {
  PixelSize size;                   ///< Positive dimensions.
  std::vector<std::uint8_t> pixels; ///< Row-major RGB bytes, exactly width*height*3.
};

/** @brief Allocation admission failure retaining the original SDK budget cause. */
class ImageBudgetError final : public ReaderError {
public:
  /** @param cause Original aggregate-budget rejection, independent of the human message. */
  explicit ImageBudgetError(portals::SourceError cause)
      : ReaderError(ErrorCode::LIMIT_EXCEEDED, "Image allocation exceeds the shared memory budget"), cause(cause) {
  }

  portals::SourceError cause; ///< Typed capacity/allocation cause for SDK providers.
};

/** @brief Single-owner lazy image decoder; no file or terminal I/O is performed.
 * An optional root charges decoder allocations and returned RGB owners. Root-backed
 * calls bypass the private caches; the SDK owns retained render/cache lifetimes.
 * Calls on one store must be serialized by its owner.
 */
class ImageStore {
public:
  /** @param document Book whose encoded resources outlive this store. @param limits Decoder caps.
   * @param budget Optional aggregate admission root shared with the SDK renderer. */
  explicit ImageStore(std::shared_ptr<const Document> document, Limits limits = {},
                      std::shared_ptr<portals::SourceBudget> budget = {});
  /** @param resource Document resource key. @return Validated dimensions; throws ReaderError on failure. */
  PixelSize size(std::string_view resource);
  /** @param resource Document key. @return Owning immutable RGB image; cache eviction cannot invalidate it.
   */
  std::shared_ptr<const RgbImage> decode(std::string_view resource);

private:
  std::shared_ptr<const Document> document_;
  Limits limits_;
  std::shared_ptr<portals::SourceBudget> budget_;
  std::unordered_map<std::string, PixelSize> sizes_;
  std::unordered_map<std::string, std::shared_ptr<const RgbImage>> cache_;
  std::size_t retained_{};
};

/** @param source Owning RGB borrowed for this call. @param target Full scaled dimensions.
 * @param firstY First requested scaled row. @param height Number of requested scaled rows.
 * @return Owning bilinearly resampled crop; throws ReaderError for invalid geometry/limits.
 */
RgbImage scaleCrop(const RgbImage &source, PixelSize target, int firstY, int height);
/** @param source RGB source borrowed for this call. @param target Full scaled page dimensions.
 * @param firstX First requested scaled column. @param firstY First requested scaled row.
 * @param crop Positive visible crop dimensions; only this rectangle is allocated.
 * @return Owning bilinearly resampled RGB crop; throws ReaderError for invalid geometry/limits.
 */
RgbImage scaleCrop(const RgbImage &source, PixelSize target, int firstX, int firstY, PixelSize crop);
/** @brief Resample only the visible tile of two adjacent pages.
 * The caller accounts for the output and at most one equally sized temporary
 * crop before this operation; no full combined spread bitmap is allocated.
 * @param first Left page, borrowed for this call.
 * @param second Right page, or null for a final blank slot.
 * @param target Full scaled spread extent. @param firstX First scaled crop column.
 * @param firstY First scaled crop row. @param crop Positive visible crop extent.
 * @param gutter Nonnegative gap in original source pixels.
 * @param background RGB fill for the gap and unoccupied page areas.
 * @return Owning exact visible RGB24 tile.
 * @throws ReaderError If source pixels, geometry or bounded crop arguments are invalid.
 */
RgbImage pageSpreadCrop(const RgbImage &first, const RgbImage *second, PixelSize target, int firstX, int firstY,
                        PixelSize crop, int gutter, portals::RgbColor background);

/** @param image Validated opaque RGB image. @param maxBytes Complete DCS output cap.
 * @return Self-contained SIXEL with RGB332 palette and transparent untouched background.
 * Throws ReaderError before returning oversized output; input is unchanged.
 */
std::string encodeSixel(const RgbImage &image, std::size_t maxBytes = 16 * 1024 * 1024);
} // namespace reader
