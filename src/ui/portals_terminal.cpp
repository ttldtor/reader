// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader_raster_profile.hpp"
#include <reader/portals_terminal.hpp>

#include <limits>

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace reader {
namespace {
using namespace portals;
constexpr std::size_t OUTPUT_BYTES = 32 * 1024 * 1024;
constexpr std::size_t WORK_PER_PIXEL = 256;
constexpr std::size_t WORK_PER_ROW = 2048;
constexpr auto MODE_TIMEOUT = std::chrono::milliseconds{2000};

NativeTerminalHandles nativeHandles() {
#ifdef _WIN32
  return {reinterpret_cast<std::intptr_t>(GetStdHandle(STD_INPUT_HANDLE)),
          reinterpret_cast<std::intptr_t>(GetStdHandle(STD_OUTPUT_HANDLE))};
#else
  return {0, 1};
#endif
}

template <class Value, class Error> Value require(std::expected<Value, Error> result, const char *message) {
  if (!result) {
    throw ReaderError(ErrorCode::IO_ERROR, message);
  }

  return std::move(*result);
}

RasterPreparationLimits preparationLimits(CanvasPixelSize pixels, std::shared_ptr<SourceBudget> budget) {
  RasterPreparationLimits limits;
  const auto width = static_cast<std::size_t>(pixels.width);
  const auto height = static_cast<std::size_t>(pixels.height);
  auto available = std::numeric_limits<std::size_t>::max() - limits.max_work;

  if (height > available / WORK_PER_ROW) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Terminal graphics work allowance overflows.");
  }

  available -= height * WORK_PER_ROW;

  if (width > available / height / WORK_PER_PIXEL) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Terminal graphics work allowance overflows.");
  }

  limits.max_work += height * WORK_PER_ROW + width * height * WORK_PER_PIXEL;
  limits.budget = std::move(budget);

  return limits;
}
} // namespace

std::expected<PortalsTerminal, TerminalError>
openPortalsTerminal(const ReaderOptions &preferences, const RasterContext &resources,
                                    std::shared_ptr<SourceBudget> budget, BackgroundExecutor &executor) {
  TerminalOptions options;
  NativeRasterProbeOptions probe;
  probe.query_default_colors = true;
  options.max_output_bytes = OUTPUT_BYTES;
  options.own_synchronized_output = true;

  if (preferences.cell) {
    probe.units_per_cell_override = TerminalGraphicsCellSize{static_cast<std::uint32_t>(preferences.cell->width),
                                                             static_cast<std::uint32_t>(preferences.cell->height)};
  }

  auto opened = openNativeRasterApplicationTerminal(nativeHandles(), options, probe, MODE_TIMEOUT, true);

  if (!opened) {
    return std::unexpected(opened.error());
  }

  auto native = std::move(*opened);
  const auto &capabilities = native.capabilities;

  if (capabilities.status != TerminalStatus::PROGRESS || !capabilities.sixel || !capabilities.screen_origin ||
      !capabilities.units_per_cell) {
    const auto restored = native.terminal->close();

    if (!restored) {
      throw ReaderError(ErrorCode::IO_ERROR, "Could not restore the unsupported graphics terminal.");
    }

    throw ReaderError(ErrorCode::IO_ERROR, "Reader requires SIXEL screen-origin support and graphics cell metrics.");
  }

  const auto grid = *capabilities.units_per_cell;
  const auto width = std::int64_t(capabilities.viewport.width) * grid.width;
  const auto height = std::int64_t(capabilities.viewport.height) * grid.height;

  if (width < 1 || height < 1 || width > 65535 || height > 65535) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Terminal SIXEL extent must be between 1 and 65535 graphics units.");
  }

  const CanvasPixelSize pixels{static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)};
  const CanvasPixelSize cell{static_cast<std::int32_t>(grid.width), static_cast<std::int32_t>(grid.height)};
  PortalsTerminal session;
  session.application.terminal = options;
  session.application.backgroundExecutor = &executor;
  session.application.raster.emplace();

  auto &raster = *session.application.raster;
  raster.renderer =
    require(detail::configureReaderRaster(raster.writer, pixels), "Could not create the SIXEL renderer.");
  raster.writer.synchronized_updates = true;
  raster.writer.geometry = {cell, 1,
                            capabilities.geometry_overridden ? RasterGeometryProvenance::EXPLICIT_OVERRIDE
                                                             : RasterGeometryProvenance::NEGOTIATED,
                            resources.domainId()};
  raster.writer.preparation = require(RasterPreparationDomain::create(preparationLimits(pixels, std::move(budget))),
                                      "Shared memory budget cannot admit raster preparation.");
  raster.writer.output_capacity_bytes = OUTPUT_BYTES;
  raster.writer.limits.max_output_bytes = OUTPUT_BYTES;
  session.cell = {cell.width, cell.height};
  session.defaultColors = capabilities.default_colors;
  session.terminal = std::move(native.terminal);

  return session;
}
} // namespace reader
