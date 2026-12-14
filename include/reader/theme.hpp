// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "document.hpp"
#include <array>
#include <optional>
#include <portals/style.hpp>
#include <string_view>

namespace reader {
/** @brief User-selected appearance mode, independent of the resolved palette. */
enum class ThemeMode {
  AUTO,     ///< Use a complete terminal color pair when available.
  LIGHT,    ///< Use the cool light palette.
  DARK,     ///< Use the original dark palette.
  PAPER,    ///< Use a warm paper-like light palette.
  MIDNIGHT  ///< Use a near-black dark palette.
};

/// Number of lexical token roles represented in the palette.
inline constexpr std::size_t CODE_TOKEN_COUNT = static_cast<std::size_t>(CodeToken::DIFF_HEADER) + 1;

/** @brief Owning immutable-by-convention colors shared by chrome and document snapshots. */
struct ThemePalette {
  portals::RgbColor foreground;                                 ///< Normal text foreground.
  portals::RgbColor background;                                 ///< Document and chrome background.
  portals::RgbColor accent;                                     ///< Links and focus accent.
  portals::RgbColor muted;                                      ///< Disabled or secondary text.
  portals::RgbColor selection;                                  ///< Selected control background.
  portals::RgbColor heading;                                    ///< Heading foreground.
  portals::RgbColor codeSurface;                                ///< Code block background.
  portals::RgbColor inlineCode;                                 ///< Inline code foreground.
  portals::RgbColor searchForeground;                           ///< Search match foreground.
  portals::RgbColor searchBackground;                           ///< Search match background.
  std::array<portals::RgbColor, CODE_TOKEN_COUNT> codeColors{}; ///< Foregrounds indexed by CodeToken.

  /** @param other Palette to compare. @return True when every color matches. */
  bool operator==(const ThemePalette &other) const = default;
};

/** @param text ASCII mode name. @return Parsed mode, or nullopt for unknown values. */
std::optional<ThemeMode> parseThemeMode(std::string_view text) noexcept;
/** @param mode Valid theme mode. @return Stable lowercase CLI/persistence name. */
std::string_view themeModeName(ThemeMode mode) noexcept;
/** @param mode Requested mode; manual modes ignore terminal colors.
 * @param terminalForeground Optional terminal-default foreground.
 * @param terminalBackground Optional terminal-default background.
 * @return Owning palette. AUTO requires both colors; otherwise it falls back to dark Nord.
 * The terminal foreground is retained only when it permits readable text and a
 * distinct readable selection; otherwise a black or white endpoint replaces it.
 * Text and code colors target at least 4.5:1 against their surfaces. No I/O or allocation.
 */
ThemePalette resolveReaderTheme(ThemeMode mode, std::optional<portals::RgbColor> terminalForeground = {},
                                std::optional<portals::RgbColor> terminalBackground = {}) noexcept;
/** @param palette Resolved Reader palette. @return Tokens for Portals themeFromTokens(). */
portals::ThemeTokens readerThemeTokens(const ThemePalette &palette) noexcept;
} // namespace reader
