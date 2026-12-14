// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "layout.hpp"
#include <optional>

namespace reader {
/** @brief Base scale used before the user's comic zoom percentage. */
enum class PageFit {
  PAGE,
  WIDTH,
  ACTUAL
};

/** @brief Persistent pixel viewport intent, independent of model data revisions. */
struct PageViewSettings {
  PageFit fit{PageFit::PAGE}; ///< Fit the full page initially.
  int zoomPercent{100};       ///< User multiplier, 25..800 percent of the base scale.
  int offsetX{};              ///< Nonnegative horizontal position in scaled pixels; clamped for each viewport.
  int offsetY{};              ///< Nonnegative vertical position in scaled pixels; clamped for each viewport.
};

/** @brief Prepared visible rectangle within one scaled page. */
struct PageViewGeometry {
  PixelSize scaled;  ///< Full positive page extent after fit and zoom.
  PixelSize visible; ///< Pixel extent to crop and render.
  int sourceX{};     ///< Clamped horizontal crop origin in scaled pixels.
  int sourceY{};     ///< Clamped vertical crop origin in scaled pixels.
  int left{};        ///< Horizontal centering margin in viewport pixels.
  int top{};         ///< Vertical centering margin in viewport pixels.
};

/** @brief Logical side-by-side pages before viewport fitting or zoom.
 * A missing right page retains an equally wide blank slot, so an odd final page
 * does not enlarge when the preceding spread becomes a single remaining page.
 */
struct PageSpreadGeometry {
  PixelSize extent; ///< Combined positive logical image extent.
  int secondX{};    ///< Original-pixel x origin of the right-hand slot.
};

/** @brief Compute a checked two-page logical extent without allocating pixels.
 * @param first Positive dimensions of the left page.
 * @param second Positive dimensions of the right page, or an empty final slot.
 * @param gutter Nonnegative original-pixel gap between the two pages.
 * @return Checked combined extent and right-page origin.
 * @throws ReaderError If dimensions, gap or their checked sum are invalid.
 */
PageSpreadGeometry pageSpreadGeometry(PixelSize first, std::optional<PixelSize> second, int gutter);

/** @param source Positive source pixel dimensions.
 * @param viewport Positive available pixel dimensions.
 * @param settings Bounded fit/zoom/panning intent; no data or file access occurs.
 * @return Visible crop geometry; throws ReaderError for invalid or excessive dimensions/settings.
 */
PageViewGeometry pageViewGeometry(PixelSize source, PixelSize viewport, const PageViewSettings &settings);
} // namespace reader
