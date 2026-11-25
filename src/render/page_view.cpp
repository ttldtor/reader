// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/page_view.hpp"
#include "reader/document.hpp"
#include <algorithm>
#include <cmath>

namespace reader {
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
