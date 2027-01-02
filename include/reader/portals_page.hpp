// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include "page_source.hpp"
#include <portals/cell_buffer.hpp>
#include <portals/image_viewport_source.hpp>

namespace reader {
/** @brief Immutable composition intent for one fixed-page source identity. */
struct PortalsPagePresentation {
  bool twoPages{};              ///< Compose the requested page and its immediate successor.
  int gutterPixels{24};         ///< Nonnegative gap in original source pixels; scales with zoom.
  portals::RgbColor background; ///< Fill behind unequal-height pages and an odd final blank slot.
};

/** @brief Bind one immutable logical page to the native SDK viewport.
 * Creation is cold. Each page gets a separate source identity; switching pages cannot
 * publish an old page's tile under a new page number. A null source provides an inert
 * one-pixel image for an initially hidden viewport. The root charges retained RGB and
 * resampling overlap. For vertical scrolling the provider retains at most one
 * immutable tile alias in the same raster domain and releases it on replacement
 * or source destruction. Backend-specific codec scratch keeps its existing limits.
 * @param book Immutable Reader source, or null placeholder. @param page Zero-based index.
 * @param budget Shared aggregate root. @param raster Domain on that root.
 * @param limits Reader decoder caps. @param options SDK tile/zoom capacities.
 * @param decodedBudget Optional shared decoded-RGB subledger. Reserve exact pixel bytes;
 * its maxBytes includes SourceBudget::ROOT_METADATA_BYTES in addition to the desired cache cap.
 * The host separately retains the aggregate-root credit for that ledger metadata.
 * @param presentation Optional two-page composition; both decoded owners use the same ledgers.
 * @return Cold page or spread source; requested content revision is always one.
 */
std::expected<std::shared_ptr<portals::ImageViewportSource>, portals::SourceError>
createPortalsPage(std::shared_ptr<const PageSource> book, std::size_t page,
                  std::shared_ptr<portals::SourceBudget> budget, std::shared_ptr<portals::RasterContext> raster,
                  Limits limits = {}, portals::ImageViewportSourceOptions options = {},
                  std::shared_ptr<portals::SourceBudget> decodedBudget = {}, PortalsPagePresentation presentation = {});
} // namespace reader
