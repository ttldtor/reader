// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <string_view>

namespace reader {
/** @brief Trusted bundled face for raster formulas or graphical labels. */
enum class GraphicFont {
  SERIF, ///< Noto Serif, the original rendering default.
  SANS,  ///< Noto Sans, proportional without serifs.
  MONO   ///< Noto Sans Mono, fixed-width graphical labels.
};

/** @brief Validate a persisted or caller-supplied face selection.
 * @param font Selection to validate.
 * @return Whether a corresponding bundled face exists.
 */
constexpr bool validGraphicFont(GraphicFont font) noexcept {
  return font == GraphicFont::SERIF || font == GraphicFont::SANS || font == GraphicFont::MONO;
}

/** @brief Name shown by the settings interface.
 * @param font Bundled face selection.
 * @return Stable display name, or an empty view for an invalid selection.
 */
constexpr std::string_view graphicFontName(GraphicFont font) noexcept {
  switch (font) {
  case GraphicFont::SERIF:
    return "Noto Serif";
  case GraphicFont::SANS:
    return "Noto Sans";
  case GraphicFont::MONO:
    return "Noto Sans Mono";
  }

  return {};
}

/** @brief Cycle the finite settings choices.
 * @param font Current face; invalid values recover to Serif.
 * @return Next bundled face in Serif, Sans, Mono order.
 */
constexpr GraphicFont nextGraphicFont(GraphicFont font) noexcept {
  switch (font) {
  case GraphicFont::SERIF:
    return GraphicFont::SANS;
  case GraphicFont::SANS:
    return GraphicFont::MONO;
  case GraphicFont::MONO:
    return GraphicFont::SERIF;
  }

  return GraphicFont::SERIF;
}
} // namespace reader
