// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/page_view.hpp"
#include "reader/document.hpp"
#include "reader/image.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace reader {
PageSpreadGeometry pageSpreadGeometry(PixelSize first, std::optional<PixelSize> second, int gutter) {
  if (first.width <= 0 || first.height <= 0 || gutter < 0 || (second && (second->width <= 0 || second->height <= 0))) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid page spread geometry");
  }

  const auto right = second.value_or(first);
  const auto width = static_cast<std::int64_t>(first.width) + gutter + right.width;

  if (width > std::numeric_limits<int>::max()) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Page spread width exceeds the logical extent limit");
  }

  return {{static_cast<int>(width), std::max(first.height, right.height)}, first.width + gutter};
}

RgbImage pageSpreadCrop(const RgbImage &first, const RgbImage *second, PixelSize target, int firstX, int firstY,
                        PixelSize crop, int gutter, portals::RgbColor background) {
  constexpr std::size_t CHANNELS = 3;
  constexpr std::size_t MAX_TILE_PIXELS = 16 * 1024 * 1024;

  const auto geometry = pageSpreadGeometry(first.size, second ? std::optional(second->size) : std::nullopt, gutter);
  const auto validPixels = [](const RgbImage &page) {
    const auto pixels = static_cast<std::uint64_t>(page.size.width) * page.size.height;

    return page.size.width > 0 && page.size.height > 0 &&
           pixels <= std::numeric_limits<std::size_t>::max() / CHANNELS && page.pixels.size() == pixels * CHANNELS;
  };

  if (!validPixels(first) || (second && !validPixels(*second)) || target.width <= 0 || target.height <= 0 ||
      firstX < 0 || firstY < 0 || crop.width <= 0 || crop.height <= 0 ||
      static_cast<std::int64_t>(firstX) + crop.width > target.width ||
      static_cast<std::int64_t>(firstY) + crop.height > target.height ||
      static_cast<std::uint64_t>(crop.width) * crop.height > MAX_TILE_PIXELS) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid page spread crop");
  }

  RgbImage result{crop, std::vector<std::uint8_t>(static_cast<std::size_t>(crop.width) * crop.height * CHANNELS)};
  const std::array<std::uint8_t, CHANNELS> fill{background.red, background.green, background.blue};

  for (std::size_t offset = 0; offset < result.pixels.size(); offset += CHANNELS) {
    std::copy(fill.begin(), fill.end(), result.pixels.begin() + static_cast<std::ptrdiff_t>(offset));
  }

  const auto scaledBoundary = [](int coordinate, int original, int scaled) {
    return static_cast<int>((static_cast<std::int64_t>(coordinate) * scaled + original / 2) / original);
  };
  const auto copyPage = [&](const RgbImage &page, int originalX) {
    const auto left = scaledBoundary(originalX, geometry.extent.width, target.width);
    const auto right = scaledBoundary(originalX + page.size.width, geometry.extent.width, target.width);
    const auto bottom = scaledBoundary(page.size.height, geometry.extent.height, target.height);
    const auto x0 = std::max(firstX, left);
    const auto x1 = std::min(firstX + crop.width, right);
    const auto y0 = firstY;
    const auto y1 = std::min(firstY + crop.height, bottom);

    if (x1 <= x0 || y1 <= y0) {
      return;
    }

    const PixelSize pageTarget{right - left, bottom};
    const PixelSize pieceSize{x1 - x0, y1 - y0};
    const auto piece = scaleCrop(page, pageTarget, x0 - left, y0, pieceSize);
    const auto rowBytes = static_cast<std::size_t>(pieceSize.width) * CHANNELS;

    for (int row = 0; row < pieceSize.height; ++row) {
      const auto input = piece.pixels.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(row) * rowBytes);
      const auto output = (static_cast<std::size_t>(y0 - firstY + row) * crop.width + (x0 - firstX)) * CHANNELS;

      std::copy_n(input, rowBytes, result.pixels.begin() + static_cast<std::ptrdiff_t>(output));
    }
  };

  copyPage(first, 0);

  if (second) {
    copyPage(*second, geometry.secondX);
  }

  return result;
}

PageViewGeometry pageViewGeometry(PixelSize source, PixelSize viewport, const PageViewSettings &settings) {
  constexpr int MAX_SCALED_DIMENSION = 131072;
  if (source.width <= 0 || source.height <= 0 || viewport.width <= 0 || viewport.height <= 0 ||
      settings.zoomPercent < 25 || settings.zoomPercent > 800 || settings.offsetX < 0 || settings.offsetY < 0) {
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid page viewport settings");
  }

  const auto horizontal = static_cast<double>(viewport.width) / source.width;
  const auto vertical = static_cast<double>(viewport.height) / source.height;

  double scale{};
  switch (settings.fit) {
  case PageFit::PAGE:
    scale = std::min(horizontal, vertical);

    break;
  case PageFit::WIDTH:
    scale = horizontal;

    break;
  case PageFit::ACTUAL:
    scale = 1;

    break;
  default:
    throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid page fit mode");
  }
  scale *= static_cast<double>(settings.zoomPercent) / 100;

  const auto width = std::max(1.0, std::round(source.width * scale));
  const auto height = std::max(1.0, std::round(source.height * scale));

  if (!std::isfinite(width) || !std::isfinite(height) || width > MAX_SCALED_DIMENSION || height > MAX_SCALED_DIMENSION)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Scaled page exceeds the viewport dimension limit");

  const PixelSize scaled{static_cast<int>(width), static_cast<int>(height)};
  const PixelSize visible{std::min(viewport.width, scaled.width), std::min(viewport.height, scaled.height)};

  return {scaled,
          visible,
          std::min(settings.offsetX, scaled.width - visible.width),
          std::min(settings.offsetY, scaled.height - visible.height),
          (viewport.width - visible.width) / 2,
          (viewport.height - visible.height) / 2};
}
} // namespace reader
