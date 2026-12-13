// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "app.hpp"
#include <portals/application.hpp>
#include <portals/raster.hpp>
#include <portals/terminal.hpp>

namespace reader {
/** @brief One exclusive native terminal and its frozen SDK raster configuration. */
struct PortalsTerminal {
  std::unique_ptr<portals::ApplicationTerminal> terminal;      ///< Sole native input/output owner.
  portals::ApplicationOptions application;                     ///< Captured geometry and shared preparation quota.
  PixelSize cell;                                              ///< Negotiated graphics units per terminal cell.
  std::optional<portals::TerminalDefaultColors> defaultColors; ///< Complete startup observation, never live state.
};

/** @param preferences Validated Reader options; cell is an explicit graphics override.
 * @param resources Shared immutable-image domain on the application's root budget.
 * @param budget Aggregate logical memory admission shared by source, image and preparation owners.
 * @param executor Existing background executor; retained by the caller through the session.
 * @return Exclusive native terminal/configuration or a native setup error; no extra desktop window is opened.
 * Native open failures retain their owning TerminalError, including rollback status.
 * Throws ReaderError on unsupported capabilities, extent or preparation admission failure.
 */
std::expected<PortalsTerminal, portals::TerminalError>
openPortalsTerminal(const ReaderOptions &preferences, const portals::RasterContext &resources,
                                    std::shared_ptr<portals::SourceBudget> budget,
                                    portals::BackgroundExecutor &executor);
} // namespace reader
