// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <portals/sixel.hpp>
#include <reader/theme.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <span>

namespace reader::detail {
/** @brief Build an owning, stable palette covering every session theme.
 * @param pixels Negotiated maximum screen-origin extent in pixels.
 * @param terminalForeground Startup terminal foreground, or no observation.
 * @param terminalBackground Startup terminal background, or no observation.
 * @return Bounded options containing deduplicated built-in and resolved AUTO colors.
 */
inline portals::SixelRendererOptions readerRasterOptions(portals::CanvasPixelSize pixels,
                                                         std::optional<portals::RgbColor> terminalForeground = {},
                                                         std::optional<portals::RgbColor> terminalBackground = {}) {
  constexpr std::array MODES{ThemeMode::LIGHT, ThemeMode::DARK, ThemeMode::PAPER, ThemeMode::MIDNIGHT, ThemeMode::AUTO};
  constexpr std::size_t COLORS_PER_THEME = 2;
  static_assert(MODES.size() * COLORS_PER_THEME <= portals::SixelRendererOptions{}.exact_colors.size());

  portals::SixelRendererOptions options{pixels};

  const auto addColor = [&](portals::RgbColor color) {
    const auto active = std::span(options.exact_colors).first(options.exact_color_count);

    if (std::find(active.begin(), active.end(), color) == active.end()) {
      options.exact_colors[options.exact_color_count++] = color;
    }
  };

  for (const auto mode : MODES) {
    const auto palette = resolveReaderTheme(mode, terminalForeground, terminalBackground);

    addColor(palette.background);
    addColor(palette.foreground);
  }

  return options;
}

/** @brief Create the matched conservative renderer with stable palette registers.
 * @param writer Writer qualification updated only on successful creation.
 * @param options Owning immutable session palette and encoded extent.
 * @return Encoder or a typed failure, leaving writer unchanged.
 */
inline std::expected<std::shared_ptr<portals::RasterRenderer>, portals::SceneWriterError>
createReaderRaster(portals::SceneFrameWriterOptions &writer, const portals::SixelRendererOptions &options) {
  constexpr portals::RasterWriterProfile PROFILE{1, 1, true, true, true, true, false};
  auto renderer = portals::createSixelRenderer(PROFILE, options);

  if (renderer) {
    writer.profile = (*renderer)->profile();
  }

  return renderer;
}

/** @brief Configure the native Reader's matched writer and stable theme palette.
 * @param writer Writer options receiving the renderer qualification on success.
 * @param pixels Negotiated maximum screen-origin extent.
 * @param terminalForeground Complete startup terminal foreground, or no observation.
 * @param terminalBackground Complete startup terminal background, or no observation.
 * @return Owning encoder or an unchanged writer and typed encoder failure.
 * Native blocks use their exact source background as an opt-in transparent color key.
 * Conservative cell-row cleanup removes prior graphics before keyed updates, scroll or
 * resize; ordinary illustrations remain opaque. This is not an atomic-presentation
 * guarantee. Every theme uses the same immutable palette registers.
 */
inline std::expected<std::shared_ptr<portals::RasterRenderer>, portals::SceneWriterError>
configureReaderRaster(portals::SceneFrameWriterOptions &writer, portals::CanvasPixelSize pixels,
                      std::optional<portals::RgbColor> terminalForeground = {},
                      std::optional<portals::RgbColor> terminalBackground = {}) {
  return createReaderRaster(writer, readerRasterOptions(pixels, terminalForeground, terminalBackground));
}

/** @brief Derive work admission from screen size and the selected encoder's color cost.
 * @param pixels Positive negotiated screen extent in graphics pixels.
 * @param budget Shared byte ledger retained by the preparation domain.
 * @param options Same options used to construct the session renderer.
 * @return Existing byte/output limits with a checked size-dependent work allowance.
 * @throws ReaderError if dimensions/count are invalid or work arithmetic overflows.
 * Memory limits are unchanged. Additional exact-color work follows the SDK's
 * per-anchor, per-band contract and counts both passes when staging is disabled.
 */
inline portals::RasterPreparationLimits readerRasterPreparationLimits(portals::CanvasPixelSize pixels,
                                                                      std::shared_ptr<portals::SourceBudget> budget,
                                                                      const portals::SixelRendererOptions &options) {
  constexpr std::size_t BASE_WORK_PER_PIXEL = 256;
  constexpr std::size_t BASE_WORK_PER_ROW = 2048;
  constexpr std::size_t TWO_PASS_ENCODING = 2;
  const auto overflow = [] {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Terminal graphics work allowance overflows.");
  };

  if (pixels.width <= 0 || pixels.height <= 0 || options.exact_color_count > options.exact_colors.size()) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Invalid terminal graphics work geometry or palette.");
  }

  portals::RasterPreparationLimits limits;
  const auto width = static_cast<std::size_t>(pixels.width);
  const auto height = static_cast<std::size_t>(pixels.height);
  const auto multiply = [&](std::size_t first, std::size_t second) {
    if (second && first > std::numeric_limits<std::size_t>::max() / second) {
      overflow();
    }

    return first * second;
  };
  const auto add = [&](std::size_t value) {
    if (value > std::numeric_limits<std::size_t>::max() - limits.max_work) {
      overflow();
    }

    limits.max_work += value;
  };

  add(multiply(height, BASE_WORK_PER_ROW));
  add(multiply(multiply(width, height), BASE_WORK_PER_PIXEL));

  if (options.exact_color_count) {
    const auto band = static_cast<std::size_t>(portals::SIXEL_BAND_HEIGHT);
    // Include partial first and last bands for an arbitrary clip's pixel offset.
    const auto roundedHeight = multiply((height + 2 * (band - 1)) / band, band);
    const auto passes = options.staging_chunk_bytes ? std::size_t{1} : TWO_PASS_ENCODING;
    const auto colorWork = multiply(multiply(options.exact_color_count, portals::SIXEL_COLOR_WORK_PER_ANCHOR), passes);

    add(multiply(multiply(width, roundedHeight), colorWork));
  }

  limits.budget = std::move(budget);

  return limits;
}
} // namespace reader::detail
