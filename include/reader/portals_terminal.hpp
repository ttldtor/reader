// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "app.hpp"
#include <portals/application.hpp>
#include <portals/raster.hpp>

namespace reader {
/** @brief One exclusive native terminal and its frozen SDK raster configuration. */
struct PortalsTerminal {
  std::unique_ptr<portals::ApplicationTerminal> terminal; ///< Sole native input/output owner.
  portals::ApplicationOptions application;                ///< Captured geometry and shared preparation quota.
  PixelSize cell;                                         ///< Negotiated graphics units per terminal cell.
};

/** @param preferences Validated Reader options; cell is an explicit graphics override.
 * @param resources Shared immutable-image domain on the application's root budget.
 * @param budget Aggregate logical memory admission shared by source, image and preparation owners.
 * @param executor Existing background executor; retained by the caller through the session.
 * @return Exclusive native terminal/configuration; no extra desktop window is opened.
 * Throws ReaderError on unsupported geometry, protocol/setup or admission failure.
 */
PortalsTerminal openPortalsTerminal(const ReaderOptions &preferences, const portals::RasterContext &resources,
                                    std::shared_ptr<portals::SourceBudget> budget,
                                    portals::BackgroundExecutor &executor);
} // namespace reader