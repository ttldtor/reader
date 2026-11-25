// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "document.hpp"
#include "layout.hpp"
#include <memory>
#include <span>

namespace reader {
/** @brief Owning opaque RGB24 image in source/scaled pixels. */
struct RgbImage {
  PixelSize size;                   ///< Positive dimensions.
  std::vector<std::uint8_t> pixels; ///< Row-major RGB bytes, exactly width*height*3.
};

/** @brief UI-owned lazy image decoder/cache. No file or terminal I/O is performed. */
class ImageStore {
public:
  /** @param document Book whose encoded resources outlive this store. @param limits Decoder caps. */
  explicit ImageStore(std::shared_ptr<const Document> document, Limits limits = {});
  /** @param resource Document resource key. @return Validated dimensions; throws ReaderError on failure. */
  PixelSize size(std::string_view resource);
  /** @param resource Document key. @return Owning immutable RGB image; cache eviction cannot invalidate it.
   */
  std::shared_ptr<const RgbImage> decode(std::string_view resource);

private:
  std::shared_ptr<const Document> document_;
  Limits limits_;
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
/** @param image Validated opaque RGB image. @param maxBytes Complete DCS output cap.
 * @return Self-contained SIXEL with RGB332 palette and transparent untouched background.
 * Throws ReaderError before returning oversized output; input is unchanged.
 */
std::string encodeSixel(const RgbImage &image, std::size_t maxBytes = 16 * 1024 * 1024);
} // namespace reader
